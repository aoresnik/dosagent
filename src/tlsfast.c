/* Measures that make TLS usable on a slow CPU such as a 386, on top of
 * plain BearSSL use in net.c: a cache of the decoded trust anchors (fast
 * start-up) and checking the certificate chain after the handshake
 * instead of during it (fits the server's handshake time limit). */
#include "tlsfast.h"
#include "buf.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ------------------------------------------------- trust anchor cache
 * Decoding a full CA bundle takes most of a minute on a 386, so the
 * decoded anchors are saved next to the PEM file (same name, extension
 * .TAC) and read back on later runs. The cache records the PEM's size and
 * modification time and is rebuilt when either changes. Integers are
 * little-endian. Layout: magic, PEM size (4), PEM mtime (4), count (4),
 * then per anchor: flags (1), key type (1), DN length (2), DN, and for RSA
 * n length (2), n, e length (2), e; for EC curve (1), q length (2), q. */
static const char tac_magic[8] = "DAGTAC1\n";

static void cache_path(char *out, size_t n, const char *pem)
{
    const char *dot = NULL, *p;
    for (p = pem; *p; p++) {
        if (*p == '.')
            dot = p;
        else if (*p == '/' || *p == '\\')
            dot = NULL;
    }
    snprintf(out, n, "%.*s.TAC", (int)(dot ? (size_t)(dot - pem) : strlen(pem)),
             pem);
}

static void put16(buf_t *b, size_t v)
{
    buf_putc(b, (char)(v & 0xFF));
    buf_putc(b, (char)((v >> 8) & 0xFF));
}

static void put32(buf_t *b, uint32_t v)
{
    put16(b, v & 0xFFFF);
    put16(b, v >> 16);
}

static void put_bytes16(buf_t *b, const unsigned char *d, size_t n)
{
    put16(b, n);
    buf_append(b, (const char *)d, n);
}

void tac_save(const char *pem, const br_x509_trust_anchor *anchors,
              size_t n_anchors)
{
    struct stat st;
    char path[512];
    buf_t b;
    size_t i;
    FILE *f;
    int ok;

    if (stat(pem, &st) != 0)
        return;
    cache_path(path, sizeof path, pem);
    buf_init(&b);
    buf_append(&b, tac_magic, sizeof tac_magic);
    put32(&b, (uint32_t)st.st_size);
    put32(&b, (uint32_t)st.st_mtime);
    put32(&b, (uint32_t)n_anchors);
    for (i = 0; i < n_anchors; i++) {
        const br_x509_trust_anchor *ta = &anchors[i];
        buf_putc(&b, (char)ta->flags);
        buf_putc(&b, (char)ta->pkey.key_type);
        put_bytes16(&b, ta->dn.data, ta->dn.len);
        if (ta->pkey.key_type == BR_KEYTYPE_RSA) {
            put_bytes16(&b, ta->pkey.key.rsa.n, ta->pkey.key.rsa.nlen);
            put_bytes16(&b, ta->pkey.key.rsa.e, ta->pkey.key.rsa.elen);
        } else {
            buf_putc(&b, (char)ta->pkey.key.ec.curve);
            put_bytes16(&b, ta->pkey.key.ec.q, ta->pkey.key.ec.qlen);
        }
    }
    f = fopen(path, "wb");
    ok = f && fwrite(b.p, 1, b.len, f) == b.len;
    if (f && fclose(f) != 0)
        ok = 0;
    if (!ok) {
        fprintf(stderr, "Cannot write %s: %s. The certificates will be "
                        "decoded again next time.\n", path, strerror(errno));
        remove(path);
    }
    buf_free(&b);
}

/* Reader over the cache file's bytes; ok drops to 0 on a short read. */
typedef struct {
    unsigned char *p, *end;
    int ok;
} rd_t;

static uint32_t get_n(rd_t *r, int bytes)
{
    uint32_t v = 0;
    int i;
    if (r->end - r->p < bytes) {
        r->ok = 0;
        return 0;
    }
    for (i = 0; i < bytes; i++)
        v |= (uint32_t)r->p[i] << (8 * i);
    r->p += bytes;
    return v;
}

static unsigned char *get_bytes16(rd_t *r, size_t *len)
{
    unsigned char *d;
    *len = get_n(r, 2);
    if (!r->ok || (size_t)(r->end - r->p) < *len) {
        r->ok = 0;
        return NULL;
    }
    d = r->p;
    r->p += *len;
    return d;
}

/* The anchors point into the cache file's bytes, which are kept for the
 * rest of the run. */
