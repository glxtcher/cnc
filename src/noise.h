/* noise.h - the Noise protocol framework, for the two patterns cnc uses
 *
 *   Noise_IK_25519_ChaChaPoly_BLAKE2b      every connection of an enrolled agent
 *   Noise_XXpsk3_25519_ChaChaPoly_BLAKE2b  enrollment, with a one-time token as psk
 *
 * https://noiseprotocol.org/noise.html, revision 34. Crypto from Monocypher.
 */
#ifndef CNC_NOISE_H
#define CNC_NOISE_H

#include <stddef.h>
#include <stdint.h>

#define NOISE_KEYLEN 32
#define NOISE_HASHLEN 64
#define NOISE_TAGLEN 16
#define NOISE_MAXMSG 65535

typedef enum { NOISE_IK, NOISE_XXPSK3 } noise_pattern_t;

typedef struct {
    uint8_t k[NOISE_KEYLEN];
    uint64_t n;
    int has_k;
} noise_cipher_t;

typedef struct {
    noise_cipher_t cs;
    uint8_t ck[NOISE_HASHLEN];
    uint8_t h[NOISE_HASHLEN];
} noise_symm_t;

typedef struct {
    noise_symm_t ss;
    noise_pattern_t pattern;
    int initiator;
    int msg;         /* index of the next handshake message */
    uint8_t s[32], s_pub[32];
    uint8_t e[32], e_pub[32];
    uint8_t rs[32], re[32];
    uint8_t psk[32];
    int has_s, has_e, has_rs, has_re, has_psk;
} noise_hs_t;

/* key pairs */
void noise_keypair(uint8_t priv[32], uint8_t pub[32]);
void noise_pubkey(const uint8_t priv[32], uint8_t pub[32]);
void noise_random(void *buf, size_t n);

/* rs: the peer's static key when known beforehand (IK initiator); psk for XXpsk3.
 * e: a fixed ephemeral key for test vectors, NULL for a random one. */
void noise_hs_init(noise_hs_t *hs, noise_pattern_t p, int initiator, const uint8_t *prologue, size_t plen,
                   const uint8_t s[32], const uint8_t *rs, const uint8_t *psk, const uint8_t *e);

/* number of handshake messages in the pattern; done when hs->msg reaches it */
int noise_hs_messages(const noise_hs_t *hs);
int noise_hs_my_turn(const noise_hs_t *hs);

/* return the length written/read, or -1 (a failed read means: drop the connection) */
long noise_hs_write(noise_hs_t *hs, const uint8_t *payload, size_t plen, uint8_t *out, size_t outmax);
long noise_hs_read(noise_hs_t *hs, const uint8_t *msg, size_t mlen, uint8_t *payload, size_t pmax);

/* after the last message: send and receive ciphers for this side */
void noise_hs_split(noise_hs_t *hs, noise_cipher_t *send, noise_cipher_t *recv);
void noise_hs_wipe(noise_hs_t *hs);

long noise_encrypt(noise_cipher_t *c, const uint8_t *ad, size_t adlen, const uint8_t *in, size_t len, uint8_t *out);
long noise_decrypt(noise_cipher_t *c, const uint8_t *ad, size_t adlen, const uint8_t *in, size_t len, uint8_t *out);

#endif
