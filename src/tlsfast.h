/* Measures that make TLS usable on a slow CPU such as a 386 (see
 * tlsfast.c); net.c uses BearSSL plainly otherwise. */
#ifndef TLSFAST_H
#define TLSFAST_H

#include <stddef.h>

#include "bearssl.h"

/* Trust anchor cache: the anchors decoded from a PEM file, saved next to
 * it with the extension .TAC. size and mtime are the PEM file's (from
 * stat). tac_load returns 1 and the anchors if the cache was made from a
 * PEM file with the same size and modification time, else 0. tac_save
 * writes it, and says so if it can't. */
int tac_load(const char *pem, uint32_t size, uint32_t mtime,
             br_x509_trust_anchor **anchors, size_t *n);
void tac_save(const char *pem, uint32_t size, uint32_t mtime,
              const br_x509_trust_anchor *anchors, size_t n);

/* Deferred chain check. dfr_install offers only ECDHE suites and puts an
 * X.509 class in the engine that saves the server's chain instead of
 * checking it. Call dfr_begin before each handshake; after it, a nonzero
 * dfr_pending means a chain arrived (the session was not resumed), and
 * dfr_check must pass before anything is sent. dfr_check runs the real
 * X.509 engine over the chain and returns 0 or a BearSSL error code. */
void dfr_install(br_ssl_engine_context *eng);
void dfr_begin(void);
int dfr_pending(void);
int dfr_check(const br_x509_class **real);

#endif
