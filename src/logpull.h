/* logpull.h - pulling logs from nodes: the controller's side of logwire.h
 *
 * The process that wants the records (cnc analyse) binds one port of
 * analyse.ports (default 7600-7699, started at a random place in it; "0" lets
 * the kernel choose), and asks each node's agent through cnc serve, with a
 * token of 32 random bytes per node. The agents connect back with Noise_IK:
 * the same keys as their own connection, so a connection is taken only from
 * the key of the node a token was made for, and each token works once and
 * only for this pull. The port is closed once every node is done, and records
 * never pass through cnc serve.
 */
#ifndef CNC_LOGPULL_H
#define CNC_LOGPULL_H

#include "logread.h"
#include "logsrc.h"
#include "util.h"

#include <stdint.h>

#define LOGPULL_PORTS "7600-7699"
#define LOGPULL_IDLE_MS 60000 /* a node that sends nothing for this long is given up */

typedef struct {
    /* the caller's */
    const char *group, *host;
    int index;
    const logsrc_t *src;
    int nsrc;
    void *user;

    /* the outcome */
    char *err;           /* the node failed: why */
    int64_t skew_ms;     /* its clock minus ours, when it is surely off by more than a second; else 0 */
    long *count;         /* records per source */
    char **fmt, **serr;  /* per source: the format used, the error */
    strv_t *files;       /* per source: the files read, oldest first */

    /* logpull's own */
    uint8_t pub[32], token[32];
    int asked, claimed, done;
    int64_t asked_ms;
} pullnode_t;

/* called for every record, one block at a time under a lock: one call at a time */
typedef int (*pull_rec_fn)(void *ctx, pullnode_t *n, int src, const logrec_t *r);

/* pulls from every node; 0 when all are done (each may have failed: see err),
 * -1 with *err when it could not start. q's format and tz are not used:
 * each source has its own */
int logpull(const char *store, const char *ports, pullnode_t *nodes, int n, const logquery_t *q, pull_rec_fn fn,
            void *ctx, char **err);
/* following (q->until is not used): agents send what is written until this
 * process ends; beat is called with a node's clock at each of its PINGs (every
 * record written before it has come), and with -1 when a node stops for good
 * (err says why). Returns once every node has stopped. */
typedef void (*pull_beat_fn)(void *ctx, pullnode_t *n, int64_t ms);
int logpull_follow(const char *store, const char *ports, pullnode_t *nodes, int n, const logquery_t *q,
                   pull_rec_fn fn, pull_beat_fn beat, void *ctx, char **err);
void pullnode_free(pullnode_t *n);

#endif
