/* snapshot.h - the cluster at a record, so that loading replays only what came after it
 *
 * $store/snapshots/<id> holds the groups, nodes and stored settings after
 * record <id>, with that record's hash (a snapshot fits one journal only) and a
 * SHA-256 of its own text. The journal stays the truth: a snapshot that does
 * not fit is skipped, and cnc fsck checks each one against a full replay.
 */
#ifndef CNC_SNAPSHOT_H
#define CNC_SNAPSHOT_H

#include "journal.h"

#define SNAP_KEEP 3 /* newest snapshots kept */

int snap_every(void); /* records between snapshots: CNC_SNAPSHOT_EVERY, default 500 */

/* the text of a snapshot of c after record id (hash: that record's) */
char *snapshot_text(const cluster_t *c, int id, const char *hash);

/* reads a snapshot's text into an empty cluster; checks its own checksum */
int snapshot_parse(const char *text, cluster_t *c, int *id, char **hash, char **err);

/* ids of the snapshots in a store, ascending; returns the count */
int snapshot_ids(const char *dir, int **ids);

/* writes $dir/snapshots/<id> (through a temporary file) and keeps the newest SNAP_KEEP */
int snapshot_write(const char *dir, const char *text, int id, char **err);

/* the cluster after the whole journal: the newest snapshot that fits, then the
 * records after it. c is cluster_init'ed and empty. Returns the snapshot's
 * record id, 0 when it replayed from the start, -1 on error */
int cluster_load(const char *dir, const journal_t *j, cluster_t *c, char **err);

/* after a write: a new snapshot when snap_every() records came since the newest */
void snapshot_maybe(const char *dir, const journal_t *j, const char *name);

#endif
