/* noise.c - the Noise protocol framework, for the two patterns cnc uses */
#include "noise.h"
#include "../vendor/monocypher/monocypher.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

#define BLOCKLEN 128

void noise_random(void *buf, size_t n)
{
    uint8_t *p = buf;
    while (n) {
        ssize_t r = getrandom(p, n, 0);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            abort(); /* no randomness: never go on with weak keys */
        }
        p += r;
        n -= (size_t)r;
    }
}

void noise_pubkey(const uint8_t priv[32], uint8_t pub[32])
{
    crypto_x25519_public_key(pub, priv);
}

void noise_keypair(uint8_t priv[32], uint8_t pub[32])
{
    noise_random(priv, 32);
    noise_pubkey(priv, pub);
}

/* ---- hash, HMAC, HKDF over BLAKE2b ---- */

static void hash2(uint8_t out[NOISE_HASHLEN], const uint8_t *a, size_t alen, const uint8_t *b, size_t blen)
{
    crypto_blake2b_ctx c;
    crypto_blake2b_init(&c, NOISE_HASHLEN);
    crypto_blake2b_update(&c, a, alen);
    crypto_blake2b_update(&c, b, blen);
    crypto_blake2b_final(&c, out);
}

static void hmac(uint8_t out[NOISE_HASHLEN], const uint8_t key[NOISE_HASHLEN], const uint8_t *data, size_t dlen)
{
    uint8_t ipad[BLOCKLEN], opad[BLOCKLEN], inner[NOISE_HASHLEN];
    memset(ipad, 0x36, sizeof ipad);
    memset(opad, 0x5c, sizeof opad);
    for (int i = 0; i < NOISE_HASHLEN; i++) {
        ipad[i] ^= key[i];
        opad[i] ^= key[i];
    }
    hash2(inner, ipad, sizeof ipad, data, dlen);
    hash2(out, opad, sizeof opad, inner, sizeof inner);
    crypto_wipe(ipad, sizeof ipad);
    crypto_wipe(opad, sizeof opad);
    crypto_wipe(inner, sizeof inner);
}

static void hkdf(const uint8_t ck[NOISE_HASHLEN], const uint8_t *ikm, size_t ilen, int n, uint8_t o1[NOISE_HASHLEN],
                 uint8_t o2[NOISE_HASHLEN], uint8_t o3[NOISE_HASHLEN])
{
    uint8_t tk[NOISE_HASHLEN], buf[NOISE_HASHLEN + 1];
    hmac(tk, ck, ikm, ilen);
    buf[0] = 1;
    hmac(o1, tk, buf, 1);
    memcpy(buf, o1, NOISE_HASHLEN);
    buf[NOISE_HASHLEN] = 2;
    hmac(o2, tk, buf, sizeof buf);
    if (n == 3) {
        memcpy(buf, o2, NOISE_HASHLEN);
        buf[NOISE_HASHLEN] = 3;
        hmac(o3, tk, buf, sizeof buf);
    }
    crypto_wipe(tk, sizeof tk);
    crypto_wipe(buf, sizeof buf);
}

/* ---- ChaChaPoly: ChaCha20-Poly1305 as in RFC 8439 ---- */

static void nonce12(uint8_t out[12], uint64_t n)
{
    memset(out, 0, 4);
    for (int i = 0; i < 8; i++)
        out[4 + i] = (uint8_t)(n >> (8 * i));
}

static void le64(uint8_t out[8], uint64_t v)
{
    for (int i = 0; i < 8; i++)
        out[i] = (uint8_t)(v >> (8 * i));
}

static void poly_tag(uint8_t tag[16], const uint8_t key[32], const uint8_t nonce[12], const uint8_t *ad, size_t adlen,
                     const uint8_t *ct, size_t ctlen)
{
    static const uint8_t zero[16];
    uint8_t polykey[64] = {0}, lens[16];
    crypto_poly1305_ctx p;

    crypto_chacha20_ietf(polykey, polykey, sizeof polykey, key, nonce, 0);
    crypto_poly1305_init(&p, polykey);
    crypto_poly1305_update(&p, ad, adlen);
    crypto_poly1305_update(&p, zero, (16 - adlen % 16) % 16);
    crypto_poly1305_update(&p, ct, ctlen);
    crypto_poly1305_update(&p, zero, (16 - ctlen % 16) % 16);
    le64(lens, adlen);
    le64(lens + 8, ctlen);
    crypto_poly1305_update(&p, lens, sizeof lens);
    crypto_poly1305_final(&p, tag);
    crypto_wipe(polykey, sizeof polykey);
}

