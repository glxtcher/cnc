/* apply.h - bring nodes to their desired state
 *
 * A node with an enrolled agent is changed through it: its files are fetched
 * into a staging root, changed there, and what differs is sent back (apply.c).
 * Any other node is simulated by a directory that stands for its root:
 * $CNC_HOME/<cluster>/sim/<group>.<index>/etc/... (no brackets: confctl globs
 * its default paths). The
 * controller keeps what it last applied to each node in
 * $CNC_HOME/<cluster>/nodes/<group>.<index>.applied, so a plan is the
 * difference between that and what the node should have now.
 */
#ifndef CNC_APPLY_H
#define CNC_APPLY_H

#include "resolve.h"
#include "journal.h"

typedef struct {
    const char *store_dir; /* $CNC_HOME/<cluster> */
    int write;             /* -i */
    int verbose;
    int record;            /* the journal record the desired state comes from */
    const char *only;      /* apply just this layer ("front"); the others stay pending */
} apply_opts_t;

typedef struct {
    int nodes_changed;
    int nodes_failed;
    op_t *res; /* one "res" op per node that changed or failed: node, ok|failed|partial, detail */
    int nres;
} apply_result_t;

/* plans (and with o->write, applies) the given nodes; prints the plan */
int apply_nodes(cluster_t *c, const int *idx, int n, const apply_opts_t *o, apply_result_t *r);
void apply_result_free(apply_result_t *r);

/* versions of the config files cnc wrote on a node: MAJOR.MINOR.PATCH, bumped
 * by each apply that changes the file. MAJOR: a setting removed, or a restart
 * needed; MINOR: a setting added; PATCH: a value changed. Kept in
 * $CNC_HOME/<cluster>/nodes/<group>.<index>.versions, one line per version
 * (path, version, sha256 or "-" when removed, record, time); each content in
 * $CNC_HOME/<cluster>/blobs/<sha256>. */
typedef struct {
    char *path, *version, *sha, *time;
    int record;
} fver_t;
int versions_load(const char *store_dir, const node_t *nd, fver_t **out); /* oldest first */
void versions_free(fver_t *v, int n);
char *blob_path(const char *store_dir, const char *sha);

/* drift: the newest version of each config file cnc wrote, against the node's
 * file now (fetched through the agent, or read from the simulated root) */
typedef struct {
    char *path, *version, *sha;
    const char *state; /* "ok", "changed", "missing" */
    char *now;         /* the node's content, NULL if missing */
    size_t now_len;
} drift_t;
int drift_check(const char *store_dir, const node_t *nd, drift_t **out, char **err); /* -1: not reachable */
void drift_free(drift_t *d, int n);
/* adopt (the node's content becomes the next version) or revert (the last version goes back,
 * and its reload runs); 0 on success, *detail says what happened or why not */
int drift_fix(const char *store_dir, const node_t *nd, const char *path, int revert, int record, char **detail);

/* number of settings that differ between applied and desired, -1 on error */
int node_pending(cluster_t *c, const node_t *nd, const char *store_dir, int *applied_record);

/* {{ EXPR }} with + - * / over quantities and the node's own values */
int eval_calc(const kvlist_t *state, const char *expr, char **out, char **err);

/* the confctl to run: $CNC_CONFCTL, the vendored copy, or confctl in PATH */
const char *confctl_path(void);

/* removes a directory and everything in it (or a file) */
void rmtree(const char *path);

#endif
