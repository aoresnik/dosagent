/* TCP connections and the BearSSL TLS layer. */
#include "net.h"
#include "buf.h"
#include "platform.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#ifdef __DJGPP__
#include <tcp.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>
#define net_closesocket close_s
#define net_select select_s
#else
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#define net_closesocket close
#define net_select select
#endif

#include "bearssl.h"

volatile int net_abort;
int net_fatal;

struct conn {
    int fd;
    int tls;
    br_sslio_context ioc;
};

/* ---------------------------------------------------------------- TLS state
 * One TLS client context for the whole program: keeping it alive between
 * connections lets BearSSL resume the previous session, which skips the
 * expensive key exchange on the next connection (a big deal on a 386). */
static br_ssl_client_context cc;
static br_x509_minimal_context xc;
static unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
static br_x509_trust_anchor *anchors;
static size_t n_anchors, cap_anchors;
static int tls_ready;
static char last_host[256];
static long fixed_days;
/* The time certificates are checked against, and the validity range of the
 * certificate that failed the check (for the error message). */
static uint32_t now_days, now_secs;
static uint32_t bad_from, bad_until;
static int bad_time;
static br_sha256_context pool;
static int pool_ready;

static void pool_init(void)
{
    if (!pool_ready) {
        br_sha256_init(&pool);
        pool_ready = 1;
    }
}

void tls_add_entropy(const void *data, size_t n)
{
    pool_init();
    br_sha256_update(&pool, data, n);
}

static void pool_digest(const char *label, unsigned char out[32])
{
    br_sha256_context tmp;
    pool_init();
    tmp = pool;
    br_sha256_update(&tmp, label, strlen(label));
    br_sha256_out(&tmp, out);
    /* Ratchet the pool so successive digests differ. */
    br_sha256_update(&pool, out, 32);
}

void tls_load_seed(const char *path)
{
    unsigned char seed[64];
    size_t n;
    FILE *f = fopen(path, "rb");
    if (!f)
        return;
    n = fread(seed, 1, sizeof seed, f);
    fclose(f);
    tls_add_entropy(seed, n);
}

void tls_save_seed(const char *path)
{
    unsigned char seed[32];
    FILE *f;
    plat_entropy();
    pool_digest("seed-file", seed);
    f = fopen(path, "wb");
    if (!f)
        return;
    fwrite(seed, 1, sizeof seed, f);
    fclose(f);
}

void tls_set_fixed_date(long days)
{
    fixed_days = days;
}

static void dn_append(void *ctx, const void *data, size_t len)
{
    buf_append((buf_t *)ctx, data, len);
}

static unsigned char *memdup(const void *p, size_t n)
{
    unsigned char *d = xmalloc(n);
    memcpy(d, p, n);
    return d;
}

/* BearSSL's error for the first certificate add_anchor_der rejected. */
static int first_anchor_err;

/* Turn one DER certificate into a trust anchor (its key and subject DN). */
static void add_anchor_der(const unsigned char *der, size_t len)
{
    br_x509_decoder_context dc;
    br_x509_pkey *pk;
    br_x509_trust_anchor *ta;
    buf_t dn;

    buf_init(&dn);
    br_x509_decoder_init(&dc, dn_append, &dn);
    br_x509_decoder_push(&dc, der, len);
    pk = br_x509_decoder_get_pkey(&dc);
    if (!pk || br_x509_decoder_last_error(&dc) != 0) {
        if (!first_anchor_err) {
            first_anchor_err = br_x509_decoder_last_error(&dc);
            if (!first_anchor_err)
                first_anchor_err = -1; /* decoded, but no key */
        }
        buf_free(&dn);
        return;
    }
    if (n_anchors == cap_anchors) {
        cap_anchors = cap_anchors ? cap_anchors * 2 : 64;
        anchors = xrealloc(anchors, cap_anchors * sizeof *anchors);
    }
    ta = &anchors[n_anchors];
    memset(ta, 0, sizeof *ta);
    ta->dn.len = dn.len;
    ta->dn.data = (unsigned char *)buf_take(&dn);
    ta->flags = br_x509_decoder_isCA(&dc) ? BR_X509_TA_CA : 0;
    switch (pk->key_type) {
    case BR_KEYTYPE_RSA:
        ta->pkey.key_type = BR_KEYTYPE_RSA;
        ta->pkey.key.rsa.n = memdup(pk->key.rsa.n, pk->key.rsa.nlen);
        ta->pkey.key.rsa.nlen = pk->key.rsa.nlen;
        ta->pkey.key.rsa.e = memdup(pk->key.rsa.e, pk->key.rsa.elen);
        ta->pkey.key.rsa.elen = pk->key.rsa.elen;
        break;
    case BR_KEYTYPE_EC:
        ta->pkey.key_type = BR_KEYTYPE_EC;
        ta->pkey.key.ec.curve = pk->key.ec.curve;
        ta->pkey.key.ec.q = memdup(pk->key.ec.q, pk->key.ec.qlen);
        ta->pkey.key.ec.qlen = pk->key.ec.qlen;
        break;
    default:
        free(ta->dn.data);
        return;
    }
    n_anchors++;
}