long noise_encrypt(noise_cipher_t *c, const uint8_t *ad, size_t adlen, const uint8_t *in, size_t len, uint8_t *out)
{
    uint8_t nonce[12];
    if (!c->has_k) {
        memmove(out, in, len);
        return (long)len;
    }
    if (c->n == UINT64_MAX)
        return -1;
    nonce12(nonce, c->n);
    crypto_chacha20_ietf(out, in, len, c->k, nonce, 1);
    poly_tag(out + len, c->k, nonce, ad, adlen, out, len);
    c->n++;
    return (long)(len + NOISE_TAGLEN);
}

long noise_decrypt(noise_cipher_t *c, const uint8_t *ad, size_t adlen, const uint8_t *in, size_t len, uint8_t *out)
{
    uint8_t nonce[12], tag[16];
    if (!c->has_k) {
        memmove(out, in, len);
        return (long)len;
    }
    if (len < NOISE_TAGLEN || c->n == UINT64_MAX)
        return -1;
    nonce12(nonce, c->n);
    poly_tag(tag, c->k, nonce, ad, adlen, in, len - NOISE_TAGLEN);
    if (crypto_verify16(tag, in + len - NOISE_TAGLEN) != 0)
        return -1;
    crypto_chacha20_ietf(out, in, len - NOISE_TAGLEN, c->k, nonce, 1);
    c->n++;
    return (long)(len - NOISE_TAGLEN);
}

/* ---- SymmetricState ---- */

static void mix_hash(noise_symm_t *ss, const uint8_t *data, size_t len)
{
    hash2(ss->h, ss->h, NOISE_HASHLEN, data, len);
}

static void init_key(noise_cipher_t *c, const uint8_t k[NOISE_HASHLEN])
{
    memcpy(c->k, k, NOISE_KEYLEN);
    c->n = 0;
    c->has_k = 1;
}

static void mix_key(noise_symm_t *ss, const uint8_t *ikm, size_t len)
{
    uint8_t o1[NOISE_HASHLEN], o2[NOISE_HASHLEN];
    hkdf(ss->ck, ikm, len, 2, o1, o2, NULL);
    memcpy(ss->ck, o1, NOISE_HASHLEN);
    init_key(&ss->cs, o2);
    crypto_wipe(o1, sizeof o1);
    crypto_wipe(o2, sizeof o2);
}

static void mix_key_and_hash(noise_symm_t *ss, const uint8_t *ikm, size_t len)
{
    uint8_t o1[NOISE_HASHLEN], o2[NOISE_HASHLEN], o3[NOISE_HASHLEN];
    hkdf(ss->ck, ikm, len, 3, o1, o2, o3);
    memcpy(ss->ck, o1, NOISE_HASHLEN);
    mix_hash(ss, o2, NOISE_HASHLEN);
    init_key(&ss->cs, o3);
    crypto_wipe(o1, sizeof o1);
    crypto_wipe(o2, sizeof o2);
    crypto_wipe(o3, sizeof o3);
}

static long encrypt_and_hash(noise_symm_t *ss, const uint8_t *in, size_t len, uint8_t *out)
{
    long n = noise_encrypt(&ss->cs, ss->h, NOISE_HASHLEN, in, len, out);
    if (n >= 0)
        mix_hash(ss, out, (size_t)n);
    return n;
}

static long decrypt_and_hash(noise_symm_t *ss, const uint8_t *in, size_t len, uint8_t *out)
{
    uint8_t h[NOISE_HASHLEN];
    long n;
    memcpy(h, ss->h, NOISE_HASHLEN);
    mix_hash(ss, in, len); /* the hash takes the ciphertext; out may alias in */
    n = noise_decrypt(&ss->cs, h, NOISE_HASHLEN, in, len, out);
    return n;
}

