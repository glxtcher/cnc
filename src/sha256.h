/* sha256.h - SHA-256 (FIPS 180-4), for the journal's hash chain; HMAC-SHA256 for alert signatures */
#ifndef CNC_SHA256_H
#define CNC_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint64_t len;
    unsigned char buf[64];
    size_t nbuf;
} sha256_t;

void sha256_init(sha256_t *c);
void sha256_update(sha256_t *c, const void *data, size_t n);
void sha256_final(sha256_t *c, unsigned char out[32]);

/* hex digest of a buffer into out[65] */
void sha256_hex(const void *data, size_t n, char out[65]);

/* HMAC-SHA256 (RFC 2104) */
void hmac_sha256(const void *key, size_t kl, const void *msg, size_t ml, unsigned char out[32]);

#endif
