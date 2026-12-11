/* resolve.c - what a node ends up with: precedence, references, conditions */
#include "resolve.h"

#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 32

/* references being expanded right now, to find cycles */
static strv_t stack;

void kvlist_free(kvlist_t *l)
{
    for (int i = 0; i < l->n; i++) {
        free(l->v[i].path);
        free(l->v[i].value);
        free(l->v[i].origin);
    }
    free(l->v);
    l->v = NULL;
    l->n = 0;
}

static int is_rm(const char *v)
{
    char *t = xstrdup(v);
    int r = strcmp(trim(t), "{{ rm }}") == 0 || strcmp(trim(t), "{{rm}}") == 0;
    free(t);
    return r;
}

/* the group and each enclosing group, deepest first: lb.web, lb */
static strv_t ancestors(const char *group)
{
    strv_t a = {0};
    char *g = xstrdup(group);
    for (;;) {
        char *dot;
        strv_push(&a, xstrdup(g));
        dot = strrchr(g, '.');
        if (!dot)
            break;
        *dot = 0;
    }
    free(g);
    return a;
}

/* the stored value that counts for a node, before references are expanded */
static const char *raw_node_value(cluster_t *c, const node_t *n, const char *path, char **origin)
{
    setting_t *s;
    group_t *g = find_group(c, n->group);
    strv_t anc;
    const char *v = NULL;

    v = node_fact(n, path);
    if (v) {
        *origin = xasprintf("fact %s[%d]", n->group, n->index);
        return v;
    }
    s = find_setting(c, LV_NODE, n->group, NULL, n->index, path);
    if (s) {
        *origin = xasprintf("node %s[%d]", n->group, n->index);
        return is_rm(s->value) ? NULL : s->value;
    }
    for (int i = 0; g && i < g->roles.n; i++) {
        if (!node_has_role(n, g->roles.v[i]))
            continue;
        s = find_setting(c, LV_ROLE, n->group, g->roles.v[i], 0, path);
        if (s) {
            *origin = xasprintf("role %s[%s]", n->group, g->roles.v[i]);
            return is_rm(s->value) ? NULL : s->value;
        }
    }
    anc = ancestors(n->group);
    for (int i = 0; i < anc.n && !v; i++) {
        s = find_setting(c, LV_GROUP, anc.v[i], NULL, 0, path);
        if (s) {
            *origin = xasprintf("group %s", anc.v[i]);
            v = is_rm(s->value) ? NULL : s->value;
            strv_free(&anc);
            return v;
        }
    }
    strv_free(&anc);
    s = find_setting(c, LV_CLUSTER, NULL, NULL, 0, path);
    if (s) {
        *origin = xasprintf("cluster %s", c->name);
        return is_rm(s->value) ? NULL : s->value;
    }
    return NULL;
}

static const char *raw_level_value(cluster_t *c, const char *group, const char *path, char **origin)
{
    setting_t *s;
    if (group) {
        strv_t anc = ancestors(group);
        for (int i = 0; i < anc.n; i++) {
            s = find_setting(c, LV_GROUP, anc.v[i], NULL, 0, path);
            if (s) {
                *origin = xasprintf("group %s", anc.v[i]);
                strv_free(&anc);
                return is_rm(s->value) ? NULL : s->value;
            }
        }
        strv_free(&anc);
    }
    s = find_setting(c, LV_CLUSTER, NULL, NULL, 0, path);
    if (s) {
        *origin = xasprintf("cluster %s", c->name);
        return is_rm(s->value) ? NULL : s->value;
    }
    return NULL;
}

static int push(const char *key, char **err)
{
    if (strv_find(&stack, key) >= 0) {
        sb_t b = {0};
        for (int i = strv_find(&stack, key); i < stack.n; i++)
            sb_addf(&b, "%s -> ", stack.v[i]);
        sb_add(&b, key);
        *err = xasprintf("reference cycle: %s", b.s);
        sb_free(&b);
        return -1;
    }
    if (stack.n >= MAX_DEPTH) {
        *err = xasprintf("references nested deeper than %d at %s", MAX_DEPTH, key);
        return -1;
    }
    strv_push(&stack, xstrdup(key));
    return 0;
}

