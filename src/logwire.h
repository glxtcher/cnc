/* logwire.h - log records between cncd and the controller
 *
 * The controller asks over the agent's own connection (MSG_LOGQ), and the
 * records come back on a second connection that the agent opens to a port the
 * controller picked for this one pull:
 *
 *   LOGQ      controller -> agent, on the agent's connection
 *             1 port (u32), 2 token (32 bytes), 3 source (repeated, nested:
 *             1 name, 2 path, 3 journal, 4 format, 5 tz, 6 redact, 7 service),
 *             4 since ms, 5 until ms (decimal), 6 lowest level (u32), 7 grep,
 *             8 follow (u32 1: stay, and send what is written from now on)
 *   answer    VALUE: 1 the node's clock in ms (decimal), sent once the second
 *             connection is up; ERROR when the agent could not open it
 *
 *   then on the second connection, Noise_IK with the same keys as the first:
 *   HELLO     agent: 1 token
 *   LOGBLOCK  agent: stream = the source's place in the LOGQ; 1 records,
 *             deflated, 2 their length, 3 their number
 *   LOGEND    agent: stream = the source; 1 records sent (decimal), 2 format
 *             used, 3 error (absent if none), 4 files read (repeated, in the
 *             order the records' file numbers count). When following, it
 *             marks the end of what was there before, and the source goes on
 *   PING      agent, when following, after each round of blocks (every
 *             500 ms): 1 its clock in ms (decimal); every record written
 *             before then has been sent
 *
 * Records in a block, before deflate, each:
 *   varint zigzag(ms - previous ms), u8 level, varint (seq - previous seq),
 *   varint file + 1 (0: the journal), varint offset, varint length, text
 * Deltas start from 0 in every block, so each block reads on its own.
 */
#ifndef CNC_LOGWIRE_H
#define CNC_LOGWIRE_H

#include "conn.h"
#include "logread.h"
#include "logsrc.h"
#include "util.h"

#define LOGBLOCK_RAW (256u * 1024)  /* a block goes out once it holds this much */
#define LOGBLOCK_MAX (8u << 20)     /* and is refused above this, decompressed */
#define LOG_TOKEN 32
#define LOG_BEAT_MS 500 /* a following agent sends what is new, and a PING, this often */

typedef struct {
    sb_t raw;
    uint32_t n;
    int64_t prev_ms;
    uint64_t prev_seq;
} logblock_t;

void logblock_add(logblock_t *b, const logrec_t *r);
/* the MSG_LOGBLOCK body; empties the block */
void logblock_take(logblock_t *b, tlv_t *body);
void logblock_free(logblock_t *b);
/* passes the records of a LOGBLOCK body to fn, in order; -1 with *err.
 * A non-zero return from fn stops it, and is returned */
int logblock_read(const uint8_t *body, size_t len, logrec_fn fn, void *ctx, char **err);

typedef struct {
    uint32_t port;
    uint8_t token[LOG_TOKEN];
    logsrc_t *src;
    int nsrc;
    int64_t since, until;
    int min_level;
    char *grep;
    int follow;
} logq_t;

void logq_encode(const logq_t *q, tlv_t *t);
int logq_decode(const uint8_t *body, size_t len, logq_t *q, char **err); /* q owns what it holds */
void logq_free(logq_t *q);

#endif
