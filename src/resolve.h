/* resolve.h - what a node ends up with: precedence, references, conditions */
#ifndef CNC_RESOLVE_H
#define CNC_RESOLVE_H

#include "model.h"

typedef struct {
    char *path;
    char *value;  /* references expanded */
    char *origin; /* "node app[2]", "role app[master]", "group app", "cluster prod" */
} kv_t;

typedef struct {
    kv_t *v;
    int n;
} kvlist_t;

void kvlist_free(kvlist_t *l);

/* 0 found, 1 not set, -1 error (a reference cycle or a bad reference) */
int node_value(cluster_t *c, const node_t *n, const char *path, char **value, char **origin, char **err);
int level_value(cluster_t *c, const char *group, const char *path, char **value, char **origin, char **err);

/* every setting a node ends up with, sorted by path */
int node_state(cluster_t *c, const node_t *n, kvlist_t *out, char **err);

/* nodes an address selects, as indexes into c->nodes; no selector on a group gives all its nodes */
int addr_nodes(cluster_t *c, const addr_t *a, int **out, char **err);

/* expand {{ @ADDR }} and a whole-value @ADDR */
int expand_value(cluster_t *c, const char *value, char **out, char **err);

/* adds front[NAME].server[HOST] for every node behind a load balancer front */
int front_servers(cluster_t *c, kvlist_t *st, char **err);

#endif