int tac_load(const char *pem, br_x509_trust_anchor **out, size_t *n)
{
    struct stat st;
    char path[512];
    br_x509_trust_anchor *anchors;
    FILE *f;
    long len;
    unsigned char *data;
    uint32_t count, i;
    rd_t r;

    if (stat(pem, &st) != 0)
        return 0;
    cache_path(path, sizeof path, pem);
    f = fopen(path, "rb");
    if (!f)
        return 0;
    if (fseek(f, 0, SEEK_END) != 0 || (len = ftell(f)) < 20 ||
        fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return 0;
    }
    data = xmalloc((size_t)len);
    if (fread(data, 1, (size_t)len, f) != (size_t)len ||
        memcmp(data, tac_magic, sizeof tac_magic) != 0) {
        fclose(f);
        free(data);
        return 0;
    }
    fclose(f);
    r.p = data + sizeof tac_magic;
    r.end = data + len;
    r.ok = 1;
    if (get_n(&r, 4) != (uint32_t)st.st_size ||
        get_n(&r, 4) != (uint32_t)st.st_mtime) {
        free(data);
        return 0;
    }
    count = get_n(&r, 4);
    if (count == 0 || count > (uint32_t)len) {
        free(data);
        return 0;
    }
    anchors = xmalloc(count * sizeof *anchors);
    for (i = 0; i < count && r.ok; i++) {
        br_x509_trust_anchor *ta = &anchors[i];
        memset(ta, 0, sizeof *ta);
        ta->flags = get_n(&r, 1);
        ta->pkey.key_type = (unsigned char)get_n(&r, 1);
        ta->dn.data = get_bytes16(&r, &ta->dn.len);
        if (ta->pkey.key_type == BR_KEYTYPE_RSA) {
            ta->pkey.key.rsa.n = get_bytes16(&r, &ta->pkey.key.rsa.nlen);
            ta->pkey.key.rsa.e = get_bytes16(&r, &ta->pkey.key.rsa.elen);
        } else if (ta->pkey.key_type == BR_KEYTYPE_EC) {
            ta->pkey.key.ec.curve = (int)get_n(&r, 1);
            ta->pkey.key.ec.q = get_bytes16(&r, &ta->pkey.key.ec.qlen);
        } else {
            r.ok = 0;
        }
    }
    if (!r.ok || r.p != r.end) {
        free(anchors);
        free(data);
        return 0;
    }
    *out = anchors;
    *n = count;
    return 1;
}

/* ------------------------------------------------- deferred chain check
 * A server closes the connection if the client takes more than about 15
 * seconds to answer during the handshake (api.anthropic.com: 15 s), and
 * a 386 needs over 30 s for the public-key work of a full handshake, most
 * of it to check the certificate chain (a P-384 signature alone takes 22
 * s). So during the handshake this X.509 class only saves the server's
 * certificates and hands BearSSL the server certificate's key, which the
 * key exchange signature is checked against. Once the handshake is done,
 * but before anything is sent, conn_open (net.c) runs the real check
 * (x509_minimal, with host name and dates) over the saved certificates.
 * If that took too long and the server has hung up, it reconnects and
 * resumes the session, which needs no public-key work. Only ECDHE suites
 * are offered, so the server's key must be allowed for signing, and the
 * real check enforces that afterwards. */
typedef struct {
    const br_x509_class *vtable;
    buf_t certs;               /* each certificate: 4-byte length, DER */
    size_t n_certs;
    br_x509_decoder_context dc; /* decodes the first (server) certificate */
    char server_name[256];
    int has_name;
    int pending;               /* a chain arrived and is not checked yet */
} defer_ctx;

static defer_ctx dfr;

static void dfr_start_chain(const br_x509_class **ctx, const char *name)
{
    (void)ctx;
    buf_clear(&dfr.certs);
    dfr.n_certs = 0;
    dfr.has_name = name != NULL;
    snprintf(dfr.server_name, sizeof dfr.server_name, "%s", name ? name : "");
    dfr.pending = 1;
}

static void dfr_start_cert(const br_x509_class **ctx, uint32_t len)
{
    unsigned char hdr[4];
    (void)ctx;
    hdr[0] = (unsigned char)(len >> 24);
    hdr[1] = (unsigned char)(len >> 16);
    hdr[2] = (unsigned char)(len >> 8);
    hdr[3] = (unsigned char)len;
    buf_append(&dfr.certs, (const char *)hdr, 4);
    if (dfr.n_certs == 0)
        br_x509_decoder_init(&dfr.dc, NULL, NULL);
}

