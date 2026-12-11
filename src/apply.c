/* apply.c - bring nodes to their desired state, on simulated nodes or through their agents */
#include "apply.h"
#include "agents.h"
#include "ctl.h"
#include "sha256.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* applications that confctl edits in a file of their own under /etc */
static const char *apps[] = {"docker", "elasticsearch", "gitlab", "haproxy", "mysql", "nginx",
                             "opensearch", "php", "redis", "sshd", "varnish", NULL};

static int in_list(const char **l, const char *s)
{
    for (int i = 0; l[i]; i++)
        if (!strcmp(l[i], s))
            return 1;
    return 0;
}

/* the first segment of a path: "nginx" of "nginx.http.server[x].listen" */
static char *layer_of(const char *path)
{
    size_t n = strcspn(path, ".[");
    return xstrndup(path, n);
}

/* ---- files ---- */

static int mkdirs(const char *path, char **err)
{
    char *p = xstrdup(path);
    for (char *s = p + 1; *s; s++) {
        if (*s != '/')
            continue;
        *s = 0;
        if (mkdir(p, 0755) < 0 && errno != EEXIST) {
            *err = xasprintf("cannot create %s: %s", p, strerror(errno));
            free(p);
            return -1;
        }
        *s = '/';
    }
    if (mkdir(p, 0755) < 0 && errno != EEXIST) {
        *err = xasprintf("cannot create %s: %s", p, strerror(errno));
        free(p);
        return -1;
    }
    free(p);
    return 0;
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    sb_t b = {0};
    char buf[4096];
    size_t n;
    if (!f)
        return NULL;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        sb_addn(&b, buf, n);
    fclose(f);
    return sb_take(&b);
}

/* writes a whole file through a temp file and rename */
static int write_atomic(const char *path, const char *data, char **err)
{
    char *dir = xstrdup(path), *slash = strrchr(dir, '/');
    char *tmp;
    FILE *f;

    if (slash) {
        *slash = 0;
        if (mkdirs(dir, err) < 0) {
            free(dir);
            return -1;
        }
    }
    free(dir);
    tmp = xasprintf("%s.cnc-tmp", path);
    f = fopen(tmp, "wb");
    if (!f || fputs(data, f) < 0 || fflush(f) || fsync(fileno(f)) < 0) {
        *err = xasprintf("cannot write %s: %s", tmp, strerror(errno));
        if (f)
            fclose(f);
        free(tmp);
        return -1;
    }
    fclose(f);
    if (rename(tmp, path) < 0) {
        *err = xasprintf("cannot rename %s: %s", tmp, strerror(errno));
        free(tmp);
        return -1;
    }
    free(tmp);
    return 0;
}

/* ---- the applied state the controller remembers per node ---- */

static char *applied_path(const char *store_dir, const node_t *nd)
{
    return xasprintf("%s/nodes/%s.%d.applied", store_dir, nd->group, nd->index);
}

static char *sim_root(const char *store_dir, const node_t *nd)
{
    return xasprintf("%s/sim/%s.%d", store_dir, nd->group, nd->index);
}

static void load_applied(const char *store_dir, const node_t *nd, kvlist_t *out, int *record)
{
    char *p = applied_path(store_dir, nd);
    char *data = slurp(p), *line, *save = NULL;

    out->v = NULL;
    out->n = 0;
    *record = 0;
    free(p);
    if (!data)
        return;
    for (line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *tab;
        if (!strncmp(line, "record ", 7)) {
            *record = atoi(line + 7);
            continue;
        }
        tab = strchr(line, '\t');
        if (!tab)
            continue;
        *tab = 0;
        out->v = xrealloc(out->v, sizeof(kv_t) * (size_t)(out->n + 1));
        out->v[out->n].path = field_unescape(line);
        out->v[out->n].value = field_unescape(tab + 1);
        out->v[out->n].origin = NULL;
        out->n++;
    }
    free(data);
}

static int save_applied(const char *store_dir, const node_t *nd, const kvlist_t *st, int record, char **err)
{
    char *p = applied_path(store_dir, nd);
    sb_t b = {0};
    int rc;

    sb_addf(&b, "record %d\n", record);
    for (int i = 0; i < st->n; i++) {
        char *k = field_escape(st->v[i].path), *v = field_escape(st->v[i].value);
        sb_addf(&b, "%s\t%s\n", k, v);
        free(k);
        free(v);
    }
    rc = write_atomic(p, b.s, err);
    sb_free(&b);
    free(p);
    return rc;
}

static const kv_t *kv_get(const kvlist_t *l, const char *path)
{
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->v[i].path, path))
            return &l->v[i];
    return NULL;
}

/* ---- calculations: {{ hw.ram / 2 }} ---- */

static const char UNITS[] = "KMGTP";

/* a quantity, or a path in the node's state whose value is one */
static int operand(const kvlist_t *st, const char *tok, double *v, int *unit, char **err)
{
    const char *s = tok;
    const kv_t *kv;
    char *end;

    if (!parse_quantity(s, v)) {
        kv = kv_get(st, tok);
        if (!kv) {
            *err = xasprintf("%s is not known on this node%s", tok,
                             !strncmp(tok, "hw.", 3) ? " (the agent reports it)" : "");
            return -1;
        }
        s = kv->value;
        if (!parse_quantity(s, v)) {
            *err = xasprintf("%s = %s is not a number", tok, s);
            return -1;
        }
    }
    strtod(s, &end);
    *unit = 0;
    if (*end) {
        const char *u = strchr(UNITS, toupper((unsigned char)*end));
        *unit = u ? (int)(u - UNITS) + 1 : 0;
    }
    return 0;
}

int eval_calc(const kvlist_t *st, const char *expr, char **out, char **err)
{
    strv_t toks = strv_split(expr, ' ');
    double sum = 0, term = 0, v;
    int unit, maxunit = 0, i;
    char addop = '+';

    if (!toks.n || toks.n % 2 == 0) {
        *err = xasprintf("cannot work out '%s': write it as VALUE OP VALUE ..., with blanks around + - * /", expr);
        strv_free(&toks);
        return -1;
    }
    if (operand(st, toks.v[0], &term, &unit, err) < 0) {
        strv_free(&toks);
        return -1;
    }
    maxunit = unit;
    for (i = 1; i + 1 < toks.n; i += 2) {
        const char *op = toks.v[i];
        if (strlen(op) != 1 || !strchr("+-*/", op[0])) {
            *err = xasprintf("unknown operator '%s' in '%s'", op, expr);
            strv_free(&toks);
            return -1;
        }
        if (operand(st, toks.v[i + 1], &v, &unit, err) < 0) {
            strv_free(&toks);
            return -1;
        }
        if (unit > maxunit)
            maxunit = unit;
        if (op[0] == '*')
            term *= v;
        else if (op[0] == '/') {
            if (v == 0) {
                *err = xasprintf("division by zero in '%s'", expr);
                strv_free(&toks);
                return -1;
            }
            term /= v;
        } else {
            sum = addop == '+' ? sum + term : sum - term;
            addop = op[0];
            term = v;
        }
    }
    sum = addop == '+' ? sum + term : sum - term;
    strv_free(&toks);

    if (!maxunit) {
        if (sum == floor(sum) && fabs(sum) < 1e15)
            *out = xasprintf("%.0f", sum);
        else
            *out = xasprintf("%g", sum);
        return 0;
    }
    /* the largest unit of the expression; one lower while nothing is left before the point */
    for (unit = maxunit; unit > 0; unit--) {
        double scaled = sum / pow(1024, unit);
        if (fabs(scaled) >= 1) {
            *out = xasprintf("%.0f%c", floor(scaled), UNITS[unit - 1]);
            return 0;
        }
    }
    *out = xasprintf("%.0f", floor(sum));
    return 0;
}

/* works out every {{ }} left in a value */
static int finish_value(const kvlist_t *st, const char *value, char **out, char **err)
{
    sb_t b = {0};
    const char *p = value;
    while (*p) {
        const char *open = strstr(p, "{{"), *close;
        char *inner, *res;
        if (!open || !(close = strstr(open + 2, "}}"))) {
            sb_add(&b, p);
            break;
        }
        sb_addn(&b, p, (size_t)(open - p));
        inner = xstrndup(open + 2, (size_t)(close - open - 2));
        if (eval_calc(st, trim(inner), &res, err) < 0) {
            free(inner);
            sb_free(&b);
            return -1;
        }
        sb_add(&b, res);
        free(res);
        free(inner);
        p = close + 2;
    }
    *out = sb_take(&b);
    return 0;
}

/* cnc's own settings, which take effect without an apply: checks, log sources, analysis */
static int cnc_own(const char *path)
{
    return !strncmp(path, "cnc.", 4) || !strncmp(path, "mon.", 4) || !strncmp(path, "logs.", 5) ||
           !strncmp(path, "analyse.", 8);
}

/* the node's desired state with every value final; facts (hw.* and reported ones) and cnc's own
 * settings are left out */
