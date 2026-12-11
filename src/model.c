/* model.c - the cluster tree: groups, nodes, settings, addresses */
#include "model.h"

#include <stdlib.h>
#include <string.h>

void cluster_init(cluster_t *c, const char *name)
{
    memset(c, 0, sizeof *c);
    c->name = xstrdup(name);
}

void cluster_free(cluster_t *c)
{
    for (int i = 0; i < c->ngroups; i++) {
        free(c->groups[i].name);
        strv_free(&c->groups[i].roles);
    }
    for (int i = 0; i < c->nnodes; i++) {
        free(c->nodes[i].group);
        free(c->nodes[i].host);
        strv_free(&c->nodes[i].roles);
        strv_free(&c->nodes[i].fact_paths);
        strv_free(&c->nodes[i].fact_values);
    }
    for (int i = 0; i < c->nsettings; i++) {
        free(c->settings[i].group);
        free(c->settings[i].role);
        free(c->settings[i].path);
        free(c->settings[i].value);
    }
    free(c->groups);
    free(c->nodes);
    free(c->settings);
    free(c->name);
    memset(c, 0, sizeof *c);
}

group_t *find_group(cluster_t *c, const char *name)
{
    for (int i = 0; i < c->ngroups; i++)
        if (strcmp(c->groups[i].name, name) == 0)
            return &c->groups[i];
    return NULL;
}

node_t *find_node(cluster_t *c, const char *group, int index)
{
    for (int i = 0; i < c->nnodes; i++)
        if (c->nodes[i].index == index && strcmp(c->nodes[i].group, group) == 0)
            return &c->nodes[i];
    return NULL;
}

static strv_t strv_copy(const strv_t *a)
{
    strv_t b = {0};
    for (int i = 0; a && i < a->n; i++)
        strv_push(&b, xstrdup(a->v[i]));
    return b;
}

group_t *add_group(cluster_t *c, const char *name, const strv_t *roles)
{
    group_t *g;
    c->groups = xrealloc(c->groups, sizeof(group_t) * (size_t)(c->ngroups + 1));
    g = &c->groups[c->ngroups++];
    g->name = xstrdup(name);
    g->roles = strv_copy(roles);
    return g;
}

node_t *add_node(cluster_t *c, const char *group, int index, const char *host, const strv_t *roles)
{
    node_t *n;
    c->nodes = xrealloc(c->nodes, sizeof(node_t) * (size_t)(c->nnodes + 1));
    n = &c->nodes[c->nnodes++];
    n->group = xstrdup(group);
    n->index = index;
    n->host = xstrdup(host);
    n->roles = strv_copy(roles);
    memset(&n->fact_paths, 0, sizeof n->fact_paths);
    memset(&n->fact_values, 0, sizeof n->fact_values);
    return n;
}

const char *node_fact(const node_t *n, const char *path)
{
    int i = strv_find(&n->fact_paths, path);
    return i < 0 ? NULL : n->fact_values.v[i];
}

int next_index(cluster_t *c, const char *group)
{
    int max = -1;
    for (int i = 0; i < c->nnodes; i++)
        if (strcmp(c->nodes[i].group, group) == 0 && c->nodes[i].index > max)
            max = c->nodes[i].index;
    return max + 1;
}

int node_has_role(const node_t *n, const char *role)
{
    return strv_find(&n->roles, role) >= 0;
}

static int same(const char *a, const char *b)
{
    if (!a || !b)
        return a == b;
    return strcmp(a, b) == 0;
}

setting_t *find_setting(cluster_t *c, level_t lv, const char *group, const char *role, int index,
                        const char *path)
{
    for (int i = 0; i < c->nsettings; i++) {
        setting_t *s = &c->settings[i];
        if (s->lv != lv || strcmp(s->path, path) != 0)
            continue;
        if (lv == LV_CLUSTER)
            return s;
        if (!same(s->group, group))
            continue;
        if (lv == LV_ROLE && !same(s->role, role))
            continue;
        if (lv == LV_NODE && s->index != index)
            continue;
        return s;
    }
    return NULL;
}