static int load_pem(const char *path)
{
    br_pem_decoder_context pc;
    FILE *f;
    buf_t der;
    unsigned char chunk[512];
    size_t got;
    int in_cert = 0, seen = 0;
    long bytes = 0;

    f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "Cannot open %s: %s\n", path, strerror(errno));
        return -1;
    }
    buf_init(&der);
    br_pem_decoder_init(&pc);
    for (;;) {
        const unsigned char *p = chunk;
        got = fread(chunk, 1, sizeof chunk, f);
        bytes += (long)got;
        if (got == 0) {
            /* A final newline makes the decoder notice a trailing END line. */
            chunk[0] = '\n';
            got = 1;
        }
        while (got > 0) {
            size_t used = br_pem_decoder_push(&pc, p, got);
            p += used;
            got -= used;
            switch (br_pem_decoder_event(&pc)) {
            case BR_PEM_BEGIN_OBJ: {
                const char *name = br_pem_decoder_name(&pc);
                in_cert = strcmp(name, "CERTIFICATE") == 0 ||
                          strcmp(name, "X509 CERTIFICATE") == 0;
                buf_clear(&der);
                br_pem_decoder_setdest(&pc, in_cert ? dn_append : NULL,
                                       in_cert ? &der : NULL);
                break;
            }
            case BR_PEM_END_OBJ:
                if (in_cert) {
                    seen++;
                    add_anchor_der((unsigned char *)der.p, der.len);
                }
                in_cert = 0;
                break;
            case BR_PEM_ERROR:
                fprintf(stderr, "warning: PEM decode error in %s\n", path);
                br_pem_decoder_init(&pc);
                in_cert = 0;
                break;
            }
        }
        if (feof(f) || ferror(f))
            break;
    }
    if (ferror(f))
        fprintf(stderr, "Read error in %s: %s\n", path, strerror(errno));
    fclose(f);
    buf_free(&der);
    if (n_anchors == 0)
        fprintf(stderr, "%s: read %ld bytes, found %d certificates, "
                        "none usable (first error %d)\n", path, bytes, seen,
                first_anchor_err);
    return (int)n_anchors;
}

/* Trust anchor cache. Decoding a full CA bundle takes most of a minute on
 * a 386, so the decoded anchors are saved next to the PEM file (same name,
 * extension .TAC) and read back on later runs. The cache records the PEM's
 * size and modification time and is rebuilt when either changes. Integers
 * are little-endian. Layout: magic, PEM size (4), PEM mtime (4), count (4),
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

static void save_cache(const char *path, uint32_t size, uint32_t mtime)
{
    buf_t b;
    size_t i;
    FILE *f;
    int ok;

    buf_init(&b);
    buf_append(&b, tac_magic, sizeof tac_magic);
    put32(&b, size);
    put32(&b, mtime);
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

/* Fills anchors from the cache if it matches the PEM file. The anchors
 * point into the file's bytes, which are kept for the rest of the run. */
static int load_cache(const char *path, uint32_t size, uint32_t mtime)
{
    FILE *f = fopen(path, "rb");
    long len;
    unsigned char *data;
    uint32_t count, i;
    rd_t r;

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
    if (get_n(&r, 4) != size || get_n(&r, 4) != mtime) {
        free(data);
        return 0;
    }
    count = get_n(&r, 4);
    if (count == 0 || count > (uint32_t)len) {
        free(data);
        return 0;
    }
    anchors = xmalloc(count * sizeof *anchors);
    cap_anchors = count;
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
        anchors = NULL;
        cap_anchors = 0;
        free(data);
        return 0;
    }
    n_anchors = count;
    return 1;
}