static int desired_state(cluster_t *c, const node_t *nd, kvlist_t *out, char **err)
{
    kvlist_t st;
    if (node_state(c, nd, &st, err) < 0)
        return -1;
    out->v = xcalloc((size_t)(st.n ? st.n : 1), sizeof(kv_t));
    out->n = 0;
    for (int i = 0; i < st.n; i++) {
        char *v;
        /* facts describe the node; cnc.*, mon.*, logs.* and analyse.* are for cnc itself */
        if (!strncmp(st.v[i].path, "hw.", 3) || !strcmp(st.v[i].path, "hw") || cnc_own(st.v[i].path) ||
            (st.v[i].origin && !strncmp(st.v[i].origin, "fact ", 5)))
            continue;
        if (finish_value(&st, st.v[i].value, &v, err) < 0) {
            char *e = xasprintf("%s: %s", st.v[i].path, *err);
            free(*err);
            *err = e;
            kvlist_free(&st);
            kvlist_free(out);
            return -1;
        }
        out->v[out->n].path = xstrdup(st.v[i].path);
        out->v[out->n].value = v;
        out->v[out->n].origin = st.v[i].origin ? xstrdup(st.v[i].origin) : NULL;
        out->n++;
    }
    kvlist_free(&st);
    return 0;
}

/* ---- load balancer fronts, written as HAProxy config ---- */

static const char *kv_val(const kvlist_t *l, const char *fmt, const char *name)
{
    char *p = xasprintf(fmt, name);
    const kv_t *k = kv_get(l, p);
    free(p);
    return k ? k->value : NULL;
}

static void kv_put(kvlist_t *l, char *path, char *value)
{
    l->v = xrealloc(l->v, sizeof(kv_t) * (size_t)(l->n + 1));
    l->v[l->n].path = path;
    l->v[l->n].value = value;
    l->v[l->n].origin = NULL;
    l->n++;
}

/* front[NAME].{proto,listen,tls,crt,balance,server[HOST]} -> haproxy.frontend/backend[NAME] */
static int lb_map(const kvlist_t *st, kvlist_t *out, char **err)
{
    strv_t names = {0};
    for (int i = 0; i < st->n; i++) {
        const char *p = st->v[i].path, *e;
        if (strncmp(p, "front[", 6) || !(e = strchr(p + 6, ']')))
            continue;
        {
            char *n = xstrndup(p + 6, (size_t)(e - p - 6));
            if (strv_find(&names, n) < 0)
                strv_push(&names, n);
            else
                free(n);
        }
    }
    for (int i = 0; i < names.n; i++) {
        const char *n = names.v[i];
        const char *proto = kv_val(st, "front[%s].proto", n), *listen = kv_val(st, "front[%s].listen", n);
        const char *tls = kv_val(st, "front[%s].tls", n), *crt = kv_val(st, "front[%s].crt", n);
        const char *bal = kv_val(st, "front[%s].balance", n), *mode;
        char *pre;
        if (!proto)
            proto = "http";
        if (!strcmp(proto, "udp")) {
            *err = xasprintf("front[%s]: udp needs another engine than HAProxy (no module yet)", n);
            goto fail;
        }
        if (strcmp(proto, "http") && strcmp(proto, "tcp")) {
            *err = xasprintf("front[%s].proto: %s (http, tcp or udp)", n, proto);
            goto fail;
        }
        if (!listen) {
            *err = xasprintf("front[%s] has no listen port", n);
            goto fail;
        }
        mode = proto;
        kv_put(out, xasprintf("haproxy.frontend[%s].bind", n),
               xasprintf("%s%s%s%s", strchr(listen, ':') ? "" : "*:", listen,
                         tls && !strcmp(tls, "on") ? " ssl crt " : "",
                         tls && !strcmp(tls, "on") ? (crt ? crt : "/etc/haproxy/certs/") : ""));
        kv_put(out, xasprintf("haproxy.frontend[%s].mode", n), xstrdup(mode));
        kv_put(out, xasprintf("haproxy.frontend[%s].default_backend", n), xstrdup(n));
        kv_put(out, xasprintf("haproxy.backend[%s].mode", n), xstrdup(mode));
        if (bal)
            kv_put(out, xasprintf("haproxy.backend[%s].balance", n), xstrdup(bal));
        pre = xasprintf("front[%s].server[", n);
        for (int k = 0; k < st->n; k++)
            if (!strncmp(st->v[k].path, pre, strlen(pre))) {
                /* confctl's value is the whole line after "server", name first */
                const char *host = st->v[k].path + strlen(pre);
                kv_put(out, xasprintf("haproxy.backend[%s].%s", n, host - 7),
                       xasprintf("%.*s %s", (int)strcspn(host, "]"), host, st->v[k].value));
            }
        free(pre);
    }
    strv_free(&names);
    return 0;
fail:
    strv_free(&names);
    kvlist_free(out);
    return -1;
}

/* ---- nodes with an agent ----
 *
 * The files a change touches are fetched from the node into a staging root,
 * $CNC_HOME/<cluster>/stage/<group>.<index>/, and the same code as for a
 * simulated node changes them there. What differs then goes to the agent,
 * each file with the hash of what was read, plus the reloads confctl asked
 * for (recorded through "cnc __systemctl").
 */

/* what to fetch for a layer: the app's config files and the ones it includes,
 * never a whole directory tree (keys and certificates stay on the node) */
static const struct {
    const char *layer, *globs;
} fetch_table[] = {
        {"nginx", "/etc/nginx/*.conf /etc/nginx/mime.types /etc/nginx/conf.d/* /etc/nginx/sites-enabled/* "
                  "/etc/nginx/modules-enabled/* /etc/nginx/snippets/*"},
        {"varnish", "/etc/varnish/*.vcl"},
        {"haproxy", "/etc/haproxy/haproxy.cfg"},
        {"front", "/etc/haproxy/haproxy.cfg"},
        {"redis", "/etc/redis/*.conf /etc/redis.conf"},
        {"mysql", "/etc/mysql/*.cnf /etc/my.cnf /etc/mysql/conf.d/* /etc/mysql/mariadb.conf.d/* "
                  "/etc/mysql/mysql.conf.d/*"},
        {"opensearch", "/etc/opensearch/opensearch.yml"},
        {"elasticsearch", "/etc/elasticsearch/elasticsearch.yml"},
        {"php", "/etc/php.ini /etc/php/*/fpm/php.ini /etc/php/*/cli/php.ini"},
        {"sshd", "/etc/ssh/sshd_config /etc/ssh/sshd_config.d/*"},
        {"docker", "/etc/docker/daemon.json"},
        {"gitlab", "/etc/gitlab/gitlab.rb"},
        {"hostname", "/etc/hostname"},
        {"net", "/etc/systemd/network/10-cnc-*.network"},
        {"sysctl", "/etc/sysctl.d/90-cnc.conf"},
        {"fw", "/etc/nftables.d/cnc.nft"},
        {NULL, NULL},
};

static const char *fetch_globs(const char *layer)
{
    for (int i = 0; fetch_table[i].layer; i++)
        if (!strcmp(fetch_table[i].layer, layer))
            return fetch_table[i].globs;
    return NULL;
}

/* what makes a config file take effect: the action for the layer it belongs to */
static char *file_action(const char *path)
{
    for (int i = 0; fetch_table[i].layer; i++) {
        strv_t g = strv_split(fetch_table[i].globs, ' ');
        int hit = 0;
        for (int k = 0; k < g.n && !hit; k++)
            hit = fnmatch(g.v[k], path, 0) == 0;
        strv_free(&g);
        if (!hit)
            continue;
        {
            const char *l = fetch_table[i].layer;
            if (in_list(apps, l))
                return xasprintf("reload %s", l);
            if (!strcmp(l, "front"))
                return xstrdup("reload haproxy");
            if (!strcmp(l, "net"))
                return xstrdup("reload systemd-networkd");
            if (!strcmp(l, "sysctl"))
                return xstrdup("restart systemd-sysctl");
            if (!strcmp(l, "fw"))
                return xasprintf("nft %s", path);
            return NULL;
        }
    }
    return NULL;
}

void rmtree(const char *path)
{
    DIR *d = opendir(path);
    struct dirent *e;
    if (!d) {
        unlink(path);
        return;
    }
    while ((e = readdir(d))) {
        char *p;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        p = xasprintf("%s/%s", path, e->d_name);
        if (e->d_type == DT_DIR)
            rmtree(p);
        else
            unlink(p);
        free(p);
    }
    closedir(d);
    rmdir(path);
}

/* every file under dir, as paths from the root ("/etc/...") */
static void list_files(const char *root, const char *dir, strv_t *out)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    size_t rl = strlen(root);
    if (!d)
        return;
    while ((e = readdir(d))) {
        char *p;
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        p = xasprintf("%s/%s", dir, e->d_name);
        if (lstat(p, &st) == 0) {
            if (S_ISDIR(st.st_mode))
                list_files(root, p, out);
            else if (S_ISREG(st.st_mode) && !strncmp(p + rl, "/etc/", 5) && !strstr(e->d_name, ".confctl"))
                strv_push(out, xstrdup(p + rl));
        }
        free(p);
    }
    closedir(d);
}

typedef struct {
    int on;          /* the node has an agent */
    int reached;     /* its files were fetched */
    char *err;       /* why not */
    strv_t paths, hashes; /* what was fetched, and its sha256 */
    strv_t actions;  /* reload nginx, restart systemd-sysctl, hostname x */
    char *actions_file;
} remote_t;