char *put_setting(cluster_t *c, level_t lv, const char *group, const char *role, int index,
                  const char *path, const char *value)
{
    setting_t *s = find_setting(c, lv, group, role, index, path);
    char *old = NULL;

    if (s) {
        old = s->value;
        if (value) {
            s->value = xstrdup(value);
        } else {
            free(s->group);
            free(s->role);
            free(s->path);
            *s = c->settings[--c->nsettings];
        }
        return old;
    }
    if (!value)
        return NULL;
    c->settings = xrealloc(c->settings, sizeof(setting_t) * (size_t)(c->nsettings + 1));
    s = &c->settings[c->nsettings++];
    s->lv = lv;
    s->group = group ? xstrdup(group) : NULL;
    s->role = role ? xstrdup(role) : NULL;
    s->index = index;
    s->path = xstrdup(path);
    s->value = xstrdup(value);
    return NULL;
}

char *setting_key(cluster_t *c, level_t lv, const char *group, const char *role, int index,
                  const char *path)
{
    const char *dot = *path ? "." : "";
    switch (lv) {
    case LV_CLUSTER: return xasprintf("%s%s%s", c->name, dot, path);
    case LV_GROUP: return xasprintf("%s.%s%s%s", c->name, group, dot, path);
    case LV_ROLE: return xasprintf("%s.%s[%s]%s%s", c->name, group, role, dot, path);
    case LV_NODE: return xasprintf("%s.%s[%d]%s%s", c->name, group, index, dot, path);
    }
    return NULL;
}

char *node_name(const node_t *n)
{
    return xasprintf("%s[%d]", n->group, n->index);
}

void addr_free(addr_t *a)
{
    free(a->group);
    free(a->word);
    free(a->path);
    memset(a, 0, sizeof *a);
}

static const char *cluster_domain(cluster_t *c)
{
    setting_t *s = find_setting(c, LV_CLUSTER, NULL, NULL, 0, "domain");
    return s ? s->value : NULL;
}

/* name part of a segment, without its [..] suffixes */
static size_t seg_name_len(const char *s, int start, int end)
{
    for (int i = start; i < end; i++)
        if (s[i] == '[')
            return (size_t)(i - start);
    return (size_t)(end - start);
}

static int parse_selector(cluster_t *c, group_t *g, char *w, addr_t *a, char **err)
{
    char *dots;

    w = trim(w);
    if (!*w) {
        *err = xstrdup("empty selector []");
        return -1;
    }
    if (*w == '?') {
        a->sel = SEL_EXPR;
        a->word = xstrdup(trim(w + 1));
        return 0;
    }
    if (*w == '"') {
        size_t n = strlen(w);
        if (n < 2 || w[n - 1] != '"') {
            *err = xasprintf("unterminated quote in [%s]", w);
            return -1;
        }
        a->sel = SEL_HOST;
        a->word = xstrndup(w + 1, n - 2);
        return 0;
    }
    if (strcmp(w, "*") == 0) {
        a->sel = SEL_ALL;
        return 0;
    }
    if (is_int(w)) {
        a->sel = SEL_INDEX;
        a->lo = atoi(w);
        return 0;
    }
    dots = strstr(w, "..");
    if (dots) {
        char *lo = xstrndup(w, (size_t)(dots - w));
        int ok = is_int(lo) && is_int(dots + 2);
        if (ok) {
            a->sel = SEL_RANGE;
            a->lo = atoi(lo);
            a->hi = atoi(dots + 2);
        }
        free(lo);
        if (ok)
            return 0;
    }
    (void)c;
    if (strv_find(&g->roles, w) >= 0) {
        a->sel = SEL_ROLE;
        a->word = xstrdup(w);
        return 0;
    }
    a->sel = SEL_HOST;
    a->word = xstrdup(w);
    return 0;
}