/* ---- HandshakeState ---- */

enum { T_E = 1, T_S, T_EE, T_ES, T_SE, T_SS, T_PSK };

static const char *proto_name[] = {"Noise_IK_25519_ChaChaPoly_BLAKE2b", "Noise_XXpsk3_25519_ChaChaPoly_BLAKE2b"};

/* tokens per message, 0-terminated */
static const int ik_msgs[2][5] = {{T_E, T_ES, T_S, T_SS, 0}, {T_E, T_EE, T_SE, 0}};
static const int xx_msgs[3][5] = {{T_E, 0}, {T_E, T_EE, T_S, T_ES, 0}, {T_S, T_SE, T_PSK, 0}};

static const int *tokens(const noise_hs_t *hs)
{
    return hs->pattern == NOISE_IK ? ik_msgs[hs->msg] : xx_msgs[hs->msg];
}

int noise_hs_messages(const noise_hs_t *hs)
{
    return hs->pattern == NOISE_IK ? 2 : 3;
}

int noise_hs_my_turn(const noise_hs_t *hs)
{
    return (hs->msg % 2 == 0) == (hs->initiator != 0);
}

void noise_hs_init(noise_hs_t *hs, noise_pattern_t p, int initiator, const uint8_t *prologue, size_t plen,
                   const uint8_t s[32], const uint8_t *rs, const uint8_t *psk, const uint8_t *e)
{
    const char *name = proto_name[p];
    size_t nl = strlen(name);

    memset(hs, 0, sizeof *hs);
    hs->pattern = p;
    hs->initiator = initiator;
    if (nl <= NOISE_HASHLEN)
        memcpy(hs->ss.h, name, nl);
    else
        hash2(hs->ss.h, (const uint8_t *)name, nl, NULL, 0);
    memcpy(hs->ss.ck, hs->ss.h, NOISE_HASHLEN);
    mix_hash(&hs->ss, prologue, plen);

    if (s) {
        memcpy(hs->s, s, 32);
        noise_pubkey(s, hs->s_pub);
        hs->has_s = 1;
    }
    if (rs) {
        memcpy(hs->rs, rs, 32);
        hs->has_rs = 1;
    }
    if (psk) {
        memcpy(hs->psk, psk, 32);
        hs->has_psk = 1;
    }
    if (e) {
        memcpy(hs->e, e, 32);
        noise_pubkey(e, hs->e_pub);
        hs->has_e = 1;
    }
    /* IK: <- s is known before the first message */
    if (p == NOISE_IK)
        mix_hash(&hs->ss, initiator ? hs->rs : hs->s_pub, 32);
}

static int dh(noise_hs_t *hs, int tok)
{
    uint8_t out[32];
    const uint8_t *mine, *theirs;
    int ok = 1;
    switch (tok) {
    case T_EE: mine = hs->e; theirs = hs->re; ok = hs->has_e && hs->has_re; break;
    case T_SS: mine = hs->s; theirs = hs->rs; ok = hs->has_s && hs->has_rs; break;
    case T_ES:
        if (hs->initiator) { mine = hs->e; theirs = hs->rs; ok = hs->has_e && hs->has_rs; }
        else { mine = hs->s; theirs = hs->re; ok = hs->has_s && hs->has_re; }
        break;
    case T_SE:
        if (hs->initiator) { mine = hs->s; theirs = hs->re; ok = hs->has_s && hs->has_re; }
        else { mine = hs->e; theirs = hs->rs; ok = hs->has_e && hs->has_rs; }
        break;
    default: return -1;
    }
    if (!ok)
        return -1;
    crypto_x25519(out, mine, theirs);
    {
        /* a low-order peer key gives all zeros: refuse it */
        uint8_t zero[32] = {0};
        if (crypto_verify32(out, zero) == 0) {
            crypto_wipe(out, sizeof out);
            return -1;
        }
    }
    mix_key(&hs->ss, out, sizeof out);
    crypto_wipe(out, sizeof out);
    return 0;
}

