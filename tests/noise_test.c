/* noise_test.c - the Noise layer against cacophony's vectors, and the framed connection over a socketpair */
#include "conn.h"
#include "noise.h"
#include "noise_vectors.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static int fails, runs;

#define CHECK(cond)                                                              \
    do {                                                                         \
        runs++;                                                                  \
        if (!(cond)) {                                                           \
            fails++;                                                             \
            fprintf(stderr, "%s:%d: FAIL: %s\n", __FILE__, __LINE__, #cond);    \
        }                                                                        \
    } while (0)

static size_t unhex(const char *s, uint8_t *out)
{
    size_t n = strlen(s) / 2;
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        sscanf(s + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
    return n;
}

static void test_vector(const nv_t *v)
{
    noise_pattern_t p = strstr(v->name, "_IK_") ? NOISE_IK : NOISE_XXPSK3;
    uint8_t prologue[64], is[32], ie[32], irs[32], rs_[32], re[32], psk[32], hh[64], rs_pub[32];
    size_t plen = unhex(v->prologue, prologue);
    noise_hs_t ini, resp;
    noise_cipher_t isend, irecv, rsend, rrecv;
    int nhs;

    unhex(v->init_static, is);
    unhex(v->init_ephemeral, ie);
    unhex(v->resp_static, rs_);
    unhex(v->resp_ephemeral, re);
    unhex(v->handshake_hash, hh);
    if (*v->psk)
        unhex(v->psk, psk);
    noise_pubkey(rs_, rs_pub);
    if (*v->init_remote_static) {
        unhex(v->init_remote_static, irs);
        CHECK(!memcmp(irs, rs_pub, 32));
    }
    noise_hs_init(&ini, p, 1, prologue, plen, is, p == NOISE_IK ? rs_pub : NULL, *v->psk ? psk : NULL, ie);
    noise_hs_init(&resp, p, 0, prologue, plen, rs_, NULL, *v->psk ? psk : NULL, re);
    nhs = noise_hs_messages(&ini);

    for (int i = 0; i < v->nmsgs; i++) {
        uint8_t payload[1024], want[1024], buf[2048], got[1024];
        size_t pl = unhex(v->msgs[i].payload, payload), wl = unhex(v->msgs[i].ciphertext, want);
        int from_init = i % 2 == 0;
        long n, m;
        if (i < nhs) {
            n = noise_hs_write(from_init ? &ini : &resp, payload, pl, buf, sizeof buf);
            CHECK(n == (long)wl && !memcmp(buf, want, wl));
            m = noise_hs_read(from_init ? &resp : &ini, buf, (size_t)n, got, sizeof got);
            CHECK(m == (long)pl && !memcmp(got, payload, pl));
            if (i == nhs - 1) {
                CHECK(!memcmp(ini.ss.h, hh, 64));
                CHECK(!memcmp(resp.ss.h, hh, 64));
                noise_hs_split(&ini, &isend, &irecv);
                noise_hs_split(&resp, &rsend, &rrecv);
            }
        } else {
            n = noise_encrypt(from_init ? &isend : &rsend, NULL, 0, payload, pl, buf);
            CHECK(n == (long)wl && !memcmp(buf, want, wl));
            m = noise_decrypt(from_init ? &rrecv : &irecv, NULL, 0, buf, (size_t)n, got);
            CHECK(m == (long)pl && !memcmp(got, payload, pl));
        }
    }
}

static void test_tamper(void)
{
    uint8_t is[32], ip[32], rs_[32], rp[32], buf[256], got[256];
    noise_hs_t ini, resp;
    long n;
    noise_keypair(is, ip);
    noise_keypair(rs_, rp);
    noise_hs_init(&ini, NOISE_IK, 1, (const uint8_t *)"cnc/1", 5, is, rp, NULL, NULL);
    noise_hs_init(&resp, NOISE_IK, 0, (const uint8_t *)"cnc/1", 5, rs_, NULL, NULL, NULL);
    n = noise_hs_write(&ini, (const uint8_t *)"hi", 2, buf, sizeof buf);
    CHECK(n > 0);
    buf[40] ^= 1; /* inside the encrypted static key */
    CHECK(noise_hs_read(&resp, buf, (size_t)n, got, sizeof got) < 0);

    /* the wrong responder key: the initiator's first message does not decrypt */
    {
        uint8_t other[32], otherp[32];
        noise_keypair(other, otherp);
        noise_hs_init(&ini, NOISE_IK, 1, (const uint8_t *)"cnc/1", 5, is, otherp, NULL, NULL);
        noise_hs_init(&resp, NOISE_IK, 0, (const uint8_t *)"cnc/1", 5, rs_, NULL, NULL, NULL);
        n = noise_hs_write(&ini, NULL, 0, buf, sizeof buf);
        CHECK(noise_hs_read(&resp, buf, (size_t)n, got, sizeof got) < 0);
    }
    /* a wrong psk fails enrollment */
    {
        uint8_t psk1[32] = {1}, psk2[32] = {2};
        noise_hs_init(&ini, NOISE_XXPSK3, 1, (const uint8_t *)"cnc/1", 5, is, NULL, psk1, NULL);
        noise_hs_init(&resp, NOISE_XXPSK3, 0, (const uint8_t *)"cnc/1", 5, rs_, NULL, psk2, NULL);
        n = noise_hs_write(&ini, NULL, 0, buf, sizeof buf);
        CHECK(noise_hs_read(&resp, buf, (size_t)n, got, sizeof got) == 0);
        n = noise_hs_write(&resp, NULL, 0, buf, sizeof buf);
        CHECK(noise_hs_read(&ini, buf, (size_t)n, got, sizeof got) == 0);
        n = noise_hs_write(&ini, NULL, 0, buf, sizeof buf);
        CHECK(noise_hs_read(&resp, buf, (size_t)n, got, sizeof got) < 0);
    }
}

/* the framed connection: handshake, a small and a 200 KB message, both ways */
static void test_conn(noise_pattern_t p)
{
    int sv[2];
    uint8_t is[32], ip[32], rs_[32], rp[32], psk[32];
    pid_t pid;
    size_t big = 200 * 1024;
    uint8_t *blob = malloc(big);

    noise_keypair(is, ip);
    noise_keypair(rs_, rp);
    noise_random(psk, sizeof psk);
    for (size_t i = 0; i < big; i++)
        blob[i] = (uint8_t)(i * 7);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    pid = fork();
    if (pid == 0) {
        /* the responder echoes each message back with type + 1 */
        conn_t c;
        msg_t m;
        close(sv[0]);
        if (conn_accept(&c, sv[1], p, rs_, p == NOISE_XXPSK3 ? psk : NULL) < 0)
            _exit(1);
        while (conn_recv(&c, &m) == 0) {
            if (conn_send(&c, (uint8_t)(m.type + 1), m.stream, m.body, m.len) < 0)
                _exit(2);
            msg_free(&m);
        }
        _exit(0);
    }
    close(sv[1]);
    {
        conn_t c;
        msg_t m;
        int status;
        CHECK(conn_connect(&c, sv[0], p, is, p == NOISE_IK ? rp : NULL, p == NOISE_XXPSK3 ? psk : NULL, NULL) == 0);
        CHECK(!memcmp(c.peer, rp, 32)); /* both patterns end with the peer's static key known */
        CHECK(conn_send(&c, MSG_PING, 0, (const uint8_t *)"x", 1) == 0);
        CHECK(conn_recv(&c, &m) == 0 && m.type == MSG_PING + 1 && m.len == 1 && m.body[0] == 'x');
        msg_free(&m);
        CHECK(conn_send(&c, MSG_FILE, 7, blob, big) == 0);
        CHECK(conn_recv(&c, &m) == 0 && m.type == MSG_FILE + 1 && m.stream == 7 && m.len == big &&
              !memcmp(m.body, blob, big));
        msg_free(&m);
        conn_close(&c);
        waitpid(pid, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    free(blob);
}

static void test_tlv(void)
{
    tlv_t t = {0};
    const uint8_t *v;
    size_t vl;
    tlv_add_str(&t, 1, "app[0]");
    tlv_add_u32(&t, 2, 412);
    tlv_add(&t, 3, (const uint8_t *)"\0\1", 2);
    CHECK(tlv_get(t.buf, t.len, 1, 0, &v, &vl) == 0 && vl == 6 && !memcmp(v, "app[0]", 6));
    CHECK(tlv_get_u32(t.buf, t.len, 2, 0) == 412);
    CHECK(tlv_get(t.buf, t.len, 3, 0, &v, &vl) == 0 && vl == 2 && v[1] == 1);
    CHECK(tlv_get(t.buf, t.len, 9, 0, &v, &vl) < 0);
    tlv_add_str(&t, 1, "app[1]");
    CHECK(tlv_get(t.buf, t.len, 1, 1, &v, &vl) == 0 && !memcmp(v, "app[1]", 6));
    /* a length that runs past the end is refused */
    CHECK(tlv_get(t.buf, t.len - 1, 1, 1, &v, &vl) < 0);
    tlv_free(&t);
}

int main(void)
{
    for (size_t i = 0; i < sizeof noise_vectors / sizeof noise_vectors[0]; i++)
        test_vector(&noise_vectors[i]);
    test_tamper();
    test_tlv();
    test_conn(NOISE_IK);
    test_conn(NOISE_XXPSK3);
    printf("noise: %d checks, %d failed\n", runs, fails);
    return fails ? 1 : 0;
}