int addr_parse(cluster_t *c, const char *s, addr_t *a, char **err)
{
    segs_t sg;
    const char *dom = cluster_domain(c);
    const char *rest = s;
    int best = 0;
    group_t *g = NULL;
    int rc = -1;

    memset(a, 0, sizeof *a);
    *err = NULL;
    if (*rest == '@')
        rest++;

    /* the cluster part: [domain]. or domain: or name. or nothing (cnc use) */
    if (*rest == '[') {
        const char *e = strchr(rest, ']');
        if (!e) {
            *err = xasprintf("unbalanced [ in '%s'", s);
            return -1;
        }
        if (!(dom && strlen(dom) == (size_t)(e - rest - 1) && !strncmp(rest + 1, dom, (size_t)(e - rest - 1))) &&
            !(strlen(c->name) == (size_t)(e - rest - 1) && !strncmp(rest + 1, c->name, (size_t)(e - rest - 1)))) {
            *err = xasprintf("'%.*s' is not cluster %s", (int)(e - rest - 1), rest + 1, c->name);
            return -1;
        }
        rest = e + 1;
        if (*rest == '.' || *rest == ':')
            rest++;
    } else if (dom && !strncmp(rest, dom, strlen(dom)) && rest[strlen(dom)] == ':') {
        rest += strlen(dom) + 1;
    } else {
        size_t n = strlen(c->name);
        if (!strncmp(rest, c->name, n) && (rest[n] == '.' || rest[n] == 0))
            rest += rest[n] ? n + 1 : n;
    }

    if (split_path(rest, &sg) < 0) {
        *err = xasprintf("unbalanced [ ] or quotes in '%s'", s);
        return -1;
    }

    /* the longest run of segments that names a group; only its last may carry [..] */
    {
        sb_t name = {0};
        for (int k = 0; k < sg.n; k++) {
            size_t nl = seg_name_len(rest, sg.start[k], sg.end[k]);
            if (k)
                sb_addc(&name, '.');
            sb_addn(&name, rest + sg.start[k], nl);
            if (find_group(c, name.s)) {
                best = k + 1;
                g = find_group(c, name.s);
            }
            if (nl != (size_t)(sg.end[k] - sg.start[k]))
                break; /* a [..] ends the group part */
        }
        sb_free(&name);
    }

    if (!g) {
        a->lv = LV_CLUSTER;
        a->sel = SEL_NONE;
        a->path = xstrdup(rest);
        if (*rest == '[') {
            *err = xasprintf("no group in '%s'", s);
            goto out;
        }
        rc = 0;
        goto out;
    }

    a->lv = LV_GROUP;
    a->group = xstrdup(g->name);
    a->sel = SEL_NONE;
    {
        int k = best - 1;
        size_t nl = seg_name_len(rest, sg.start[k], sg.end[k]);
        int bstart = sg.start[k] + (int)nl;
        if (bstart < sg.end[k]) {
            /* exactly one [..] after the group name */
            int depth = 0, i, close = -1;
            for (i = bstart; i < sg.end[k]; i++) {
                if (rest[i] == '[')
                    depth++;
                else if (rest[i] == ']' && --depth == 0) {
                    close = i;
                    break;
                }
            }
            if (close < 0 || close + 1 != sg.end[k]) {
                *err = xasprintf("one selector [..] after the group, in '%s'", s);
                goto out;
            }
            {
                char *w = xstrndup(rest + bstart + 1, (size_t)(close - bstart - 1));
                int r = parse_selector(c, g, w, a, err);
                free(w);
                if (r < 0)
                    goto out;
            }
        }
        a->path = best < sg.n ? xstrdup(rest + sg.start[best]) : xstrdup("");
    }
    rc = 0;
out:
    segs_free(&sg);
    if (rc < 0)
        addr_free(a);
    return rc;
}

int addr_level(cluster_t *c, const addr_t *a, level_t *lv, char **role, int *index, char **err)
{
    *role = NULL;
    *index = 0;
    switch (a->sel) {
    case SEL_NONE:
        *lv = a->lv;
        return 0;
    case SEL_ROLE:
        *lv = LV_ROLE;
        *role = a->word;
        return 0;
    case SEL_INDEX: {
        int idx = a->lo;
        if (idx < 0) {
            int last = next_index(c, a->group) - 1;
            idx = last + 1 + idx;
        }
        if (!find_node(c, a->group, idx)) {
            *err = xasprintf("%s has no node [%d]", a->group, a->lo);
            return -1;
        }
        *lv = LV_NODE;
        *index = idx;
        return 0;
    }
    case SEL_HOST:
        for (int i = 0; i < c->nnodes; i++)
            if (!strcmp(c->nodes[i].group, a->group) && !strcmp(c->nodes[i].host, a->word)) {
                *lv = LV_NODE;
                *index = c->nodes[i].index;
                return 0;
            }
        *err = xasprintf("%s has no role or host '%s'", a->group, a->word);
        return -1;
    default:
        *err = xstrdup("this selector picks several nodes; set it on the group or a role, or use --all");
        return -1;
    }
}