static int remote_fetch(const char *store_dir, const node_t *nd, const strv_t *layers, const char *root,
                        remote_t *rm, const strv_t *exact)
{
    tlv_t t = {0};
    msg_t reply;
    int rc;

    for (int i = 0; exact && i < exact->n; i++)
        tlv_add_str(&t, 1, exact->v[i]);
    for (int i = 0; layers && i < layers->n; i++) {
        const char *g = fetch_globs(layers->v[i]);
        strv_t parts;
        if (!g)
            continue;
        parts = strv_split(g, ' ');
        for (int k = 0; k < parts.n; k++)
            tlv_add_str(&t, 1, parts.v[k]);
        strv_free(&parts);
    }
    rc = ctl_call(store_dir, nd->group, nd->index, MSG_FETCH, &t, &reply, &rm->err);
    tlv_free(&t);
    if (rc < 0)
        return -1;
    if (reply.type != MSG_FILE) {
        rm->err = xstrdup("the agent answered FETCH with something else");
        msg_free(&reply);
        return -1;
    }
    for (int i = 0;; i++) {
        char *path = tlv_get_str(reply.body, reply.len, 1, i), *full, *err = NULL, hex[65];
        const uint8_t *data;
        size_t len;
        if (!path)
            break;
        if (strncmp(path, "/etc/", 5) || strstr(path, "/../") || tlv_get(reply.body, reply.len, 2, i, &data, &len) < 0) {
            free(path);
            continue;
        }
        full = xasprintf("%s%s", root, path);
        *strrchr(full, '/') = 0;
        if (mkdirs(full, &err) == 0)
            full[strlen(full)] = '/';
        if (err || write_file_atomic(full, data, len, (int)tlv_get_u32(reply.body, reply.len, 3, i)) < 0) {
            rm->err = err ? err : xasprintf("cannot write %s: %s", full, strerror(errno));
            free(full);
            free(path);
            msg_free(&reply);
            return -1;
        }
        sha256_hex(data, len, hex);
        strv_push(&rm->paths, path);
        strv_push(&rm->hashes, xstrdup(hex));
        free(full);
    }
    msg_free(&reply);
    return 0;
}

/* sends what changed in the staging root; 0 when the agent applied it */
static int remote_push(const char *store_dir, const node_t *nd, const char *root, int record, remote_t *rm)
{
    strv_t now = {0};
    tlv_t t = {0};
    msg_t reply;
    int nfiles = 0, rc = -1;
    char *acts;

    tlv_add_u32(&t, 1, (uint32_t)record);
    list_files(root, root, &now);
    for (int i = 0; i < now.n; i++) {
        char *full = xasprintf("%s%s", root, now.v[i]), hex[65];
        size_t len;
        char *data = read_file(full, &len);
        int k = strv_find(&rm->paths, now.v[i]);
        free(full);
        if (!data)
            continue;
        sha256_hex(data, len, hex);
        if (k < 0 || strcmp(rm->hashes.v[k], hex)) {
            tlv_add_str(&t, 2, now.v[i]);
            tlv_add_str(&t, 3, k < 0 ? "" : rm->hashes.v[k]);
            tlv_add_str(&t, 4, "write");
            tlv_add(&t, 5, (const uint8_t *)data, len);
            printf("      -> %s\n", now.v[i]);
            nfiles++;
        }
        free(data);
    }
    for (int k = 0; k < rm->paths.n; k++)
        if (strv_find(&now, rm->paths.v[k]) < 0) {
            tlv_add_str(&t, 2, rm->paths.v[k]);
            tlv_add_str(&t, 3, rm->hashes.v[k]);
            tlv_add_str(&t, 4, "remove");
            tlv_add(&t, 5, NULL, 0);
            printf("      -> remove %s\n", rm->paths.v[k]);
            nfiles++;
        }
    /* the reloads confctl asked for, in order, once each */
    acts = rm->actions_file ? read_file(rm->actions_file, NULL) : NULL;
    if (acts) {
        char *save = NULL;
        for (char *l = strtok_r(acts, "\n", &save); l; l = strtok_r(NULL, "\n", &save))
            if (strv_find(&rm->actions, l) < 0)
                strv_push(&rm->actions, xstrdup(l));
        free(acts);
    }
    if (!nfiles && !rm->actions.n) {
        printf("      nothing to send: the node's files already say this\n");
        rc = 0;
        goto out;
    }
    for (int i = 0; i < rm->actions.n; i++)
        tlv_add_str(&t, 6, rm->actions.v[i]);
    if (ctl_call(store_dir, nd->group, nd->index, MSG_APPLY, &t, &reply, &rm->err) < 0)
        goto out;
    {
        char *st = tlv_get_str(reply.body, reply.len, 1, 0);
        for (int i = 0;; i++) {
            char *l = tlv_get_str(reply.body, reply.len, 2, i);
            if (!l)
                break;
            printf("      node: %s\n", l);
            if (!rm->err && st && strcmp(st, "ok"))
                rm->err = xstrdup(l);
            free(l);
        }
        if (reply.type == MSG_RESULT && st && !strcmp(st, "ok"))
            rc = 0;
        else if (!rm->err)
            rm->err = xstrdup("the agent did not apply it");
        free(st);
    }
    msg_free(&reply);
out:
    tlv_free(&t);
    strv_free(&now);
    return rc;
}

static void remote_free(remote_t *rm)
{
    free(rm->err);
    strv_free(&rm->paths);
    strv_free(&rm->hashes);
    strv_free(&rm->actions);
    if (rm->actions_file) {
        unlink(rm->actions_file);
        free(rm->actions_file);
    }
    memset(rm, 0, sizeof *rm);
}

static void sq(sb_t *b, const char *s);

/* ---- running confctl ---- */

const char *confctl_path(void)
{
    static char found[2 * PATH_MAX];
    const char *e = getenv("CNC_CONFCTL");
    char self[PATH_MAX];
    ssize_t n;

    if (e && *e)
        return e;
    if (*found)
        return found;
    n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n > 0) {
        char *slash;
        const char *rel[] = {"../lib/cnc/confctl/bin/confctl", "../vendor/confctl/bin/confctl", NULL};
        self[n] = 0;
        slash = strrchr(self, '/');
        if (slash)
            *slash = 0;
        for (int i = 0; rel[i]; i++) {
            snprintf(found, sizeof found, "%s/%s", self, rel[i]);
            if (access(found, X_OK) == 0)
                return found;
        }
    }
    snprintf(found, sizeof found, "confctl");
    return found;
}

/* runs confctl with /etc moved into the node's root; output goes to *out */
/* actions: NULL on a simulated node (nothing to reload); else a file where
 * "cnc __systemctl" notes the reloads confctl asks for, for the agent to do */
