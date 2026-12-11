/* journal.h - the append-only, hash-chained change log that is cnc's store */
#ifndef CNC_JOURNAL_H
#define CNC_JOURNAL_H

#include "model.h"

/* one line of a record: a verb and its fields (a field may be NULL: "none") */
typedef struct {
    char *verb;
    char **f;
    int nf;
} op_t;

typedef struct {
    int id;
    char *time, *author, *kind, *hash, *prev;
    char *msg;
    op_t *ops;
    int nops;
    char *text; /* the record as stored */
} record_t;

typedef struct {
    record_t *r;
    int n;
    int torn;  /* the file ends in a record without its end line */
    int bad;   /* id of the first record whose hash does not match, or 0 */
    char *bad_why;
} journal_t;

op_t op_make(const char *verb, int nf, ...); /* fields are const char *, NULL allowed */
void op_free(op_t *o);

int journal_load(const char *path, journal_t *j, char **err);
void journal_free(journal_t *j);

/* appends one record and fsyncs it; returns its id */
int journal_append(const char *path, journal_t *j, const char *author, const char *kind,
                   const char *msg, const op_t *ops, int nops, char **err);

/* replays the journal into a cluster; fails on an op that does not fit */
int journal_replay(const journal_t *j, cluster_t *c, char **err);
/* only records [from, to) by position: the ones after a snapshot */
int journal_replay_range(const journal_t *j, int from, int to, cluster_t *c, char **err);

/* applies one op to the cluster; for set/rm it checks the old value when strict */
int op_apply(cluster_t *c, const op_t *o, char **err);

#endif
