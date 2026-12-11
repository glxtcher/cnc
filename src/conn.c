/* conn.c - the cnc wire protocol: a Noise handshake, then framed, typed messages */
#include "conn.h"
#include "io.h"
#include "../vendor/monocypher/monocypher.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define HDR 10
#define MAXPLAIN (NOISE_MAXMSG - NOISE_TAGLEN)
#define MAXCHUNK (MAXPLAIN - HDR)
#define MAXBODY (64u * 1024 * 1024) /* one message, reassembled */

/* a non-blocking fd waits in io_wait: suspended, in a libtp task */
static int write_all(int fd, const void *buf, size_t n, int timeout_ms)
{
    const uint8_t *p = buf;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            if ((errno == EAGAIN || errno == EWOULDBLOCK) && io_wait(fd, POLLOUT, timeout_ms) == 0)
                continue;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int read_all(int fd, void *buf, size_t n, int timeout_ms)
{
    uint8_t *p = buf;
    while (n) {
        ssize_t r = read(fd, p, n);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            if ((errno == EAGAIN || errno == EWOULDBLOCK) && io_wait(fd, POLLIN, timeout_ms) == 0)
                continue;
            return -1;
        }
        if (r == 0)
            return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

static int send_raw(int fd, const uint8_t *msg, size_t n, int timeout_ms)
{
    uint8_t *f = malloc(n + 2);
    int rc;
    if (!f || n > NOISE_MAXMSG) {
        free(f);
        return -1;
    }
    f[0] = (uint8_t)(n >> 8);
    f[1] = (uint8_t)n;
    memcpy(f + 2, msg, n);
    rc = write_all(fd, f, n + 2, timeout_ms);
    free(f);
    return rc;
}

static long recv_raw(int fd, uint8_t *buf, int timeout_ms)
{
    uint8_t l[2];
    size_t n;
    if (read_all(fd, l, 2, timeout_ms) < 0)
        return -1;
    n = (size_t)l[0] << 8 | l[1];
    if (read_all(fd, buf, n, timeout_ms) < 0)
        return -1;
    return (long)n;
}

static int handshake(conn_t *c, noise_hs_t *hs)
{
    uint8_t *buf = malloc(NOISE_MAXMSG), payload[64];
    int rc = -1;
    if (!buf)
        return -1;
    while (hs->msg < noise_hs_messages(hs)) {
        long n;
        if (noise_hs_my_turn(hs)) {
            n = noise_hs_write(hs, NULL, 0, buf, NOISE_MAXMSG);
            if (n < 0 || send_raw(c->fd, buf, (size_t)n, c->timeout_ms) < 0)
                goto out;
        } else {
            n = recv_raw(c->fd, buf, c->timeout_ms);
            if (n < 0 || noise_hs_read(hs, buf, (size_t)n, payload, sizeof payload) < 0)
                goto out;
        }
    }
    if (!hs->has_rs)
        goto out;
    memcpy(c->peer, hs->rs, 32);
    noise_hs_split(hs, &c->tx, &c->rx);
    rc = 0;
out:
    noise_hs_wipe(hs);
    free(buf);
    return rc;
}

static void conn_init(conn_t *c, int fd, noise_pattern_t p)
{
    memset(c, 0, sizeof *c);
    c->fd = fd;
    c->pattern = p;
    c->timeout_ms = CONN_HANDSHAKE_MS;
}

int conn_connect(conn_t *c, int fd, noise_pattern_t p, const uint8_t s[32], const uint8_t *rs,
                 const uint8_t *psk, const uint8_t *psk_id)
{
    noise_hs_t hs;
    uint8_t prelude[13] = {'c', 'n', 'c', '1', p == NOISE_IK ? 'I' : 'X'};
    size_t pl = 5;

    conn_init(c, fd, p);
    if (p == NOISE_XXPSK3) {
        if (!psk)
            return -1;
        if (psk_id)
            memcpy(prelude + 5, psk_id, 8);
        pl = 13;
    } else if (!rs) {
        return -1;
    }
    if (write_all(fd, prelude, pl, c->timeout_ms) < 0)
        return -1;
    noise_hs_init(&hs, p, 1, (const uint8_t *)CNC_PROLOGUE, strlen(CNC_PROLOGUE), s, rs, psk, NULL);
    if (handshake(c, &hs) < 0)
        return -1;
    /* IK: the responder must be the key we asked for */
    if (rs && crypto_verify32(c->peer, rs) != 0)
        return -1;
    c->timeout_ms = -1;
    return 0;
}

int conn_accept_any(conn_t *c, int fd, const uint8_t s[32], psk_lookup_fn lookup, void *ctx)
{
    uint8_t prelude[13], psk[32];
    noise_hs_t hs;
    noise_pattern_t p;
    int rc;

    if (read_all(fd, prelude, 5, CONN_HANDSHAKE_MS) < 0 || memcmp(prelude, "cnc1", 4))
        return -1;
    if (prelude[4] == 'I') {
        p = NOISE_IK;
    } else if (prelude[4] == 'X') {
        p = NOISE_XXPSK3;
        if (read_all(fd, prelude + 5, 8, CONN_HANDSHAKE_MS) < 0 || !lookup || lookup(prelude + 5, psk, ctx) < 0)
            return -1;
    } else {
        return -1;
    }
    conn_init(c, fd, p);
    noise_hs_init(&hs, p, 0, (const uint8_t *)CNC_PROLOGUE, strlen(CNC_PROLOGUE), s, NULL,
                  p == NOISE_XXPSK3 ? psk : NULL, NULL);
    rc = handshake(c, &hs);
    crypto_wipe(psk, sizeof psk);
    if (rc == 0)
        c->timeout_ms = -1;
    return rc;
}

typedef struct {
    noise_pattern_t want;
    const uint8_t *psk;
} fixed_t;

static int fixed_lookup(const uint8_t id[8], uint8_t psk[32], void *ctx)
{
    fixed_t *f = ctx;
    (void)id;
    if (!f->psk)
        return -1;
    memcpy(psk, f->psk, 32);
    return 0;
}

int conn_accept(conn_t *c, int fd, noise_pattern_t p, const uint8_t s[32], const uint8_t *psk)
{
    fixed_t f = {p, psk};
    if (conn_accept_any(c, fd, s, fixed_lookup, &f) < 0)
        return -1;
    return c->pattern == p ? 0 : -1;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

int conn_send(conn_t *c, uint8_t type, uint32_t stream, const uint8_t *body, size_t len)
{
    uint8_t *plain = malloc(MAXPLAIN), *ct = malloc(NOISE_MAXMSG);
    size_t off = 0;
    int rc = 0;

    if (!plain || !ct || len > MAXBODY) {
        free(plain);
        free(ct);
        return -1;
    }
    task_mutex_lock(&c->send_lock);
    do {
        size_t chunk = len - off > MAXCHUNK ? MAXCHUNK : len - off;
        long n;
        plain[0] = type;
        put32(plain + 1, stream);
        put32(plain + 5, c->seq++);
        plain[9] = off + chunk < len ? 1 : 0;
        if (chunk)
            memcpy(plain + HDR, body + off, chunk);
        n = noise_encrypt(&c->tx, NULL, 0, plain, HDR + chunk, ct);
        if (n < 0 || send_raw(c->fd, ct, (size_t)n, c->timeout_ms) < 0) {
            rc = -1;
            break;
        }
        off += chunk;
    } while (off < len);
    task_mutex_unlock(&c->send_lock);
    crypto_wipe(plain, MAXPLAIN);
    free(plain);
    free(ct);
    return rc;
}

int conn_recv(conn_t *c, msg_t *m)
{
    uint8_t *ct = malloc(NOISE_MAXMSG), *plain = malloc(NOISE_MAXMSG);
    int rc = -1, first = 1;

    memset(m, 0, sizeof *m);
    if (!ct || !plain)
        goto out;
    for (;;) {
        long n = recv_raw(c->fd, ct, c->timeout_ms), p;
        size_t chunk;
        if (n < 0)
            goto out;
        p = noise_decrypt(&c->rx, NULL, 0, ct, (size_t)n, plain);
        if (p < HDR)
            goto out;
        chunk = (size_t)p - HDR;
        if (first) {
            m->type = plain[0];
            m->stream = get32(plain + 1);
            m->seq = get32(plain + 5);
            first = 0;
        } else if (plain[0] != m->type || get32(plain + 1) != m->stream) {
            goto out; /* frames of two messages mixed: a broken peer */
        }
        if (m->len + chunk > MAXBODY)
            goto out;
        {
            uint8_t *nb = realloc(m->body, m->len + chunk + 1);
            if (!nb)
                goto out;
            m->body = nb;
        }
        memcpy(m->body + m->len, plain + HDR, chunk);
        m->len += chunk;
        m->body[m->len] = 0; /* bodies that are text can be used as C strings */
        if (!(plain[9] & 1))
            break;
    }
    rc = 0;
out:
    if (rc < 0)
        msg_free(m);
    free(ct);
    if (plain) {
        crypto_wipe(plain, NOISE_MAXMSG);
        free(plain);
    }
    return rc;
}

void conn_close(conn_t *c)
{
    if (c->fd >= 0)
        close(c->fd);
    c->fd = -1;
    crypto_wipe(&c->tx, sizeof c->tx);
    crypto_wipe(&c->rx, sizeof c->rx);
}

void msg_free(msg_t *m)
{
    free(m->body);
    memset(m, 0, sizeof *m);
}

/* ---- TLV ---- */

void tlv_add(tlv_t *t, uint8_t tag, const uint8_t *v, size_t n)
{
    if (t->len + 5 + n > t->cap) {
        size_t cap = t->cap ? t->cap : 64;
        while (cap < t->len + 5 + n)
            cap *= 2;
        t->buf = realloc(t->buf, cap);
        if (!t->buf)
            abort();
        t->cap = cap;
    }
    t->buf[t->len] = tag;
    put32(t->buf + t->len + 1, (uint32_t)n);
    if (n)
        memcpy(t->buf + t->len + 5, v, n);
    t->len += 5 + n;
}

void tlv_add_str(tlv_t *t, uint8_t tag, const char *s)
{
    tlv_add(t, tag, (const uint8_t *)s, strlen(s));
}

void tlv_add_u32(tlv_t *t, uint8_t tag, uint32_t v)
{
    uint8_t b[4];
    put32(b, v);
    tlv_add(t, tag, b, 4);
}

void tlv_free(tlv_t *t)
{
    free(t->buf);
    memset(t, 0, sizeof *t);
}

int tlv_get(const uint8_t *buf, size_t len, uint8_t tag, int nth, const uint8_t **v, size_t *vl)
{
    size_t off = 0;
    while (off + 5 <= len) {
        uint32_t n = get32(buf + off + 1);
        if (n > len - off - 5)
            return -1;
        if (buf[off] == tag && nth-- == 0) {
            *v = buf + off + 5;
            *vl = n;
            return 0;
        }
        off += 5 + n;
    }
    return -1;
}

uint32_t tlv_get_u32(const uint8_t *buf, size_t len, uint8_t tag, int nth)
{
    const uint8_t *v;
    size_t vl;
    if (tlv_get(buf, len, tag, nth, &v, &vl) < 0 || vl != 4)
        return 0;
    return get32(v);
}

char *tlv_get_str(const uint8_t *buf, size_t len, uint8_t tag, int nth)
{
    const uint8_t *v;
    size_t vl;
    char *s;
    if (tlv_get(buf, len, tag, nth, &v, &vl) < 0)
        return NULL;
    s = malloc(vl + 1);
    if (!s)
        abort();
    memcpy(s, v, vl);
    s[vl] = 0;
    return s;
}
