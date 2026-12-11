/* model.h - the cluster tree: groups, nodes, settings, addresses */
#ifndef CNC_MODEL_H
#define CNC_MODEL_H

#include "util.h"

typedef struct {
    char *name;   /* full group path: "lb.web" */
    strv_t roles; /* declared roles, in order: earlier wins on conflicts */
} group_t;

typedef struct {
    char *group;
    int index;
    char *host;
    strv_t roles;
    /* facts its agent reported (hw.ram, os.id, ...); they win over stored settings */
    strv_t fact_paths, fact_values;
} node_t;

typedef enum { LV_CLUSTER, LV_GROUP, LV_ROLE, LV_NODE } level_t;

typedef struct {
    level_t lv;
    char *group; /* LV_GROUP, LV_ROLE, LV_NODE */
    char *role;  /* LV_ROLE */
    int index;   /* LV_NODE */
    char *path;  /* setting path below the level: "net.vpc.ipv4" */
    char *value;
} setting_t;

typedef struct {
    char *name;
    group_t *groups;
    int ngroups;
    node_t *nodes;
    int nnodes;
    setting_t *settings;
    int nsettings;
} cluster_t;

/* a parsed address */
typedef enum {
    SEL_NONE,  /* no [..]: the group (or cluster) itself */
    SEL_INDEX,
    SEL_RANGE,
    SEL_ALL,
    SEL_ROLE,
    SEL_HOST,
    SEL_EXPR,
} seltype_t;

typedef struct {
    level_t lv;      /* LV_CLUSTER or LV_GROUP before the selector is applied */
    char *group;     /* NULL for cluster level */
    seltype_t sel;
    int lo, hi;      /* SEL_INDEX (lo), SEL_RANGE */
    char *word;      /* SEL_ROLE, SEL_HOST, SEL_EXPR */
    char *path;      /* "" when the address stops at the group or node */
} addr_t;

void cluster_init(cluster_t *c, const char *name);
void cluster_free(cluster_t *c);

group_t *find_group(cluster_t *c, const char *name);
node_t *find_node(cluster_t *c, const char *group, int index);
group_t *add_group(cluster_t *c, const char *name, const strv_t *roles);
node_t *add_node(cluster_t *c, const char *group, int index, const char *host, const strv_t *roles);
int next_index(cluster_t *c, const char *group);
int node_has_role(const node_t *n, const char *role);
const char *node_fact(const node_t *n, const char *path); /* NULL if not reported */

/* the stored value at exactly this level and path, or NULL */
setting_t *find_setting(cluster_t *c, level_t lv, const char *group, const char *role, int index,
                        const char *path);
/* set (value != NULL) or remove (value == NULL); returns the old value, caller frees */
char *put_setting(cluster_t *c, level_t lv, const char *group, const char *role, int index,
                  const char *path, const char *value);

/* canonical key of a level plus path: prod.app[master].x, prod.app[2].x */
char *setting_key(cluster_t *c, level_t lv, const char *group, const char *role, int index,
                  const char *path);
char *node_name(const node_t *n); /* app[2] */

/* addresses; on error returns -1 and sets *err */
int addr_parse(cluster_t *c, const char *s, addr_t *a, char **err);
void addr_free(addr_t *a);

/* level an address writes to: fails for selectors that pick several nodes */
int addr_level(cluster_t *c, const addr_t *a, level_t *lv, char **role, int *index, char **err);

#endif