static void pop(void)
{
    free(stack.v[--stack.n]);
}

/* values of the address a reference names; *found = 0 when it names nothing */
static int ref_values(cluster_t *c, const char *ref, strv_t *vals, int *found, char **err)
{
    addr_t a;
    char *perr = NULL;
    int rc = 0;

    *found = 0;
    if (addr_parse(c, ref, &a, &perr) < 0) {
        free(perr);
        return 0; /* not an address: the text stays as it is */
    }
    if (!*a.path) {
        addr_free(&a);
        return 0;
    }
    if (a.sel == SEL_NONE) {
        char *v = NULL, *o = NULL;
        int r = level_value(c, a.group, a.path, &v, &o, err);
        free(o);
        if (r < 0)
            rc = -1;
        else if (r == 0) {
            strv_push(vals, v);
            *found = 1;
        }
    } else {
        int *idx = NULL;
        int nn = addr_nodes(c, &a, &idx, err);
        if (nn < 0)
            rc = -1;
        for (int i = 0; i < nn; i++) {
            char *v = NULL, *o = NULL;
            int r = node_value(c, &c->nodes[idx[i]], a.path, &v, &o, err);
            free(o);
            if (r < 0) {
                rc = -1;
                break;
            }
            if (r == 0) {
                strv_push(vals, v);
                *found = 1;
            }
        }
        free(idx);
    }
    addr_free(&a);
    return rc;
}

/* whether @ADDR is an address of a setting in this cluster (as opposed to text like nginx @fallback) */
static int names_setting(cluster_t *c, const char *ref)
{
    addr_t a;
    char *perr = NULL;
    int r;
    if (addr_parse(c, ref, &a, &perr) < 0) {
        free(perr);
        return 0;
    }
    r = *a.path && (a.lv == LV_GROUP || a.sel != SEL_NONE);
    addr_free(&a);
    return r;
}

int expand_value(cluster_t *c, const char *value, char **out, char **err)
{
    sb_t b = {0};
    const char *p = value;

    /* a whole value of the form @ADDR */
    if (value[0] == '@' && !strpbrk(value, " \t")) {
        strv_t vals = {0};
        int found;
        if (ref_values(c, value, &vals, &found, err) < 0) {
            strv_free(&vals);
            return -1;
        }
        if (found) {
            *out = strv_join(&vals, ", ");
            strv_free(&vals);
            return 0;
        }
        strv_free(&vals);
        if (names_setting(c, value)) {
            *err = xasprintf("reference %s: not set", value);
            return -1;
        }
    }

    while (*p) {
        const char *open = strstr(p, "{{");
        const char *close;
        char *inner;
        if (!open) {
            sb_add(&b, p);
            break;
        }
        close = strstr(open + 2, "}}");
        if (!close) {
            sb_add(&b, p);
            break;
        }
        sb_addn(&b, p, (size_t)(open - p));
        inner = xstrndup(open + 2, (size_t)(close - open - 2));
        {
            char *t = trim(inner);
            if (*t == '@') {
                strv_t vals = {0};
                int found;
                if (ref_values(c, t, &vals, &found, err) < 0) {
                    strv_free(&vals);
                    free(inner);
                    sb_free(&b);
                    return -1;
                }
                if (found) {
                    char *j = strv_join(&vals, ", ");
                    sb_add(&b, j);
                    free(j);
                } else {
                    *err = xasprintf("reference %s: not set", t);
                    strv_free(&vals);
                    free(inner);
                    sb_free(&b);
                    return -1;
                }
                strv_free(&vals);
            } else {
                /* calculations and facts are worked out on the node at apply time */
                sb_addn(&b, open, (size_t)(close + 2 - open));
            }
        }
        free(inner);
        p = close + 2;
    }
    *out = sb_take(&b);
    return 0;
}