static int run_confctl(const char *root, char *const argv[], const char *input, const char *actions, char **out)
{
    int in[2], outp[2];
    pid_t pid;
    sb_t b = {0};
    char buf[4096];
    ssize_t n;
    int status;

    if (pipe(in) < 0 || pipe(outp) < 0)
        die("pipe: %s", strerror(errno));
    pid = fork();
    if (pid < 0)
        die("fork: %s", strerror(errno));
    if (pid == 0) {
        char *etc = xasprintf("%s/etc", root);
        dup2(in[0], 0);
        dup2(outp[1], 1);
        dup2(outp[1], 2);
        close(in[0]);
        close(in[1]);
        close(outp[0]);
        close(outp[1]);
        setenv("CONFCTL_ETC", etc, 1);
        setenv("CONFCTL_HISTORY", "off", 1);
        setenv("CONFCTL_SBIN", "", 1); /* the application's own check runs nowhere here */
        if (actions) {
            char self[PATH_MAX];
            ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
            char *cmd;
            self[sl > 0 ? sl : 0] = 0;
            cmd = xasprintf("%s __systemctl", self);
            setenv("CONFCTL_SYSTEMCTL", cmd, 1);
            setenv("CNC_ACTIONS", actions, 1);
        } else {
            setenv("CONFCTL_SYSTEMCTL", "true", 1); /* a simulated node reloads nothing */
        }
        execvp(argv[0], argv);
        fprintf(stderr, "cannot run %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    close(in[0]);
    close(outp[1]);
    if (input) {
        size_t off = 0, len = strlen(input);
        while (off < len) {
            n = write(in[1], input + off, len - off);
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            off += (size_t)n;
        }
    }
    close(in[1]);
    while ((n = read(outp[0], buf, sizeof buf)) > 0)
        sb_addn(&b, buf, (size_t)n);
    close(outp[0]);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        ;
    *out = sb_take(&b);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}

/* single-quotes a word for confctl's batch lines (shell quoting) */
static void sq(sb_t *b, const char *s)
{
    sb_addc(b, '\'');
    for (; *s; s++) {
        if (*s == '\'')
            sb_add(b, "'\\''");
        else
            sb_addc(b, *s);
    }
    sb_addc(b, '\'');
}

/* ---- host modules ---- */

/* one file per network purpose: /etc/systemd/network/10-cnc-<purpose>.network */
static int net_files(const node_t *nd, const kvlist_t *want, strv_t *paths, strv_t *contents, char **err)
{
    strv_t purposes = {0};
    const kv_t *backend = kv_get(want, "net.backend");

    if (backend && strcmp(backend->value, "networkd")) {
        *err = xasprintf("net.backend %s has no module yet (networkd has)", backend->value);
        return -1;
    }
    for (int i = 0; i < want->n; i++) {
        const char *p = want->v[i].path;
        if (strncmp(p, "net.", 4) || !strcmp(p, "net.backend"))
            continue;
        {
            size_t n = strcspn(p + 4, ".");
            char *pur = xstrndup(p + 4, n);
            if (strv_find(&purposes, pur) < 0)
                strv_push(&purposes, pur);
            else
                free(pur);
        }
    }
    for (int i = 0; i < purposes.n; i++) {
        const char *pur = purposes.v[i];
        sb_t f = {0};
        char *k;
        const kv_t *mac, *dev;
        char *safe = xstrdup(pur);
        for (char *s = safe; *s; s++)
            if (!isalnum((unsigned char)*s) && *s != '-' && *s != '_')
                *s = '-';
        k = xasprintf("net.%s.mac", pur);
        mac = kv_get(want, k);
        free(k);
        k = xasprintf("net.%s.dev", pur);
        dev = kv_get(want, k);
        free(k);
        if (!mac && !dev) {
            *err = xasprintf("net.%s has neither .mac nor .dev to bind it to a NIC", pur);
            free(safe);
            sb_free(&f);
            strv_free(&purposes);
            return -1;
        }
        sb_addf(&f, "# written by cnc for %s[%d] net.%s; change it with cnc\n[Match]\n", nd->group, nd->index, pur);
        if (mac)
            sb_addf(&f, "MACAddress=%s\n", mac->value);
        else
            sb_addf(&f, "Name=%s\n", dev->value);
        sb_add(&f, "\n[Network]\n");
        for (int j = 0; j < want->n; j++) {
            const char *p = want->v[j].path, *key;
            size_t pl = 4 + strlen(pur);
            if (strncmp(p, "net.", 4) || strncmp(p + 4, pur, strlen(pur)) || p[pl] != '.')
                continue;
            key = p + pl + 1;
            if (!strcmp(key, "ipv4") || !strcmp(key, "ipv6"))
                sb_addf(&f, "Address=%s\n", want->v[j].value);
            else if (!strcmp(key, "gw") || !strcmp(key, "gateway"))
                sb_addf(&f, "Gateway=%s\n", want->v[j].value);
            else if (!strcmp(key, "dns")) {
                strv_t d = strv_split(want->v[j].value, ',');
                for (int x = 0; x < d.n; x++)
                    sb_addf(&f, "DNS=%s\n", trim(d.v[x]));
                strv_free(&d);
            } else if (strcmp(key, "mac") && strcmp(key, "dev")) {
                *err = xasprintf("net.%s.%s is not a network setting cnc knows (ipv4, ipv6, gw, dns, mac, dev)", pur, key);
                free(safe);
                sb_free(&f);
                strv_free(&purposes);
                return -1;
            }
        }
        strv_push(paths, xasprintf("etc/systemd/network/10-cnc-%s.network", safe));
        strv_push(contents, sb_take(&f));
        free(safe);
    }
    strv_free(&purposes);
    return 0;
}

static char *sysctl_file(const kvlist_t *want)
{
    sb_t f = {0};
    int any = 0;
    sb_add(&f, "# written by cnc; change it with cnc\n");
    for (int i = 0; i < want->n; i++)
        if (!strncmp(want->v[i].path, "sysctl.", 7)) {
            sb_addf(&f, "%s = %s\n", want->v[i].path + 7, want->v[i].value);
            any = 1;
        }
    if (!any) {
        sb_free(&f);
        return NULL;
    }
    return sb_take(&f);
}

/* ---- packages, services, firewall ----
 *
 *   pkg[nginx].version = 1.26        install that version; "latest" or "absent"
 *   svc[nginx].enabled = yes|no      systemctl enable/disable
 *   svc[nginx].state = running|stopped
 *   fw.policy = drop|accept          for what no rule allows (default accept)
 *   fw.allow[https] = 443/tcp        PORT[-PORT]/tcp|udp [from CIDR[,CIDR]]
 *   fw.deny[smtp] = 25/tcp
 *
 * pkg and svc are actions for the agent ("pkg install nginx 1.26",
 * "svc start nginx"); fw is a file, /etc/nftables.d/cnc.nft, that the agent
 * loads with nft -f. On a simulated node the actions are listed in
 * <root>/.cnc-actions.
 */
static int name_ok(const char *s)
{
    if (!*s)
        return 0;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && !strchr("@._+:~-", *s))
            return 0;
    return 1;
}

/* the name in "pkg[NAME].field" */
static char *bracket_name(const char *path, const char *prefix, const char *field)
{
    size_t pl = strlen(prefix), l = strlen(path), fl = strlen(field);
    if (strncmp(path, prefix, pl) || path[pl] != '[' || l < pl + fl + 3 || strcmp(path + l - fl, field) ||
        path[l - fl - 1] != ']')
        return NULL;
    return xstrndup(path + pl + 1, l - fl - pl - 2);
}

static int pkg_actions(const kvlist_t *have, const kvlist_t *want, strv_t *acts, char **err)
{
    for (int i = 0; i < want->n; i++) {
        char *name = bracket_name(want->v[i].path, "pkg", ".version");
        const kv_t *old;
        const char *v = want->v[i].value;
        if (!name)
            continue;
        old = kv_get(have, want->v[i].path);
        if (old && !strcmp(old->value, v)) {
            free(name);
            continue;
        }
        if (!name_ok(name) || (strcmp(v, "latest") && strcmp(v, "absent") && !name_ok(v))) {
            *err = xasprintf("pkg[%s].version = %s: a package name and version, \"latest\" or \"absent\"", name, v);
            free(name);
            return -1;
        }
        if (!strcmp(v, "absent"))
            strv_push(acts, xasprintf("pkg remove %s", name));
        else if (!strcmp(v, "latest"))
            strv_push(acts, xasprintf("pkg install %s", name));
        else
            strv_push(acts, xasprintf("pkg install %s %s", name, v));
        free(name);
    }
    return 0;
}

static int svc_actions(const kvlist_t *have, const kvlist_t *want, strv_t *acts, char **err)
{
    for (int i = 0; i < want->n; i++) {
        const char *p = want->v[i].path, *v = want->v[i].value;
        char *unit = bracket_name(p, "svc", ".enabled");
        int en = unit != NULL;
        const kv_t *old;
        if (!unit)
            unit = bracket_name(p, "svc", ".state");
        if (!unit)
            continue;
        old = kv_get(have, p);
        if (old && !strcmp(old->value, v)) {
            free(unit);
            continue;
        }
        if (!name_ok(unit)) {
            *err = xasprintf("svc[%s]: not a unit name", unit);
            free(unit);
            return -1;
        }
        if (en && (!strcmp(v, "yes") || !strcmp(v, "no")))
            strv_push(acts, xasprintf("svc %s %s", !strcmp(v, "yes") ? "enable" : "disable", unit));
        else if (!en && (!strcmp(v, "running") || !strcmp(v, "stopped")))
            strv_push(acts, xasprintf("svc %s %s", !strcmp(v, "running") ? "start" : "stop", unit));
        else {
            *err = xasprintf("svc[%s].%s = %s: %s", unit, en ? "enabled" : "state", v,
                             en ? "yes or no" : "running or stopped");
            free(unit);
            return -1;
        }
        free(unit);
    }
    return 0;
}

/* "443/tcp", "8000-8100/udp from 10.0.0.0/16,192.168.1.0/24" as an nft rule */
static int fw_rule(const char *name, const char *spec, const char *verdict, sb_t *out, char **err)
{
    char ports[64] = "", proto[8] = "", from[512] = "";
    int n = sscanf(spec, "%63[0-9-]/%7[a-z] from %511s", ports, proto, from);
    if (n < 2 || (strcmp(proto, "tcp") && strcmp(proto, "udp")) || !*ports || ports[0] == '-') {
        *err = xasprintf("fw rule %s = %s: PORT[-PORT]/tcp|udp [from CIDR[,CIDR]]", name, spec);
        return -1;
    }
    if (n == 3) {
        strv_t c4 = {0}, c6 = {0}, all = strv_split(from, ',');
        for (int i = 0; i < all.n; i++) {
            if (strspn(all.v[i], "0123456789abcdefABCDEF.:/") != strlen(all.v[i])) {
                *err = xasprintf("fw rule %s: %s is not an address or CIDR", name, all.v[i]);
                strv_free(&all);
                strv_free(&c4);
                strv_free(&c6);
                return -1;
            }
            strv_push(strchr(all.v[i], ':') ? &c6 : &c4, xstrdup(all.v[i]));
        }
        if (c4.n) {
            char *j = strv_join(&c4, ", ");
            sb_addf(out, "        ip saddr { %s } %s dport %s %s comment \"%s\"\n", j, proto, ports, verdict, name);
            free(j);
        }
        if (c6.n) {
            char *j = strv_join(&c6, ", ");
            sb_addf(out, "        ip6 saddr { %s } %s dport %s %s comment \"%s\"\n", j, proto, ports, verdict, name);
            free(j);
        }
        strv_free(&all);
        strv_free(&c4);
        strv_free(&c6);
    } else {
        sb_addf(out, "        %s dport %s %s comment \"%s\"\n", proto, ports, verdict, name);
    }
    return 0;
}

static char *fw_file(const kvlist_t *want, char **err)
{
    sb_t f = {0}, deny = {0}, allow = {0};
    const kv_t *pol = kv_get(want, "fw.policy");
    const char *policy = pol ? pol->value : "accept";
    if (strcmp(policy, "accept") && strcmp(policy, "drop")) {
        *err = xasprintf("fw.policy = %s: accept or drop", policy);
        return NULL;
    }
    for (int i = 0; i < want->n; i++) {
        char *name = bracket_name(want->v[i].path, "fw.allow", "");
        int is_deny = 0;
        if (!name) {
            name = bracket_name(want->v[i].path, "fw.deny", "");
            is_deny = name != NULL;
        }
        if (!name)
            continue;
        if (!name_ok(name) || fw_rule(name, want->v[i].value, is_deny ? "drop" : "accept", is_deny ? &deny : &allow,
                                      err) < 0) {
            if (!*err)
                *err = xasprintf("fw: %s is not a rule name", name);
            free(name);
            sb_free(&deny);
            sb_free(&allow);
            return NULL;
        }
        free(name);
    }
    sb_add(&f, "# written by cnc; change it with cnc\n"
               "table inet cnc\n"
               "delete table inet cnc\n");
    sb_addf(&f, "table inet cnc {\n"
                "    chain input {\n"
                "        type filter hook input priority 0; policy %s;\n"
                "        ct state established,related accept\n"
                "        iif lo accept\n",
            policy);
    if (deny.len)
        sb_add(&f, deny.s); /* denies first: they win */
    if (allow.len)
        sb_add(&f, allow.s);
    sb_add(&f, "    }\n}\n");
    sb_free(&deny);
    sb_free(&allow);
    return sb_take(&f);
}

/* on a simulated node, the actions go to a list */
static void sim_actions(const char *root, const strv_t *acts)
{
    char *p = xasprintf("%s/.cnc-actions", root);
    FILE *f;
    mkdirs(root, &(char *){NULL});
    f = fopen(p, "a");
    if (f) {
        for (int i = 0; i < acts->n; i++)
            fprintf(f, "%s\n", acts->v[i]);
        fclose(f);
    }
    free(p);
}

/* ---- one node ---- */

static void print_diff_lines(const kvlist_t *have, const kvlist_t *want, const char *layer)
{
    for (int i = 0; i < want->n; i++) {
        const kv_t *old;
        char *l = layer_of(want->v[i].path);
        int match = !strcmp(l, layer);
        free(l);
        if (!match)
            continue;
        old = kv_get(have, want->v[i].path);
        if (!old)
            printf("      %s%s%s: (none) -> %s%s%s\n", col(C_ADDR), want->v[i].path, col(C_RESET), col(C_NEW),
                   want->v[i].value, col(C_RESET));
        else if (strcmp(old->value, want->v[i].value))
            printf("      %s%s%s: %s%s%s -> %s%s%s\n", col(C_ADDR), want->v[i].path, col(C_RESET), col(C_OLD),
                   old->value, col(C_RESET), col(C_NEW), want->v[i].value, col(C_RESET));
    }
    for (int i = 0; i < have->n; i++) {
        char *l = layer_of(have->v[i].path);
        int match = !strcmp(l, layer);
        free(l);
        if (match && !kv_get(want, have->v[i].path))
            printf("      %s%s%s: %s%s%s -> (none)\n", col(C_ADDR), have->v[i].path, col(C_RESET), col(C_OLD),
                   have->v[i].value, col(C_RESET));
    }
}

/* ---- config file versions ---- */

typedef struct {
    strv_t path, hash;
} fsnap_t;

static void fsnap_walk(const char *dir, const char *rel, fsnap_t *s)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    if (!d)
        return;
    while ((e = readdir(d))) {
        char *full, *r;
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        full = xasprintf("%s/%s", dir, e->d_name);
        r = xasprintf("%s/%s", rel, e->d_name);
        if (lstat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
            fsnap_walk(full, r, s);
            free(r);
        } else if (S_ISREG(st.st_mode)) {
            size_t len;
            char *data = read_file(full, &len), hex[65];
            if (data) {
                sha256_hex(data, len, hex);
                strv_push(&s->path, r);
                strv_push(&s->hash, xstrdup(hex));
                free(data);
            } else {
                free(r);
            }
        } else {
            free(r);
        }
        free(full);
    }
    closedir(d);
}

