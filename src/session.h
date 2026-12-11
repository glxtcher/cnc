/* session.h - analysis sessions: pulled logs kept compressed, read back merged
 *
 *   $store/analyse/NAME/            one session
 *   $store/analyse/NAME/info        when it was made; its mtime is when it was last used
 *   $store/analyse/NAME/NODE@SOURCE.seg  one segment per node and source
 *   $store/analyse/current          the session used when none is named
 *
 * A segment is a run of blocks, then a trailer:
 *
 *   block    u32 deflated length, u32 raw length, u32 records, i64 first ms,
 *            i64 last ms (big-endian), then the deflated columns:
 *            ms (zigzag varint deltas), seq (zigzag deltas), levels (a byte
 *            each), file + 1 (varint), offset (zigzag deltas), text lengths
 *            (varint), then every text
 *   trailer  TLV: 1 node, 2 host, 3 service, 4 source, 5 group, 6 index,
 *            7 file (repeated), 8 format, 9 pulled at (ms), 10 since, 11 until,
 *            12 records; then u32 its length and "cncseg1\n"
 *
 * Records in a block are sorted by time, then sequence. A writer holds up to
 * two blocks' worth and writes the older half, so lines a service writes a
 * little out of order still land in order; a block that starts before the
 * one before it ends begins a new run, and the merge reads each run as a
 * stream of its own. Only the block index (a few dozen bytes a block) and one
 * decoded block per run are held in memory, whatever the session's size.
 */
#ifndef CNC_SESSION_H
#define CNC_SESSION_H

#include "logread.h"
#include "util.h"

#include <regex.h>
#include <stdint.h>
#include <sys/types.h>

#define SEG_BLOCK_RECORDS 4096
#define SEG_BLOCK_BYTES (256u * 1024)
#define ANALYSE_MAX_DEFAULT (2ull << 30) /* analyse.max */
#define ANALYSE_EXPIRE_DAYS 7

typedef struct {
    off_t off;            /* where its header starts */
    int64_t first, last;  /* its records' times */
    uint32_t n, zlen, rawlen;
    int run;
} segblk_t;

typedef struct {
    char *path;
    char *node, *host, *service, *source, *group, *format;
    int index;
    strv_t files;
    int64_t pulled, since, until;
    uint64_t records;
    off_t size;
    segblk_t *blk;
    int nblk, nruns;
} segment_t;

typedef struct {
    char *dir, *name;
    segment_t *seg;
    int nseg;
} asession_t;

/* ---- writing a segment ---- */

typedef struct segw segw_t;

typedef struct {
    const char *node, *host, *service, *source, *group, *format;
    int index;
    const strv_t *files;
    int64_t since, until;
} segmeta_t;

/* a segment that takes the place of the node's and source's one when it is closed */
segw_t *segw_open(const char *dir, const char *node, const char *source, char **err);
int segw_add(segw_t *w, const logrec_t *r);
uint64_t segw_records(const segw_t *w);
off_t segw_bytes(const segw_t *w);
/* writes what is held and the trailer, and puts it in place; -1 with *err */
int segw_close(segw_t *w, const segmeta_t *m, char **err);
void segw_abort(segw_t *w); /* leaves the old segment as it was */

/* ---- sessions ---- */

/* "-s NAME", else the current one, else "default"; a malloc'd name */
char *asession_pick(const char *store, const char *name);
int asession_name_ok(const char *name);
/* create: make it if it is not there. Marks it used. -1 with *err */
int asession_open(const char *store, const char *name, int create, asession_t *s, char **err);
void asession_close(asession_t *s);
int asession_set_current(const char *store, const char *name);

typedef struct {
    char *name;
    off_t size;
    uint64_t records;
    int segments;
    time_t used, created;
    int64_t first, last;
} asession_info_t;

int asession_list(const char *store, asession_info_t **out); /* sorted by name */
void asession_info_free(asession_info_t *v, int n);
int asession_drop(const char *store, const char *name, char **err);
/* removes sessions not used for days; returns how many */
int asession_expire(const char *store, int days);
/* drops the oldest blocks until the session holds at most max bytes; returns blocks dropped, -1 with *err */
long asession_trim(asession_t *s, uint64_t max, char **err);

/* ---- reading merged ---- */

typedef struct {
    int64_t since, until; /* 0 = open */
    int min_level;
    const regex_t *grep;
    const unsigned char *pick; /* NULL, or per segment: 1 to read it */
} aquery_t;

typedef struct amerge amerge_t;

/* the records of every picked segment, ordered by time, host, service, then sequence */
amerge_t *amerge_open(asession_t *s, const aquery_t *q, char **err);
/* 1 and the record (valid until the next call), 0 at the end, -1 with *err */
int amerge_next(amerge_t *m, int *seg, logrec_t *r, char **err);
void amerge_close(amerge_t *m);

#endif