int node_value(cluster_t *c, const node_t *n, const char *path, char **value, char **origin, char **err)
{
    char *key;
    const char *raw;
    int rc;

    *value = NULL;
    *origin = NULL;
    raw = raw_node_value(c, n, path, origin);
    if (!raw) {
        /* net.<purpose>.addr: the ipv4 address without its /prefix, for configs that want a host */
        size_t pl = strlen(path);
        if (!strncmp(path, "net.", 4) && pl > 9 && !strcmp(path + pl - 5, ".addr")) {
            char *ip = xasprintf("%.*s.ipv4", (int)(pl - 5), path);
            char *v = NULL;
            int r;
            free(*origin);
            *origin = NULL;
            r = node_value(c, n, ip, &v, origin, err);
            free(ip);
            if (r != 0)
                return r;
            v[strcspn(v, "/")] = 0;
            *value = v;
            return 0;
        }
        /* front[N].server[HOST]: derived from front[N].back, see front_servers */
        if (!strncmp(path, "front[", 6) && strstr(path, "].server[")) {
            kvlist_t st;
            int found = 1;
            if (node_state(c, n, &st, err) < 0)
                return -1;
            for (int i = 0; i < st.n; i++)
                if (!strcmp(st.v[i].path, path)) {
                    free(*origin);
                    *value = xstrdup(st.v[i].value);
                    *origin = st.v[i].origin ? xstrdup(st.v[i].origin) : NULL;
                    found = 0;
                    break;
                }
            kvlist_free(&st);
            return found;
        }
        return 1;
    }
    key = xasprintf("%s[%d].%s", n->group, n->index, path);
    if (push(key, err) < 0) {
        free(key);
        return -1;
    }
    rc = expand_value(c, raw, value, err);
    pop();
    free(key);
    return rc;
}

int level_value(cluster_t *c, const char *group, const char *path, char **value, char **origin, char **err)
{
    char *key;
    const char *raw;
    int rc;

    *value = NULL;
    *origin = NULL;
    raw = raw_level_value(c, group, path, origin);
    if (!raw)
        return 1;
    key = xasprintf("%s%s%s", group ? group : c->name, ".", path);
    if (push(key, err) < 0) {
        free(key);
        return -1;
    }
    rc = expand_value(c, raw, value, err);
    pop();
    free(key);
    return rc;
}

/* ---- load balancer fronts ----
 *
 *   front[https].back = cache[*]      the nodes behind it (an address, no @)
 *   front[https].back_port = 80       their port; default: the front's listen port
 *   front[https].back_net = vpc       which net.<purpose>.addr to use; default vpc
 *
 * give one derived setting per node behind the front, which the lb module
 * turns into a server line, and which changes when a node's address does:
 *
 *   front[https].server[cache-1] = 10.0.3.1:80 check
 *
 * A node in maintenance (cnc.state = maint) keeps its line, disabled.
 */
static const kv_t *kv_in(const kvlist_t *l, const char *path)
{
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->v[i].path, path))
            return &l->v[i];
    return NULL;
}

