/* Times the public-key operations of a TLS handshake with each of
 * BearSSL's implementations, to pick the fastest on a slow CPU.
 * `make bench` builds build/dos/ECBENCH.EXE. */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "bearssl.h"

#ifdef __DJGPP__
/* clock() ticks at 18.2 Hz on DOS; uclock() is microsecond-grade. */
#define clock_t uclock_t
#define clock uclock
#undef CLOCKS_PER_SEC
#define CLOCKS_PER_SEC UCLOCKS_PER_SEC
#endif

static br_hmac_drbg_context rng;

static double secs(clock_t t0)
{
    return (double)(clock() - t0) / CLOCKS_PER_SEC;
}

/* One ECDH: a key pair (mulgen) and the shared secret (mul). */
static void bench_ecdh(const char *name, const br_ec_impl *impl, int curve)
{
    unsigned char kbuf[BR_EC_KBUF_PRIV_MAX_SIZE], pbuf[BR_EC_KBUF_PUB_MAX_SIZE];
    unsigned char point[BR_EC_KBUF_PUB_MAX_SIZE];
    br_ec_private_key sk;
    br_ec_public_key pk;
    size_t plen;
    clock_t t0;
    double t1;

    br_ec_keygen(&rng.vtable, impl, &sk, kbuf, curve);
    br_ec_compute_pub(impl, &pk, pbuf, &sk);
    t0 = clock();
    plen = impl->mulgen(point, sk.x, sk.xlen, curve);
    t1 = secs(t0);
    t0 = clock();
    impl->mul(point, plen, sk.x, sk.xlen, curve);
    printf("  %-22s key pair %7.3f s, shared secret %7.3f s\n", name, t1,
           secs(t0));
    fflush(stdout);
}

/* One ECDSA signature check, as for a certificate or the key exchange. */
static void bench_ecdsa(const char *name, const br_ec_impl *impl, int curve,
                        br_ecdsa_sign sign, br_ecdsa_vrfy vrfy,
                        const br_hash_class *hf)
{
    unsigned char kbuf[BR_EC_KBUF_PRIV_MAX_SIZE], pbuf[BR_EC_KBUF_PUB_MAX_SIZE];
    unsigned char hash[64], sig[132];
    br_ec_private_key sk;
    br_ec_public_key pk;
    size_t slen, hlen = (hf->desc >> BR_HASHDESC_OUT_OFF) & BR_HASHDESC_OUT_MASK;
    clock_t t0;
    int ok;

    memset(hash, 0x5A, sizeof hash);
    br_ec_keygen(&rng.vtable, impl, &sk, kbuf, curve);
    br_ec_compute_pub(impl, &pk, pbuf, &sk);
    slen = sign(impl, hf, hash, &sk, sig);
    t0 = clock();
    ok = vrfy(impl, hash, hlen, &pk, sig, slen);
    printf("  %-22s verify   %7.3f s%s\n", name, secs(t0),
           ok ? "" : "  (FAILED)");
    fflush(stdout);
}

int main(void)
{
    br_hmac_drbg_init(&rng, &br_sha256_vtable, "ecbench", 7);

    printf("Key exchange, X25519 (what api.anthropic.com picks):\n");
    bench_ecdh("c25519_m15", &br_ec_c25519_m15, BR_EC_curve25519);
    bench_ecdh("c25519_m31", &br_ec_c25519_m31, BR_EC_curve25519);
    printf("Key exchange, P-256:\n");
    bench_ecdh("p256_m15", &br_ec_p256_m15, BR_EC_secp256r1);
    bench_ecdh("p256_m31", &br_ec_p256_m31, BR_EC_secp256r1);
    printf("Signature check, P-256 (server key exchange, certificate):\n");
    bench_ecdsa("p256_m15", &br_ec_p256_m15, BR_EC_secp256r1,
                br_ecdsa_i15_sign_raw, br_ecdsa_i15_vrfy_raw, &br_sha256_vtable);
    bench_ecdsa("p256_m31", &br_ec_p256_m31, BR_EC_secp256r1,
                br_ecdsa_i31_sign_raw, br_ecdsa_i31_vrfy_raw, &br_sha256_vtable);
    printf("Signature check, P-384 (intermediate certificate):\n");
    bench_ecdsa("prime_i15", &br_ec_prime_i15, BR_EC_secp384r1,
                br_ecdsa_i15_sign_raw, br_ecdsa_i15_vrfy_raw, &br_sha384_vtable);
    bench_ecdsa("prime_i31", &br_ec_prime_i31, BR_EC_secp384r1,
                br_ecdsa_i31_sign_raw, br_ecdsa_i31_vrfy_raw, &br_sha384_vtable);
    return 0;
}