/* every file under ROOT/etc, with its hash */
static void fsnap(const char *root, fsnap_t *s)
{
    char *etc = xasprintf("%s/etc", root);
    memset(s, 0, sizeof *s);
    fsnap_walk(etc, "/etc", s);
    free(etc);
}

static void fsnap_free(fsnap_t *s)
{
    strv_free(&s->path);
    strv_free(&s->hash);
}

static const char *fsnap_get(const fsnap_t *s, const char *path)
{
    int i = strv_find(&s->path, path);
    return i < 0 ? NULL : s->hash.v[i];
}

/* files that changed, each with the biggest change class seen: 0 patch, 1 minor, 2 major */
typedef struct {
    strv_t path;
    int *cls;
} fchg_t;

static void fchg_add(fchg_t *c, const char *path, int cls)
{
    int i = strv_find(&c->path, path);
    if (i < 0) {
        strv_push(&c->path, xstrdup(path));
        c->cls = xrealloc(c->cls, sizeof(int) * (size_t)c->path.n);
        c->cls[c->path.n - 1] = cls;
    } else if (cls > c->cls[i]) {
        c->cls[i] = cls;
    }
}

static void fchg_diff(fchg_t *c, const fsnap_t *before, const fsnap_t *after, int cls)
{
    for (int i = 0; i < after->path.n; i++) {
        const char *h = fsnap_get(before, after->path.v[i]);
        if (!h || strcmp(h, after->hash.v[i]))
            fchg_add(c, after->path.v[i], cls);
    }
    for (int i = 0; i < before->path.n; i++)
        if (!fsnap_get(after, before->path.v[i]))
            fchg_add(c, before->path.v[i], 2); /* removed */
}

/* what kind of change a layer is: a setting removed is major, one added minor, a value changed patch */
static int layer_class(const kvlist_t *have, const kvlist_t *want, const char *layer)
{
    int cls = 0;
    size_t ll = strlen(layer);
    for (int i = 0; i < have->n; i++)
        if (!strncmp(have->v[i].path, layer, ll) && strchr(".[", have->v[i].path[ll]) && have->v[i].path[ll] &&
            !kv_get(want, have->v[i].path))
            return 2;
    for (int i = 0; i < want->n; i++)
        if (!strncmp(want->v[i].path, layer, ll) && strchr(".[", want->v[i].path[ll]) && want->v[i].path[ll] &&
            !kv_get(have, want->v[i].path))
            cls = 1;
    return cls;
}

/* restarts confctl asked for so far (a reload is not one) */
static int count_restarts(const char *actions_file)
{
    char *a = actions_file ? read_file(actions_file, NULL) : NULL, *save = NULL;
    int n = 0;
    if (!a)
        return 0;
    for (char *l = strtok_r(a, "\n", &save); l; l = strtok_r(NULL, "\n", &save))
        if (!strncmp(l, "restart ", 8))
            n++;
    free(a);
    return n;
}

static char *versions_path(const char *store_dir, const node_t *nd)
{
    return xasprintf("%s/nodes/%s.%d.versions", store_dir, nd->group, nd->index);
}

char *blob_path(const char *store_dir, const char *sha)
{
    return xasprintf("%s/blobs/%s", store_dir, sha);
}