int tls_load_ca_file(const char *path, int *cached)
{
    struct stat st;
    char tac[512];
    int n;

    *cached = 0;
    if (stat(path, &st) != 0) {
        fprintf(stderr, "Cannot open %s: %s\n", path, strerror(errno));
        return -1;
    }
    cache_path(tac, sizeof tac, path);
    if (load_cache(tac, (uint32_t)st.st_size, (uint32_t)st.st_mtime)) {
        *cached = 1;
        return (int)n_anchors;
    }
    printf("Reading CA certificates from %s (slow the first time)...\n",
           path);
    fflush(stdout);
    n = load_pem(path);
    if (n > 0)
        save_cache(tac, (uint32_t)st.st_size, (uint32_t)st.st_mtime);
    return n;
}

static const char *tls_error_name(int err)
{
    switch (err) {
    case BR_ERR_X509_NOT_TRUSTED: return "certificate not trusted (check CA file)";
    case BR_ERR_X509_EXPIRED: return "certificate expired or not yet valid";
    case BR_ERR_X509_BAD_SERVER_NAME: return "certificate does not match host name";
    case BR_ERR_NO_RANDOM: return "no entropy for random generator";
    case BR_ERR_BAD_VERSION: return "server rejected TLS version";
    case BR_ERR_BAD_CIPHER_SUITE: return "no common cipher suite";
    case BR_ERR_IO: return "I/O error";
    default: return NULL;
    }
}

/* Days since 0000-01-01 (BearSSL's epoch) as YYYY-MM-DD. */
static void fmt_day(char *out, size_t n, uint32_t day)
{
    long z = (long)day - 719528L + 719468L; /* days since 0000-03-01 */
    long era = (z >= 0 ? z : z - 146096) / 146097;
    long doe = z - era * 146097;
    long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long mp = (5 * doy + 2) / 153;
    long d = doy - (153 * mp + 2) / 5 + 1;
    long m = mp < 10 ? mp + 3 : mp - 9;
    long y = yoe + era * 400 + (m <= 2);
    snprintf(out, n, "%04ld-%02ld-%02ld", y, m, d);
}

/* Same rule as BearSSL's built-in check, but remembers what failed. */
static int check_time(void *ctx, uint32_t nb_days, uint32_t nb_secs,
                      uint32_t na_days, uint32_t na_secs)
{
    int r = 0;
    if (now_days < nb_days || (now_days == nb_days && now_secs < nb_secs))
        r = -1;
    else if (now_days > na_days || (now_days == na_days && now_secs > na_secs))
        r = 1;
    if (r) {
        bad_time = 1;
        bad_from = nb_days;
        bad_until = na_days;
    }
    return r;
}

static void report_tls_code(int err)
{
    const char *name;
    if (err == 0)
        return;
    if (err > BR_ERR_X509_OK && err < BR_ERR_X509_OK + 32)
        net_fatal = 1;
    if (err == BR_ERR_X509_EXPIRED && bad_time) {
        char from[48], until[48], now[48];
        fmt_day(from, sizeof from, bad_from);
        fmt_day(until, sizeof until, bad_until);
        fmt_day(now, sizeof now, now_days);
        fprintf(stderr, "TLS error: certificate is valid %s to %s, but the "
                        "date is %s.\nFix the clock or set tls_date.\n",
                from, until, now);
        return;
    }
    name = tls_error_name(err);
    if (name)
        fprintf(stderr, "TLS error: %s\n", name);
    else
        fprintf(stderr, "TLS error code %d\n", err);
}

static void report_tls_error(void)
{
    report_tls_code(br_ssl_engine_last_error(&cc.eng));
}