int front_servers(cluster_t *c, kvlist_t *st, char **err)
{
    int n0 = st->n;
    for (int i = 0; i < n0; i++) {
        const char *p = st->v[i].path, *close;
        char *name, *k, *port = NULL, *net;
        const kv_t *kp, *kl, *kn;
        addr_t a;
        int *idx = NULL, nn;
        size_t pl = strlen(p);

        if (strncmp(p, "front[", 6) || pl < 12 || strcmp(p + pl - 6, "].back"))
            continue;
        close = p + pl - 6;
        name = xstrndup(p + 6, (size_t)(close - p - 6));
        k = xasprintf("front[%s].back_port", name);
        kp = kv_in(st, k);
        free(k);
        k = xasprintf("front[%s].listen", name);
        kl = kv_in(st, k);
        free(k);
        k = xasprintf("front[%s].back_net", name);
        kn = kv_in(st, k);
        free(k);
        if (kp)
            port = xstrdup(kp->value);
        else if (kl) {
            const char *colon = strrchr(kl->value, ':');
            port = xstrdup(colon ? colon + 1 : kl->value);
        }
        if (!port || !is_int(port)) {
            *err = xasprintf("front[%s]: no port for the nodes behind it (set front[%s].back_port or .listen)",
                             name, name);
            free(port);
            free(name);
            return -1;
        }
        net = xstrdup(kn ? kn->value : "vpc");
        if (addr_parse(c, st->v[i].value, &a, err) < 0) {
            char *e = xasprintf("front[%s].back: %s", name, *err);
            free(*err);
            *err = e;
            free(port);
            free(net);
            free(name);
            return -1;
        }
        nn = addr_nodes(c, &a, &idx, err);
        addr_free(&a);
        if (nn < 0) {
            free(port);
            free(net);
            free(name);
            return -1;
        }
        for (int j = 0; j < nn; j++) {
            node_t *b = &c->nodes[idx[j]];
            char *ap = xasprintf("net.%s.addr", net), *addr = NULL, *o = NULL, *state = NULL, *o2 = NULL;
            int r = node_value(c, b, ap, &addr, &o, err);
            free(ap);
            free(o);
            if (r != 0) {
                if (r == 1)
                    *err = xasprintf("front[%s]: %s[%d] has no net.%s address", name, b->group, b->index, net);
                free(addr);
                free(idx);
                free(port);
                free(net);
                free(name);
                return -1;
            }
            r = node_value(c, b, "cnc.state", &state, &o2, err);
            free(o2);
            if (r < 0) {
                free(addr);
                free(idx);
                free(port);
                free(net);
                free(name);
                return -1;
            }
            st->v = xrealloc(st->v, sizeof(kv_t) * (size_t)(st->n + 1));
            st->v[st->n].path = xasprintf("front[%s].server[%s]", name, b->host);
            st->v[st->n].value = xasprintf("%s:%s check%s", addr, port,
                                           r == 0 && !strcmp(state, "maint") ? " disabled" : "");
            st->v[st->n].origin = xasprintf("derived from front[%s].back", name);
            st->n++;
            free(addr);
            free(state);
        }
        free(idx);
        free(port);
        free(net);
        free(name);
    }
    return 0;
}

static int kv_cmp(const void *a, const void *b)
{
    return strcmp(((const kv_t *)a)->path, ((const kv_t *)b)->path);
}

int node_state(cluster_t *c, const node_t *n, kvlist_t *out, char **err)
{
    strv_t paths = {0};
    strv_t anc = ancestors(n->group);

    out->v = NULL;
    out->n = 0;
    for (int i = 0; i < c->nsettings; i++) {
        setting_t *s = &c->settings[i];
        int applies = 0;
        switch (s->lv) {
        case LV_CLUSTER: applies = 1; break;
        case LV_GROUP: applies = strv_find(&anc, s->group) >= 0; break;
        case LV_ROLE: applies = !strcmp(s->group, n->group) && node_has_role(n, s->role); break;
        case LV_NODE: applies = !strcmp(s->group, n->group) && s->index == n->index; break;
        }
        if (applies && strv_find(&paths, s->path) < 0)
            strv_push(&paths, xstrdup(s->path));
    }
    strv_free(&anc);
    for (int i = 0; i < n->fact_paths.n; i++)
        if (strv_find(&paths, n->fact_paths.v[i]) < 0)
            strv_push(&paths, xstrdup(n->fact_paths.v[i]));
    out->v = xcalloc((size_t)(paths.n ? paths.n : 1), sizeof(kv_t));
    for (int i = 0; i < paths.n; i++) {
        char *v, *o;
        int r = node_value(c, n, paths.v[i], &v, &o, err);
        if (r < 0) {
            strv_free(&paths);
            kvlist_free(out);
            return -1;
        }
        if (r == 1) {
            free(o);
            continue;
        }
        out->v[out->n].path = xstrdup(paths.v[i]);
        out->v[out->n].value = v;
        out->v[out->n].origin = o;
        out->n++;
    }
    strv_free(&paths);
    if (front_servers(c, out, err) < 0) {
        kvlist_free(out);
        return -1;
    }
    qsort(out->v, (size_t)out->n, sizeof(kv_t), kv_cmp);
    return 0;
}