static void dfr_append(const br_x509_class **ctx, const unsigned char *buf,
                       size_t len)
{
    (void)ctx;
    buf_append(&dfr.certs, (const char *)buf, len);
    if (dfr.n_certs == 0)
        br_x509_decoder_push(&dfr.dc, buf, len);
}

static void dfr_end_cert(const br_x509_class **ctx)
{
    (void)ctx;
    dfr.n_certs++;
}

static unsigned dfr_end_chain(const br_x509_class **ctx)
{
    (void)ctx;
    if (dfr.n_certs == 0)
        return BR_ERR_X509_EMPTY_CHAIN;
    if (!br_x509_decoder_get_pkey(&dfr.dc))
        return br_x509_decoder_last_error(&dfr.dc) ?
               (unsigned)br_x509_decoder_last_error(&dfr.dc) :
               BR_ERR_X509_UNSUPPORTED;
    return 0;
}

static const br_x509_pkey *dfr_get_pkey(const br_x509_class *const *ctx,
                                        unsigned *usages)
{
    (void)ctx;
    if (usages)
        *usages = BR_KEYTYPE_SIGN;
    return br_x509_decoder_get_pkey(&dfr.dc);
}

static const br_x509_class dfr_vtable = {
    sizeof(defer_ctx), dfr_start_chain, dfr_start_cert, dfr_append,
    dfr_end_cert, dfr_end_chain, dfr_get_pkey
};

static int same_key(const br_x509_pkey *a, const br_x509_pkey *b)
{
    if (!a || !b || a->key_type != b->key_type)
        return 0;
    if (a->key_type == BR_KEYTYPE_RSA)
        return a->key.rsa.nlen == b->key.rsa.nlen &&
               a->key.rsa.elen == b->key.rsa.elen &&
               memcmp(a->key.rsa.n, b->key.rsa.n, a->key.rsa.nlen) == 0 &&
               memcmp(a->key.rsa.e, b->key.rsa.e, a->key.rsa.elen) == 0;
    return a->key.ec.curve == b->key.ec.curve &&
           a->key.ec.qlen == b->key.ec.qlen &&
           memcmp(a->key.ec.q, b->key.ec.q, a->key.ec.qlen) == 0;
}

int dfr_check(const br_x509_class **x)
{
    const unsigned char *p = (const unsigned char *)dfr.certs.p;
    size_t off = 0;
    unsigned err, usages = 0;
    const br_x509_pkey *pk;

    dfr.pending = 0;
    (*x)->start_chain(x, dfr.has_name ? dfr.server_name : NULL);
    while (off + 4 <= dfr.certs.len) {
        uint32_t len = ((uint32_t)p[off] << 24) | ((uint32_t)p[off + 1] << 16) |
                       ((uint32_t)p[off + 2] << 8) | p[off + 3];
        off += 4;
        if (len > dfr.certs.len - off)
            return BR_ERR_X509_TRUNCATED;
        (*x)->start_cert(x, len);
        (*x)->append(x, p + off, len);
        (*x)->end_cert(x);
        off += len;
    }
    err = (*x)->end_chain(x);
    if (err)
        return (int)err;
    pk = (*x)->get_pkey(x, &usages);
    if (!(usages & BR_KEYTYPE_SIGN))
        return BR_ERR_X509_FORBIDDEN_KEY_USAGE;
    if (!same_key(pk, br_x509_decoder_get_pkey(&dfr.dc)))
        return BR_ERR_X509_UNEXPECTED;
    return 0;
}

void dfr_install(br_ssl_engine_context *eng)
{
    static const uint16_t suites[] = {
        BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
        BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
        BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
        BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
        BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
        BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
        BR_TLS_ECDHE_ECDSA_WITH_AES_128_CCM,
        BR_TLS_ECDHE_ECDSA_WITH_AES_256_CCM,
        BR_TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256,
        BR_TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256,
        BR_TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA384,
        BR_TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA384,
        BR_TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA,
        BR_TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA,
        BR_TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA,
        BR_TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA
    };
    br_ssl_engine_set_suites(eng, suites, sizeof suites / sizeof suites[0]);
    dfr.vtable = &dfr_vtable;
    buf_init(&dfr.certs);
    br_ssl_engine_set_x509(eng, &dfr.vtable);
}

void dfr_begin(void)
{
    dfr.pending = 0;
}

int dfr_pending(void)
{
    return dfr.pending;
}