/* ------------------------------------------------- deferred chain check
 * A server closes the connection if the client takes more than about 15
 * seconds to answer during the handshake (api.anthropic.com: 15 s), and
 * a 386 needs over 30 s for the public-key work of a full handshake, most
 * of it to check the certificate chain (a P-384 signature alone takes 22
 * s). So during the handshake this X.509 class only saves the server's
 * certificates and hands BearSSL the server certificate's key, which the
 * key exchange signature is checked against. Once the handshake is done,
 * but before anything is sent, conn_open runs the real check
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

/* The real check of the saved chain. 0 if the server is trusted, else a
 * BearSSL error code. */
static int check_deferred_chain(void)
{
    const br_x509_class **x = &xc.vtable;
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

/* ---------------------------------------------------------------- sockets */

int net_init(void)
{
#ifdef __DJGPP__
    int rc = sock_init();
    if (rc != 0) {
        fprintf(stderr, "Watt-32 init failed (%d). Is the packet driver loaded "
                        "and WATTCP.CFG set up?\n", rc);
        return -1;
    }
#endif
    return 0;
}

void net_release_driver(void)
{
#ifdef __DJGPP__
    _eth_release();
#endif
}

void net_reclaim_driver(void)
{
#ifdef __DJGPP__
    if (_eth_init() != 0)
        fprintf(stderr, "Cannot reopen the packet driver. If the command "
                        "left it in use, the network is down until "
                        "restart.\n");
#endif
}

/* Wait until fd is readable, polling the abort flag every 200 ms.
 * Returns 1 when readable, -1 on abort or error. */
static int wait_readable(int fd)
{
    for (;;) {
        fd_set rs;
        struct timeval tv;
        int rc;
        if (plat_poll_abort())
            net_abort = 1;
        if (net_abort)
            return -1;
        FD_ZERO(&rs);
        FD_SET(fd, &rs);
        tv.tv_sec = 0;
        tv.tv_usec = 200000;
        rc = net_select(fd + 1, &rs, NULL, NULL, &tv);
        if (rc > 0)
            return 1;
        if (rc < 0 && errno != EINTR)
            return -1;
    }
}

static int raw_read(int fd, void *data, size_t n)
{
    int rc;
    if (wait_readable(fd) < 0)
        return -1;
    rc = (int)recv(fd, data, n, 0);
    return rc;
}

static int raw_write(int fd, const void *data, size_t n)
{
    if (net_abort)
        return -1;
    return (int)send(fd, data, n, 0);
}

static int sock_read_cb(void *ctx, unsigned char *buf, size_t len)
{
    int rc = raw_read(*(int *)ctx, buf, len);
    return rc > 0 ? rc : -1;
}

static int sock_write_cb(void *ctx, const unsigned char *buf, size_t len)
{
    int rc = raw_write(*(int *)ctx, buf, len);
    return rc > 0 ? rc : -1;
}

static int tcp_connect(const char *host, int port)
{
    struct hostent *he;
    struct sockaddr_in sa;
    int fd;

    he = gethostbyname(host);
    if (!he || he->h_addrtype != AF_INET) {
        fprintf(stderr, "Cannot resolve %s\n", host);
        return -1;
    }
    fd = (int)socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        fprintf(stderr, "socket() failed\n");
        return -1;
    }
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    memcpy(&sa.sin_addr, he->h_addr_list[0], 4);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
        fprintf(stderr, "Cannot connect to %s:%d\n", host, port);
        net_closesocket(fd);
        return -1;
    }
    return fd;
}

static int tls_setup(const char *host)
{
    unsigned char seed[32];
    time_t now;
    long days, secs;

    if (!tls_ready) {
        if (n_anchors == 0) {
            fprintf(stderr, "No trusted CA certificates loaded (cacert=...)\n");
            net_fatal = 1;
            return -1;
        }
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
        br_ssl_client_init_full(&cc, &xc, anchors, n_anchors);
        br_ssl_engine_set_suites(&cc.eng, suites,
                                 sizeof suites / sizeof suites[0]);
        dfr.vtable = &dfr_vtable;
        buf_init(&dfr.certs);
        br_ssl_engine_set_x509(&cc.eng, &dfr.vtable);
        br_ssl_engine_set_buffer(&cc.eng, iobuf, sizeof iobuf, 1);
        tls_ready = 1;
    }
    plat_entropy();
    pool_digest("tls-seed", seed);
    br_ssl_engine_inject_entropy(&cc.eng, seed, sizeof seed);

    now = time(NULL);
    days = (long)(now / 86400) + 719528L; /* 1970-01-01 is day 719528 */
    secs = (long)(now % 86400);
    if (fixed_days > 0)
        days = fixed_days;
    now_days = (uint32_t)days;
    now_secs = (uint32_t)secs;
    bad_time = 0;
    br_x509_minimal_set_time_callback(&xc, NULL, check_time);

    /* Resume the previous session when talking to the same host. */
    if (!br_ssl_client_reset(&cc, host, strcmp(host, last_host) == 0)) {
        report_tls_error();
        return -1;
    }
    snprintf(last_host, sizeof last_host, "%s", host);
    return 0;
}