int versions_load(const char *store_dir, const node_t *nd, fver_t **out)
{
    char *p = versions_path(store_dir, nd), *data = read_file(p, NULL), *save = NULL;
    int n = 0;
    *out = NULL;
    free(p);
    if (!data)
        return 0;
    for (char *l = strtok_r(data, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        char *f[5], *q = l;
        int k = 0;
        while (k < 5) {
            f[k++] = q;
            if (!(q = strchr(q, '\t')))
                break;
            *q++ = 0;
        }
        if (k < 5)
            continue;
        *out = xrealloc(*out, sizeof(fver_t) * (size_t)(n + 1));
        (*out)[n].path = xstrdup(f[0]);
        (*out)[n].version = xstrdup(f[1]);
        (*out)[n].sha = xstrdup(f[2]);
        (*out)[n].record = atoi(f[3]);
        (*out)[n].time = xstrdup(f[4]);
        n++;
    }
    free(data);
    return n;
}

void versions_free(fver_t *v, int n)
{
    for (int i = 0; i < n; i++) {
        free(v[i].path);
        free(v[i].version);
        free(v[i].sha);
        free(v[i].time);
    }
    free(v);
}

/* the new versions of the changed files, written down; their contents kept by hash */
static void versions_record(const char *store_dir, const node_t *nd, const char *root, const fchg_t *ch, int record,
                            sb_t *detail)
{
    fver_t *v = NULL;
    int n = versions_load(store_dir, nd, &v);
    char *vp = versions_path(store_dir, nd), *bd = xasprintf("%s/blobs", store_dir), when[32];
    time_t now = time(NULL);
    struct tm tm;
    sb_t add = {0};

    gmtime_r(&now, &tm);
    strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &tm);
    mkdir(bd, 0700);
    for (int i = 0; i < ch->path.n; i++) {
        const char *path = ch->path.v[i], *last = NULL, *lastsha = NULL;
        char *full = xasprintf("%s%s", root, path), *data, hex[65] = "-", ver[64];
        size_t len;
        int a = 0, b = 0, c = 0;
        for (int k = 0; k < n; k++)
            if (!strcmp(v[k].path, path)) {
                last = v[k].version;
                lastsha = v[k].sha;
            }
        data = read_file(full, &len);
        if (data) {
            char *bp;
            sha256_hex(data, len, hex);
            bp = blob_path(store_dir, hex);
            if (access(bp, F_OK) < 0)
                write_file_atomic(bp, data, len, 0600);
            free(bp);
            free(data);
        }
        if (lastsha && !strcmp(lastsha, hex)) {
            free(full);
            continue; /* the same content again: no new version */
        }
        if (!data && !last) {
            free(full);
            continue; /* removed before cnc ever versioned it */
        }
        if (!last || sscanf(last, "%d.%d.%d", &a, &b, &c) != 3)
            snprintf(ver, sizeof ver, "1.0.0");
        else if (ch->cls[i] == 2 || !strcmp(lastsha, "-"))
            snprintf(ver, sizeof ver, "%d.0.0", a + 1);
        else if (ch->cls[i] == 1)
            snprintf(ver, sizeof ver, "%d.%d.0", a, b + 1);
        else
            snprintf(ver, sizeof ver, "%d.%d.%d", a, b, c + 1);
        sb_addf(&add, "%s\t%s\t%s\t%d\t%s\n", path, ver, hex, record, when);
        printf("      %s %s%s%s -> %s%s%s%s\n", path, col(C_OLD), last ? last : "(new)", col(C_RESET), col(C_NEW), ver,
               col(C_RESET), data ? "" : " (removed)");
        sb_addf(detail, "%s%s %s", detail->len ? ", " : "", path, ver);
        free(full);
    }
    if (add.len) {
        char *nd_dir = xasprintf("%s/nodes", store_dir);
        int fd;
        mkdir(nd_dir, 0755);
        free(nd_dir);
        fd = open(vp, O_WRONLY | O_CREAT | O_APPEND, 0640);
        if (fd < 0 || write(fd, add.s, add.len) < 0)
            printf("      cannot write %s: %s\n", vp, strerror(errno));
        if (fd >= 0)
            close(fd);
    }
    sb_free(&add);
    versions_free(v, n);
    free(vp);
    free(bd);
}

