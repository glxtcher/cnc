/* apply.c - bring nodes to their desired state (simulated nodes for now) */
#include "apply.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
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

/* the node's desired state with every value final; facts (hw.* and reported ones) and cnc.* are left out */
static int desired_state(cluster_t *c, const node_t *nd, kvlist_t *out, char **err)
{
    kvlist_t st;
    if (node_state(c, nd, &st, err) < 0)
        return -1;
    out->v = xcalloc((size_t)(st.n ? st.n : 1), sizeof(kv_t));
    out->n = 0;
    for (int i = 0; i < st.n; i++) {
        char *v;
        /* facts describe the node; cnc.* is for cnc itself */
        if (!strncmp(st.v[i].path, "hw.", 3) || !strcmp(st.v[i].path, "hw") ||
            !strncmp(st.v[i].path, "cnc.", 4) || (st.v[i].origin && !strncmp(st.v[i].origin, "fact ", 5)))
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
static int run_confctl(const char *root, char *const argv[], const char *input, char **out)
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
        setenv("CONFCTL_SBIN", "", 1);        /* no application checks on a simulated node */
        setenv("CONFCTL_SYSTEMCTL", "true", 1); /* and no service reloads */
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
            printf("      %s: (none) -> %s\n", want->v[i].path, want->v[i].value);
        else if (strcmp(old->value, want->v[i].value))
            printf("      %s: %s -> %s\n", want->v[i].path, old->value, want->v[i].value);
    }
    for (int i = 0; i < have->n; i++) {
        char *l = layer_of(have->v[i].path);
        int match = !strcmp(l, layer);
        free(l);
        if (match && !kv_get(want, have->v[i].path))
            printf("      %s: %s -> (none)\n", have->v[i].path, have->v[i].value);
    }
}

static int apply_one(cluster_t *c, const node_t *nd, const apply_opts_t *o, apply_result_t *r)
{
    kvlist_t want = {0}, have = {0};
    strv_t layers = {0}, skipped = {0}, failed = {0};
    char *err = NULL, *root = sim_root(o->store_dir, nd);
    int record, changed = 0;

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
    if (!layers.n) {
        kvlist_free(&want);
        kvlist_free(&have);
        free(root);
        return 0;
    }

    printf("  %s.%s[%d] %s\n", c->name, nd->group, nd->index, nd->host);
    for (int li = 0; li < layers.n; li++) {
        const char *layer = layers.v[li];
        printf("    %s\n", layer);
        print_diff_lines(&have, &want, layer);

        if (in_list(apps, layer)) {
            /* one confctl batch per application: the whole change, or nothing */
            sb_t batch = {0};
            char *out = NULL, *app = xasprintf("--%s", layer);
            size_t ll = strlen(layer);
            int rc;
            for (int i = 0; i < want.n; i++) {
                const kv_t *old = kv_get(&have, want.v[i].path);
                if (strncmp(want.v[i].path, layer, ll) || want.v[i].path[ll] != '.')
                    continue;
                if (old && !strcmp(old->value, want.v[i].value))
                    continue;
                sb_add(&batch, "set ");
                sq(&batch, want.v[i].path + ll + 1);
                sb_addc(&batch, ' ');
                sq(&batch, want.v[i].value);
                sb_addc(&batch, '\n');
            }
            for (int i = 0; i < have.n; i++) {
                if (strncmp(have.v[i].path, layer, ll) || have.v[i].path[ll] != '.')
                    continue;
                if (kv_get(&want, have.v[i].path))
                    continue;
                sb_add(&batch, "rm ");
                sq(&batch, have.v[i].path + ll + 1);
                sb_add(&batch, " --if ");
                {
                    char *t = xasprintf("exists %s", have.v[i].path + ll + 1);
                    sq(&batch, t);
                    free(t);
                }
                sb_addc(&batch, '\n');
            }
            {
                char *argv[] = {(char *)confctl_path(), app, "batch", "-", o->write ? "-i" : "-n",
                                "--no-reload", NULL};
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
                    rc = run_confctl(root, argv, batch.s ? batch.s : "", &out);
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
        } else {
            printf("      %s has no module yet; not applied\n", layer);
            strv_push(&skipped, xstrdup(layer));
        }
    }

    /* the applied state: what we wanted, except layers that failed or were skipped keep their old values */
    if (o->write) {
        kvlist_t next = {0};
        next.v = xcalloc((size_t)(want.n + have.n + 1), sizeof(kv_t));
        for (int i = 0; i < want.n; i++) {
            char *l = layer_of(want.v[i].path);
            int keep_old = strv_find(&failed, l) >= 0 || strv_find(&skipped, l) >= 0;
            free(l);
            if (keep_old)
                continue;
            next.v[next.n].path = xstrdup(want.v[i].path);
            next.v[next.n].value = xstrdup(want.v[i].value);
            next.n++;
        }
        for (int i = 0; i < have.n; i++) {
            char *l = layer_of(have.v[i].path);
            int keep_old = strv_find(&failed, l) >= 0 || strv_find(&skipped, l) >= 0;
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