/* Connects and, for TLS, completes the handshake. Returns 1 if the server
 * sent a certificate chain that still has to be checked, 0 if not (the
 * session was resumed), -1 on failure. */
static int open_tls(conn_t *c, const char *host, int port)
{
    c->fd = tcp_connect(host, port);
    if (c->fd < 0)
        return -1;
    if (tls_setup(host) < 0)
        goto fail;
    br_sslio_init(&c->ioc, &cc.eng, sock_read_cb, &c->fd, sock_write_cb,
                  &c->fd);
    dfr.pending = 0;
    if (br_sslio_flush(&c->ioc) < 0) {
        if (!net_abort)
            report_tls_error();
        goto fail;
    }
    return dfr.pending;
fail:
    net_closesocket(c->fd);
    c->fd = -1;
    return -1;
}

conn_t *conn_open(const char *host, int port, int use_tls)
{
    conn_t *c;
    int rc, err, tries;
    time_t t0;

    net_abort = 0;
    net_fatal = 0;
    c = xmalloc(sizeof *c);
    memset(c, 0, sizeof *c);
    c->tls = use_tls;
    if (!use_tls) {
        c->fd = tcp_connect(host, port);
        if (c->fd < 0) {
            free(c);
            return NULL;
        }
        return c;
    }
    for (tries = 0;; tries++) {
        t0 = time(NULL);
        rc = open_tls(c, host, port);
        if (rc <= 0)
            break;
        if (time(NULL) - t0 > 2) {
            printf("[checking the server's certificate...]\n");
            fflush(stdout);
        }
        t0 = time(NULL);
        err = check_deferred_chain();
        if (err) {
            last_host[0] = 0; /* never resume this session */
            report_tls_code(err);
            net_fatal = 1;
            rc = -1;
            break;
        }
        /* A slow check leaves an idle connection the server may have
         * closed: reconnect, resuming the session just checked. */
        if (time(NULL) - t0 < 5 || tries > 0)
            break;
        net_closesocket(c->fd);
    }
    if (rc < 0) {
        if (c->fd >= 0)
            net_closesocket(c->fd);
        free(c);
        return NULL;
    }
    return c;
}

int conn_write(conn_t *c, const void *data, size_t n)
{
    if (c->tls) {
        if (br_sslio_write_all(&c->ioc, data, n) < 0) {
            if (!net_abort)
                report_tls_error();
            return -1;
        }
        return (int)n;
    } else {
        const char *p = data;
        size_t left = n;
        while (left > 0) {
            int rc = raw_write(c->fd, p, left);
            if (rc <= 0)
                return -1;
            p += rc;
            left -= (size_t)rc;
        }
        return (int)n;
    }
}

int conn_flush(conn_t *c)
{
    if (c->tls && br_sslio_flush(&c->ioc) < 0) {
        if (!net_abort)
            report_tls_error();
        return -1;
    }
    return 0;
}

int conn_read(conn_t *c, void *data, size_t n)
{
    if (c->tls) {
        int rc = br_sslio_read(&c->ioc, data, n);
        if (rc < 0) {
            /* A closed engine with no error is an orderly EOF. */
            if (br_ssl_engine_current_state(&cc.eng) == BR_SSL_CLOSED &&
                br_ssl_engine_last_error(&cc.eng) == 0)
                return 0;
            if (!net_abort)
                report_tls_error();
            return -1;
        }
        return rc;
    }
    return raw_read(c->fd, data, n);
}

void conn_close(conn_t *c)
{
    if (!c)
        return;
    net_closesocket(c->fd);
    free(c);
}