static int apply_one(cluster_t *c, const node_t *nd, const apply_opts_t *o, apply_result_t *r)
{
    kvlist_t want = {0}, have = {0};
    strv_t layers = {0}, skipped = {0}, failed = {0}, held = {0};
    fchg_t fchg = {0};
    sb_t vdetail = {0};
    strv_t pkg_acts = {0}, svc_acts = {0};
    int pushed = 1;
    char *err = NULL, *root = sim_root(o->store_dir, nd);
    int record, changed = 0;
    remote_t rm = {0};

    if (desired_state(c, nd, &want, &err) < 0) {
        printf("  %s.%s[%d] %s\n    cannot plan: %s\n", c->name, nd->group, nd->index, nd->host, err);
        r->res = xrealloc(r->res, sizeof(op_t) * (size_t)(r->nres + 1));
        {
            char *nn = node_name(nd);
            r->res[r->nres++] = op_make("res", 3, nn, "failed", err);
            free(nn);
        }
        r->nodes_failed++;
        free(err);
        free(root);
        return -1;
    }
    load_applied(o->store_dir, nd, &have, &record);

    /* the layers whose settings differ */
    for (int i = 0; i < want.n; i++) {
        const kv_t *old = kv_get(&have, want.v[i].path);
        if (!old || strcmp(old->value, want.v[i].value)) {
            char *l = layer_of(want.v[i].path);
            if (strv_find(&layers, l) < 0)
                strv_push(&layers, l);
            else
                free(l);
        }
    }
    for (int i = 0; i < have.n; i++)
        if (!kv_get(&want, have.v[i].path)) {
            char *l = layer_of(have.v[i].path);
            if (strv_find(&layers, l) < 0)
                strv_push(&layers, l);
            else
                free(l);
        }
    if (o->only) {
        /* the other layers stay as they were applied */
        strv_t keep = {0};
        for (int i = 0; i < layers.n; i++) {
            if (!strcmp(layers.v[i], o->only))
                strv_push(&keep, xstrdup(layers.v[i]));
            else
                strv_push(&held, xstrdup(layers.v[i]));
        }
        strv_free(&layers);
        layers = keep;
    }
    if (!layers.n) {
        strv_free(&held);
        kvlist_free(&want);
        kvlist_free(&have);
        free(root);
        return 0;
    }

    {
        uint8_t k[32];
        rm.on = agent_key(o->store_dir, nd->group, nd->index, k) == 0;
    }
    if (rm.on) {
        free(root);
        root = xasprintf("%s/stage/%s.%d", o->store_dir, nd->group, nd->index);
        rmtree(root);
        if (mkdirs(root, &err) == 0 && (mkdir(root, 0700) == 0 || errno == EEXIST) &&
            remote_fetch(o->store_dir, nd, &layers, root, &rm, NULL) == 0) {
            rm.reached = 1;
            rm.actions_file = xasprintf("%s.actions", root);
            unlink(rm.actions_file);
        } else {
            if (!rm.err)
                rm.err = err ? err : xasprintf("cannot create %s: %s", root, strerror(errno));
            else
                free(err);
            err = NULL;
            rmtree(root); /* a dry run then shows the confctl batch */
        }
        printf("  %s.%s[%d] %s (agent%s%s)\n", c->name, nd->group, nd->index, nd->host,
               rm.reached ? "" : ": ", rm.reached ? "" : rm.err);
    } else {
        printf("  %s.%s[%d] %s\n", c->name, nd->group, nd->index, nd->host);
    }
    for (int li = 0; li < layers.n; li++) {
        const char *layer = layers.v[li];
        fsnap_t before = {0};
        int restarts0 = 0;
        printf("    %s\n", layer);
        print_diff_lines(&have, &want, layer);
        if (o->write) {
            fsnap(root, &before);
            restarts0 = count_restarts(rm.actions_file);
        }
        /* a "continue" below ends the layer: its files are compared after */
        do {
        if (rm.on && !rm.reached && o->write) {
            strv_push(&failed, xstrdup(layer)); /* stays pending; said once below */
            continue;
        }

        if (in_list(apps, layer) || !strcmp(layer, "front")) {
            /* one confctl batch per application: the whole change, or nothing */
            sb_t batch = {0};
            kvlist_t fw = {0}, fh = {0};
            const kvlist_t *W = &want, *H = &have;
            const char *eff = layer;
            char *out = NULL, *app;
            size_t ll;
            int rc;
            if (!strcmp(layer, "front")) {
                /* load balancer fronts are written as HAProxy config */
                char *e2 = NULL;
                if (lb_map(&want, &fw, &err) < 0 || lb_map(&have, &fh, &e2) < 0) {
                    printf("      %s\n", err ? err : e2);
                    free(err);
                    free(e2);
                    err = NULL;
                    kvlist_free(&fw);
                    kvlist_free(&fh);
                    strv_push(&failed, xstrdup(layer));
                    continue;
                }
                W = &fw;
                H = &fh;
                eff = "haproxy";
            }
            app = xasprintf("--%s", eff);
            ll = strlen(eff);
            for (int i = 0; i < W->n; i++) {
                const kv_t *old = kv_get(H, W->v[i].path);
                if (strncmp(W->v[i].path, eff, ll) || W->v[i].path[ll] != '.')
                    continue;
                if (old && !strcmp(old->value, W->v[i].value))
                    continue;
                sb_add(&batch, "set ");
                sq(&batch, W->v[i].path + ll + 1);
                sb_addc(&batch, ' ');
                sq(&batch, W->v[i].value);
                sb_addc(&batch, '\n');
            }
            for (int i = 0; i < H->n; i++) {
                if (strncmp(H->v[i].path, eff, ll) || H->v[i].path[ll] != '.')
                    continue;
                if (kv_get(W, H->v[i].path))
                    continue;
                sb_add(&batch, "rm ");
                sq(&batch, H->v[i].path + ll + 1);
                sb_add(&batch, " --if ");
                {
                    char *t = xasprintf("exists %s", H->v[i].path + ll + 1);
                    sq(&batch, t);
                    free(t);
                }
                sb_addc(&batch, '\n');
            }
            {
                char *argv[] = {(char *)confctl_path(), app, "batch", "-", o->write ? "-i" : "-n",
                                rm.reached ? "-q" : "--no-reload", NULL};
                if (o->write && mkdirs(root, &err) == 0) {
                    char *etc = xasprintf("%s/etc", root);
                    mkdirs(etc, &err);
                    free(etc);
                }
                /* a dry run against a node never applied before has no files yet: show the batch */
                if (!o->write && access(root, F_OK) != 0) {
                    printf("      confctl %s batch:\n", app);
                    {
                        char *b2 = xstrdup(batch.s ? batch.s : ""), *save = NULL;
                        for (char *l = strtok_r(b2, "\n", &save); l; l = strtok_r(NULL, "\n", &save))
                            printf("        %s\n", l);
                        free(b2);
                    }
                    rc = 0;
                    out = xstrdup("");
                } else {
                    rc = run_confctl(root, argv, batch.s ? batch.s : "", rm.reached ? rm.actions_file : NULL,
                                     &out);
                }
            }
            if (o->verbose || rc != 0) {
                char *save = NULL, *o2 = xstrdup(out);
                for (char *l = strtok_r(o2, "\n", &save); l; l = strtok_r(NULL, "\n", &save))
                    printf("      | %s\n", l);
                free(o2);
            }
            if (rc != 0) {
                printf("      confctl failed (exit %d); %s is left as it was\n", rc, layer);
                strv_push(&failed, xstrdup(layer));
            } else {
                changed = 1;
            }
            free(out);
            free(app);
            sb_free(&batch);
            kvlist_free(&fw);
            kvlist_free(&fh);
        } else if (!strcmp(layer, "hostname")) {
            const kv_t *h = kv_get(&want, "hostname");
            if (o->write && h) {
                char *p = xasprintf("%s/etc/hostname", root), *data = xasprintf("%s\n", h->value);
                if (write_atomic(p, data, &err) < 0) {
                    printf("      %s\n", err);
                    free(err);
                    err = NULL;
                    strv_push(&failed, xstrdup(layer));
                } else
                    changed = 1;
                free(p);
                free(data);
            } else {
                changed = 1;
            }
            if (!o->write)
                printf("      file /etc/hostname\n");
        } else if (!strcmp(layer, "net")) {
            strv_t paths = {0}, contents = {0}, oldp = {0}, oldc = {0};
            if (net_files(nd, &want, &paths, &contents, &err) < 0) {
                printf("      %s\n", err);
                free(err);
                err = NULL;
                strv_push(&failed, xstrdup(layer));
            } else {
                char *e2 = NULL;
                /* files for purposes that are gone are removed */
                net_files(nd, &have, &oldp, &oldc, &e2);
                free(e2);
                for (int i = 0; i < paths.n; i++) {
                    char *full = xasprintf("%s/%s", root, paths.v[i]);
                    printf("      file /%s\n", paths.v[i]);
                    if (o->write && write_atomic(full, contents.v[i], &err) < 0) {
                        printf("      %s\n", err);
                        free(err);
                        err = NULL;
                        if (strv_find(&failed, layer) < 0)
                            strv_push(&failed, xstrdup(layer));
                    }
                    free(full);
                }
                for (int i = 0; i < oldp.n; i++)
                    if (strv_find(&paths, oldp.v[i]) < 0) {
                        char *full = xasprintf("%s/%s", root, oldp.v[i]);
                        printf("      remove /%s\n", oldp.v[i]);
                        if (o->write)
                            unlink(full);
                        free(full);
                    }
                if (strv_find(&failed, layer) < 0)
                    changed = 1;
            }
            strv_free(&paths);
            strv_free(&contents);
            strv_free(&oldp);
            strv_free(&oldc);
        } else if (!strcmp(layer, "sysctl")) {
            char *data = sysctl_file(&want);
            char *p = xasprintf("%s/etc/sysctl.d/90-cnc.conf", root);
            printf("      file /etc/sysctl.d/90-cnc.conf\n");
            if (o->write) {
                if (data ? write_atomic(p, data, &err) < 0 : (unlink(p) < 0 && errno != ENOENT)) {
                    printf("      %s\n", err ? err : strerror(errno));
                    free(err);
                    err = NULL;
                    strv_push(&failed, xstrdup(layer));
                } else
                    changed = 1;
            } else {
                changed = 1;
            }
            free(p);
            free(data);
        } else if (!strcmp(layer, "pkg") || !strcmp(layer, "svc")) {
            strv_t acts = {0};
            if ((!strcmp(layer, "pkg") ? pkg_actions : svc_actions)(&have, &want, &acts, &err) < 0) {
                printf("      %s\n", err);
                free(err);
                err = NULL;
                strv_push(&failed, xstrdup(layer));
            } else {
                for (int i = 0; i < acts.n; i++)
                    printf("      %s\n", acts.v[i]);
                if (o->write && !rm.on)
                    sim_actions(root, &acts);
                for (int i = 0; i < acts.n; i++)
                    strv_push(!strcmp(layer, "pkg") ? &pkg_acts : &svc_acts, xstrdup(acts.v[i]));
                changed = 1;
            }
            strv_free(&acts);
        } else if (!strcmp(layer, "fw")) {
            char *data = fw_file(&want, &err);
            char *p = xasprintf("%s/etc/nftables.d/cnc.nft", root);
            if (!data) {
                printf("      %s\n", err);
                free(err);
                err = NULL;
                strv_push(&failed, xstrdup(layer));
            } else {
                printf("      file /etc/nftables.d/cnc.nft\n");
                if (o->write && write_atomic(p, data, &err) < 0) {
                    printf("      %s\n", err);
                    free(err);
                    err = NULL;
                    strv_push(&failed, xstrdup(layer));
                } else {
                    changed = 1;
                    if (o->write && !rm.on) {
                        strv_t one = {0};
                        strv_push(&one, xstrdup("nft /etc/nftables.d/cnc.nft"));
                        sim_actions(root, &one);
                        strv_free(&one);
                    }
                }
            }
            free(p);
            free(data);
        } else {
            printf("      %s has no module yet; not applied\n", layer);
            strv_push(&skipped, xstrdup(layer));
        }
        } while (0);
        if (o->write) {
            fsnap_t after;
            int cls = layer_class(&have, &want, layer);
            if (count_restarts(rm.actions_file) > restarts0)
                cls = 2;
            fsnap(root, &after);
            fchg_diff(&fchg, &before, &after, cls);
            fsnap_free(&after);
            fsnap_free(&before);
        }
    }

    /* a node with an agent: what changed in the staging root goes to it now */
    if (rm.on && o->write) {
        int ok = 0;
        if (rm.reached) {
            /* packages first among the actions, so their units exist for the reloads and starts after;
             * the agent writes the files before any action, and apt keeps them (--force-confold) */
            strv_t all = {0};
            for (int i = 0; i < pkg_acts.n; i++)
                strv_push(&all, xstrdup(pkg_acts.v[i]));
            for (int i = 0; i < rm.actions.n; i++)
                strv_push(&all, xstrdup(rm.actions.v[i]));
            strv_free(&rm.actions);
            rm.actions = all;
            for (int li = 0; li < layers.n; li++) {
                const char *l = layers.v[li];
                const kv_t *h = kv_get(&want, "hostname");
                if (strv_find(&failed, l) >= 0)
                    continue;
                if (!strcmp(l, "hostname") && h)
                    strv_push(&rm.actions, xasprintf("hostname %s", h->value));
                else if (!strcmp(l, "net"))
                    strv_push(&rm.actions, xstrdup("reload systemd-networkd"));
                else if (!strcmp(l, "sysctl"))
                    strv_push(&rm.actions, xstrdup("restart systemd-sysctl"));
                else if (!strcmp(l, "fw"))
                    strv_push(&rm.actions, xstrdup("nft /etc/nftables.d/cnc.nft"));
            }
            for (int i = 0; i < svc_acts.n; i++)
                strv_push(&rm.actions, xstrdup(svc_acts.v[i]));
            ok = remote_push(o->store_dir, nd, root, o->record, &rm) == 0;
        }
        if (!ok) {
            pushed = 0;
            printf("      not applied: %s\n", rm.err ? rm.err : "the agent is out of reach");
            for (int li = 0; li < layers.n; li++)
                if (strv_find(&failed, layers.v[li]) < 0 && strv_find(&skipped, layers.v[li]) < 0)
                    strv_push(&failed, xstrdup(layers.v[li]));
            changed = 0;
        }
    }
    /* the files that changed get their new versions, once they are on the node */
    if (o->write && pushed && fchg.path.n)
        versions_record(o->store_dir, nd, root, &fchg, o->record, &vdetail);
    strv_free(&fchg.path);
    free(fchg.cls);
    if (rm.on)
        rmtree(root);
    remote_free(&rm);

    /* the applied state: what we wanted, except layers that failed or were skipped keep their old values */
    if (o->write) {
        kvlist_t next = {0};
        next.v = xcalloc((size_t)(want.n + have.n + 1), sizeof(kv_t));
        for (int i = 0; i < want.n; i++) {
            char *l = layer_of(want.v[i].path);
            int keep_old = strv_find(&failed, l) >= 0 || strv_find(&skipped, l) >= 0 || strv_find(&held, l) >= 0;
            free(l);
            if (keep_old)
                continue;
            next.v[next.n].path = xstrdup(want.v[i].path);
            next.v[next.n].value = xstrdup(want.v[i].value);
            next.n++;
        }
        for (int i = 0; i < have.n; i++) {
            char *l = layer_of(have.v[i].path);
            int keep_old = strv_find(&failed, l) >= 0 || strv_find(&skipped, l) >= 0 || strv_find(&held, l) >= 0;
            free(l);
            if (!keep_old)
                continue;
            next.v[next.n].path = xstrdup(have.v[i].path);
            next.v[next.n].value = xstrdup(have.v[i].value);
            next.n++;
        }
        if (save_applied(o->store_dir, nd, &next, o->record, &err) < 0) {
            printf("    %s\n", err);
            free(err);
            err = NULL;
        }
        kvlist_free(&next);
    }

    {
        char *nn = node_name(nd), *detail;
        const char *status = failed.n ? (changed ? "partial" : "failed") : "ok";
        sb_t d = {0};
        if (failed.n) {
            char *j = strv_join(&failed, ",");
            sb_addf(&d, "failed: %s", j);
            free(j);
        }
        if (skipped.n) {
            char *j = strv_join(&skipped, ",");
            sb_addf(&d, "%sno module: %s", d.len ? "; " : "", j);
            free(j);
        }
        {
            char *j = strv_join(&layers, ",");
            sb_addf(&d, "%slayers: %s", d.len ? "; " : "", j);
            free(j);
        }
        if (vdetail.len)
            sb_addf(&d, "; versions: %s", vdetail.s);
        sb_free(&vdetail);
        detail = sb_take(&d);
        r->res = xrealloc(r->res, sizeof(op_t) * (size_t)(r->nres + 1));
        r->res[r->nres++] = op_make("res", 3, nn, status, detail);
        free(detail);
        free(nn);
        if (failed.n)
            r->nodes_failed++;
        if (changed)
            r->nodes_changed++;
    }

    strv_free(&layers);
    strv_free(&skipped);
    strv_free(&failed);
    strv_free(&held);
    strv_free(&pkg_acts);
    strv_free(&svc_acts);
    kvlist_free(&want);
    kvlist_free(&have);
    free(root);
    return 0;
}