/* [?PATH OP VALUE] on one node */
static int eval_expr(cluster_t *c, const node_t *n, const char *expr, int *match, char **err)
{
    static const char *ops[] = {">=", "<=", "==", "!=", "=~", ">", "<", NULL};
    const char *op = NULL, *at = NULL;
    char *path, *want, *have = NULL, *origin = NULL;
    int r;

    for (int i = 0; ops[i]; i++) {
        at = strstr(expr, ops[i]);
        if (at) {
            op = ops[i];
            break;
        }
    }
    if (!op) {
        char *tmp = xstrdup(expr);
        path = xstrdup(trim(tmp));
        free(tmp);
        r = node_value(c, n, path, &have, &origin, err);
        *match = r == 0;
        free(have);
        free(origin);
        free(path);
        return r < 0 ? -1 : 0;
    }
    {
        char *p = xstrndup(expr, (size_t)(at - expr));
        char *w = xstrdup(at + strlen(op));
        path = xstrdup(trim(p));
        want = xstrdup(trim(w));
        free(p);
        free(w);
    }
    r = node_value(c, n, path, &have, &origin, err);
    if (r < 0) {
        free(path);
        free(want);
        return -1;
    }
    *match = 0;
    if (r == 0) {
        double x, y;
        size_t wl = strlen(want);
        if (wl >= 2 && (want[0] == '"' || want[0] == '\'') && want[wl - 1] == want[0]) {
            memmove(want, want + 1, wl - 2);
            want[wl - 2] = 0;
        }
        if (!strcmp(op, "=~"))
            *match = strstr(have, want) != NULL;
        else if (parse_quantity(have, &x) && parse_quantity(want, &y)) {
            if (!strcmp(op, ">=")) *match = x >= y;
            else if (!strcmp(op, "<=")) *match = x <= y;
            else if (!strcmp(op, "==")) *match = x == y;
            else if (!strcmp(op, "!=")) *match = x != y;
            else if (!strcmp(op, ">")) *match = x > y;
            else if (!strcmp(op, "<")) *match = x < y;
        } else {
            int cmp = strcmp(have, want);
            if (!strcmp(op, ">=")) *match = cmp >= 0;
            else if (!strcmp(op, "<=")) *match = cmp <= 0;
            else if (!strcmp(op, "==")) *match = cmp == 0;
            else if (!strcmp(op, "!=")) *match = cmp != 0;
            else if (!strcmp(op, ">")) *match = cmp > 0;
            else if (!strcmp(op, "<")) *match = cmp < 0;
        }
    } else if (!strcmp(op, "!=")) {
        *match = 1;
    }
    free(have);
    free(origin);
    free(path);
    free(want);
    return 0;
}

int addr_nodes(cluster_t *c, const addr_t *a, int **out, char **err)
{
    int n = 0;
    int last = a->group ? next_index(c, a->group) - 1 : -1;

    *out = xcalloc((size_t)(c->nnodes + 1), sizeof(int));
    if (a->lv == LV_CLUSTER) {
        for (int i = 0; i < c->nnodes; i++)
            (*out)[n++] = i;
        return n;
    }
    for (int i = 0; i < c->nnodes; i++) {
        node_t *nd = &c->nodes[i];
        int m = 0;
        if (strcmp(nd->group, a->group) != 0) {
            /* a group without a selector also covers its sub-groups */
            size_t gl = strlen(a->group);
            if (!(a->sel == SEL_NONE && !strncmp(nd->group, a->group, gl) && nd->group[gl] == '.'))
                continue;
        }
        switch (a->sel) {
        case SEL_NONE:
        case SEL_ALL: m = 1; break;
        case SEL_INDEX: m = nd->index == (a->lo < 0 ? last + 1 + a->lo : a->lo); break;
        case SEL_RANGE: m = nd->index >= a->lo && nd->index <= a->hi; break;
        case SEL_ROLE: m = node_has_role(nd, a->word); break;
        case SEL_HOST: m = !strcmp(nd->host, a->word); break;
        case SEL_EXPR:
            if (eval_expr(c, nd, a->word, &m, err) < 0) {
                free(*out);
                *out = NULL;
                return -1;
            }
            break;
        }
        if (m)
            (*out)[n++] = i;
    }
    return n;
}