long noise_hs_write(noise_hs_t *hs, const uint8_t *payload, size_t plen, uint8_t *out, size_t outmax)
{
    size_t off = 0;
    long n;

    if (hs->msg >= noise_hs_messages(hs) || !noise_hs_my_turn(hs))
        return -1;
    for (const int *t = tokens(hs); *t; t++) {
        switch (*t) {
        case T_E:
            if (off + 32 > outmax)
                return -1;
            if (!hs->has_e) {
                noise_keypair(hs->e, hs->e_pub);
                hs->has_e = 1;
            }
            memcpy(out + off, hs->e_pub, 32);
            mix_hash(&hs->ss, hs->e_pub, 32);
            if (hs->has_psk)
                mix_key(&hs->ss, hs->e_pub, 32);
            off += 32;
            break;
        case T_S:
            if (!hs->has_s || off + 32 + NOISE_TAGLEN > outmax)
                return -1;
            n = encrypt_and_hash(&hs->ss, hs->s_pub, 32, out + off);
            if (n < 0)
                return -1;
            off += (size_t)n;
            break;
        case T_PSK:
            if (!hs->has_psk)
                return -1;
            mix_key_and_hash(&hs->ss, hs->psk, 32);
            break;
        default:
            if (dh(hs, *t) < 0)
                return -1;
        }
    }
    if (off + plen + NOISE_TAGLEN > outmax)
        return -1;
    n = encrypt_and_hash(&hs->ss, payload, plen, out + off);
    if (n < 0)
        return -1;
    hs->msg++;
    return (long)off + n;
}

long noise_hs_read(noise_hs_t *hs, const uint8_t *msg, size_t mlen, uint8_t *payload, size_t pmax)
{
    size_t off = 0;
    long n;

    if (hs->msg >= noise_hs_messages(hs) || noise_hs_my_turn(hs))
        return -1;
    for (const int *t = tokens(hs); *t; t++) {
        switch (*t) {
        case T_E:
            if (off + 32 > mlen)
                return -1;
            memcpy(hs->re, msg + off, 32);
            hs->has_re = 1;
            mix_hash(&hs->ss, hs->re, 32);
            if (hs->has_psk)
                mix_key(&hs->ss, hs->re, 32);
            off += 32;
            break;
        case T_S: {
            size_t len = hs->ss.cs.has_k ? 32 + NOISE_TAGLEN : 32;
            uint8_t tmp[32 + NOISE_TAGLEN];
            if (off + len > mlen)
                return -1;
            memcpy(tmp, msg + off, len);
            if (decrypt_and_hash(&hs->ss, tmp, len, tmp) != 32)
                return -1;
            memcpy(hs->rs, tmp, 32);
            hs->has_rs = 1;
            off += len;
            break;
        }
        case T_PSK:
            if (!hs->has_psk)
                return -1;
            mix_key_and_hash(&hs->ss, hs->psk, 32);
            break;
        default:
            if (dh(hs, *t) < 0)
                return -1;
        }
    }
    if (mlen - off > pmax + NOISE_TAGLEN)
        return -1;
    {
        uint8_t *tmp = malloc(mlen - off + 1);
        if (!tmp)
            return -1;
        memcpy(tmp, msg + off, mlen - off);
        n = decrypt_and_hash(&hs->ss, tmp, mlen - off, tmp);
        if (n >= 0)
            memcpy(payload, tmp, (size_t)n);
        crypto_wipe(tmp, mlen - off);
        free(tmp);
    }
    if (n < 0)
        return -1;
    hs->msg++;
    return n;
}

void noise_hs_split(noise_hs_t *hs, noise_cipher_t *send, noise_cipher_t *recv)
{
    uint8_t o1[NOISE_HASHLEN], o2[NOISE_HASHLEN];
    noise_cipher_t c1, c2;
    hkdf(hs->ss.ck, NULL, 0, 2, o1, o2, NULL);
    init_key(&c1, o1);
    init_key(&c2, o2);
    if (hs->initiator) {
        *send = c1;
        *recv = c2;
    } else {
        *send = c2;
        *recv = c1;
    }
    crypto_wipe(o1, sizeof o1);
    crypto_wipe(o2, sizeof o2);
}

void noise_hs_wipe(noise_hs_t *hs)
{
    crypto_wipe(hs, sizeof *hs);
}