int apply_nodes(cluster_t *c, const int *idx, int n, const apply_opts_t *o, apply_result_t *r)
{
    memset(r, 0, sizeof *r);
    for (int i = 0; i < n; i++)
        apply_one(c, &c->nodes[idx[i]], o, r);
    return r->nodes_failed ? -1 : 0;
}

void apply_result_free(apply_result_t *r)
{
    for (int i = 0; i < r->nres; i++)
        op_free(&r->res[i]);
    free(r->res);
    memset(r, 0, sizeof *r);
}

int node_pending(cluster_t *c, const node_t *nd, const char *store_dir, int *applied_record)
{
    kvlist_t want, have;
    char *err = NULL;
    int n = 0;

    if (desired_state(c, nd, &want, &err) < 0) {
        free(err);
        return -1;
    }
    load_applied(store_dir, nd, &have, applied_record);
    for (int i = 0; i < want.n; i++) {
        const kv_t *old = kv_get(&have, want.v[i].path);
        if (!old || strcmp(old->value, want.v[i].value))
            n++;
    }
    for (int i = 0; i < have.n; i++)
        if (!kv_get(&want, have.v[i].path))
            n++;
    kvlist_free(&want);
    kvlist_free(&have);
    return n;
}

/* ---- drift: config files changed on a node outside cnc ---- */

void drift_free(drift_t *d, int n)
{
    for (int i = 0; i < n; i++) {
        free(d[i].path);
        free(d[i].version);
        free(d[i].sha);
        free(d[i].now);
    }
    free(d);
}

/* the files' contents on the node: a simulated root, or fetched into a staging root */
static char *node_files(const char *store_dir, const node_t *nd, const strv_t *paths, int *staged, char **err)
{
    uint8_t k[32];
    char *root;
    remote_t rm = {0};
    *staged = agent_key(store_dir, nd->group, nd->index, k) == 0;
    if (!*staged)
        return sim_root(store_dir, nd);
    root = xasprintf("%s/stage/%s.%d.drift", store_dir, nd->group, nd->index);
    rmtree(root);
    if (mkdirs(root, err) < 0) {
        free(root);
        return NULL;
    }
    if (remote_fetch(store_dir, nd, NULL, root, &rm, paths) < 0) {
        *err = rm.err ? xstrdup(rm.err) : xstrdup("the agent is out of reach");
        remote_free(&rm);
        rmtree(root);
        free(root);
        return NULL;
    }
    remote_free(&rm);
    return root;
}

int drift_check(const char *store_dir, const node_t *nd, drift_t **out, char **err)
{
    fver_t *v;
    int nv = versions_load(store_dir, nd, &v), n = 0, staged;
    strv_t paths = {0};
    char *root;
    *out = NULL;
    /* each file's newest version */
    for (int k = nv - 1; k >= 0; k--)
        if (strv_find(&paths, v[k].path) < 0)
            strv_push(&paths, xstrdup(v[k].path));
    if (!paths.n) {
        versions_free(v, nv);
        return 0;
    }
    root = node_files(store_dir, nd, &paths, &staged, err);
    if (!root) {
        strv_free(&paths);
        versions_free(v, nv);
        return -1;
    }
    for (int i = 0; i < paths.n; i++) {
        fver_t *last = NULL;
        char *full, hex[65];
        drift_t d;
        for (int k = nv - 1; k >= 0 && !last; k--)
            if (!strcmp(v[k].path, paths.v[i]))
                last = &v[k];
        if (!strcmp(last->sha, "-"))
            continue; /* cnc removed it */
        memset(&d, 0, sizeof d);
        full = xasprintf("%s%s", root, paths.v[i]);
        d.now = read_file(full, &d.now_len);
        free(full);
        if (!d.now)
            d.state = "missing";
        else {
            sha256_hex(d.now, d.now_len, hex);
            d.state = strcmp(hex, last->sha) ? "changed" : "ok";
        }
        d.path = xstrdup(last->path);
        d.version = xstrdup(last->version);
        d.sha = xstrdup(last->sha);
        *out = xrealloc(*out, sizeof(drift_t) * (size_t)(n + 1));
        (*out)[n++] = d;
    }
    if (staged)
        rmtree(root);
    free(root);
    strv_free(&paths);
    versions_free(v, nv);
    return n;
}

int drift_fix(const char *store_dir, const node_t *nd, const char *path, int revert, int record, char **detail)
{
    drift_t *d;
    int n = drift_check(store_dir, nd, &d, detail), at = -1, staged, rc = -1;
    strv_t one = {0};
    char *root = NULL;
    if (n < 0)
        return -1;
    for (int i = 0; i < n; i++)
        if (!strcmp(d[i].path, path))
            at = i;
    if (at < 0 || !strcmp(d[at].state, "ok")) {
        *detail = at < 0 ? xasprintf("cnc has no version of %s on this node", path)
                         : xasprintf("%s is as cnc wrote it (%s): nothing to do", path, d[at].version);
        drift_free(d, n);
        return -1;
    }
    strv_push(&one, xstrdup(path));
    root = node_files(store_dir, nd, &one, &staged, detail);
    if (!root)
        goto out;
    if (!revert) {
        /* the node's content becomes the next version */
        fchg_t ch = {0};
        sb_t vd = {0};
        if (!d[at].now) {
            *detail = xasprintf("%s is gone from the node; revert writes it back", path);
            goto out;
        }
        fchg_add(&ch, path, 0);
        versions_record(store_dir, nd, root, &ch, record, &vd);
        *detail = xasprintf("%s as %s", path, vd.len ? strrchr(vd.s, ' ') + 1 : "?");
        sb_free(&vd);
        strv_free(&ch.path);
        free(ch.cls);
        rc = 0;
    } else {
        /* the last version goes back, and what makes it take effect runs */
        char *bp = blob_path(store_dir, d[at].sha), *full = xasprintf("%s%s", root, path), *data, *act;
        size_t len;
        data = read_file(bp, &len);
        act = file_action(path);
        free(bp);
        if (!data) {
            *detail = xasprintf("the content of %s %s is not in the store", path, d[at].version);
            free(full);
            free(act);
            goto out;
        }
        *strrchr(full, '/') = 0;
        if (mkdirs(full, detail) == 0)
            full[strlen(full)] = '/';
        if (*detail || write_file_atomic(full, data, len, 0644) < 0) {
            if (!*detail)
                *detail = xasprintf("cannot write %s: %s", full, strerror(errno));
        } else if (staged) {
            remote_t rm = {0};
            if (d[at].now) {
                /* what the node has now, so a change in between is refused */
                char hex[65];
                sha256_hex(d[at].now, d[at].now_len, hex);
                strv_push(&rm.paths, xstrdup(path));
                strv_push(&rm.hashes, xstrdup(hex));
            }
            if (act)
                strv_push(&rm.actions, xstrdup(act));
            if (remote_push(store_dir, nd, root, 0, &rm) == 0) {
                *detail = xasprintf("%s to %s", path, d[at].version);
                rc = 0;
            } else {
                *detail = xstrdup(rm.err ? rm.err : "the agent did not take it");
            }
            remote_free(&rm);
        } else {
            if (act) {
                strv_t a = {0};
                strv_push(&a, xstrdup(act));
                sim_actions(root, &a);
                strv_free(&a);
            }
            *detail = xasprintf("%s to %s", path, d[at].version);
            rc = 0;
        }
        free(full);
        free(data);
        free(act);
    }
out:
    if (root && staged)
        rmtree(root);
    free(root);
    strv_free(&one);
    drift_free(d, n);
    return rc;
}
