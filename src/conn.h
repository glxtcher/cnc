/* conn.h - the cnc wire protocol: a Noise handshake, then framed, typed messages
 *
 * Before the handshake the client sends a prelude in the clear:
 *
 *   "cnc1" 'I'                 an enrolled agent, Noise_IK
 *   "cnc1" 'X' <8-byte id>     enrollment, Noise_XXpsk3; the id names the one-time token
 *
 * Every later frame is u16 length + one Noise message. Inside a frame:
 *
 *   u8 type, u32 stream, u32 seq, u8 flags (bit 0: more frames follow), body
 *
 * A message longer than one frame is split; frames of one message are never
 * interleaved with another's, as sends are serialized per connection.
 * Bodies are TLV: u8 tag, u32 length, bytes (big-endian lengths).
 *
 * Blocking and non-blocking fds both work. On a non-blocking fd a libtp task
 * waits in io_wait, which suspends it (see io.h).
 */
#ifndef CNC_CONN_H
#define CNC_CONN_H

#include "noise.h"
#include "../vendor/libtp/tp.h"

#include <stddef.h>
#include <stdint.h>

#define CNC_PROLOGUE "cnc/1"
#define CNC_PORT 7531
#define CONN_HANDSHAKE_MS 10000 /* the prelude and handshake must finish within this */

enum {
    MSG_HELLO = 1,   /* agent: version, last applied record, backends */
    MSG_FACTS,       /* agent: facts */
    MSG_READ,        /* either: read a resolved value */
    MSG_VALUE,
    MSG_FETCH,       /* controller: send me this managed file */
    MSG_FILE,
    MSG_APPLY,       /* controller: record id, files with expected old hash, actions */
    MSG_RESULT,
    MSG_DRIFT,       /* agent: a managed file or fact changed outside cnc */
    MSG_STEP,        /* controller: one maintenance step */
    MSG_CANCEL,
    MSG_PAUSE,
    MSG_RESUME,
    MSG_PING,
    MSG_PONG,
    MSG_COMPLETE,    /* either: shell completion */
    MSG_CANDIDATES,
    MSG_ENROLL,      /* agent, during enrollment: group, hostname, roles */
    MSG_ERROR,
    MSG_LOGQ,        /* controller: send these logs to a port of mine (logwire.h) */
    MSG_LOGBLOCK,    /* agent, on that port: records */
    MSG_LOGEND,      /* agent, on that port: a source is done */
    MSG_CHECKS,      /* controller: the checks this node runs (mon.h) */
    MSG_CHECK,       /* agent: check states, on a change and once a minute */
};

typedef struct {
    uint8_t type;
    uint32_t stream, seq;
    uint8_t *body;
    size_t len;
} msg_t;

typedef struct {
    int fd;
    noise_cipher_t tx, rx;
    uint8_t peer[32];        /* the peer's static public key */
    noise_pattern_t pattern;
    uint32_t seq;
    int timeout_ms;          /* per wait on a non-blocking fd; -1 (after the handshake): none */
    task_mutex send_lock;    /* holding it across a suspended wait is fine */
} conn_t;

/* looks up the psk for an enrollment token id; 0 found, -1 not */
typedef int (*psk_lookup_fn)(const uint8_t id[8], uint8_t psk[32], void *ctx);

int conn_connect(conn_t *c, int fd, noise_pattern_t p, const uint8_t s[32], const uint8_t *rs,
                 const uint8_t *psk, const uint8_t *psk_id);
/* accepts either pattern; *pattern says which one the client used */
int conn_accept_any(conn_t *c, int fd, const uint8_t s[32], psk_lookup_fn lookup, void *ctx);
/* accepts only pattern p, with a fixed psk for XXpsk3 (tests) */
int conn_accept(conn_t *c, int fd, noise_pattern_t p, const uint8_t s[32], const uint8_t *psk);

int conn_send(conn_t *c, uint8_t type, uint32_t stream, const uint8_t *body, size_t len);
int conn_recv(conn_t *c, msg_t *m); /* -1: closed or broken */
void conn_close(conn_t *c);
void msg_free(msg_t *m);

/* TLV bodies */
typedef struct {
    uint8_t *buf;
    size_t len, cap;
} tlv_t;

void tlv_add(tlv_t *t, uint8_t tag, const uint8_t *v, size_t n);
void tlv_add_str(tlv_t *t, uint8_t tag, const char *s);
void tlv_add_u32(tlv_t *t, uint8_t tag, uint32_t v);
void tlv_free(tlv_t *t);
/* the nth (0-based) field with this tag */
int tlv_get(const uint8_t *buf, size_t len, uint8_t tag, int nth, const uint8_t **v, size_t *vl);
uint32_t tlv_get_u32(const uint8_t *buf, size_t len, uint8_t tag, int nth);
char *tlv_get_str(const uint8_t *buf, size_t len, uint8_t tag, int nth); /* malloc'd, NULL if absent */

#endif
