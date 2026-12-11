/* journal.c - the append-only, hash-chained change log that is cnc's store
 *
 * A record:
 *
 *   #12 2026-12-11T09:14:02Z glitch changeset sha256=<hex> prev=<hex>
 *   msg<TAB>move app master to new VPC address
 *   set<TAB>prod.app[master].net.vpc.ipv4<TAB>10.0.3.1/16<TAB>10.0.3.10/16
 *   end #12
 *
 * The hash covers "#12 <time> <author> <kind> prev=<hex>\n" and the body lines,
 * so changing, dropping or reordering a record breaks the chain.
 */
#include "journal.h"
#include "sha256.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char ZERO[] = "0000000000000000000000000000000000000000000000000000000000000000";

op_t op_make(const char *verb, int nf, ...)
{
    op_t o;
    va_list ap;
    o.verb = xstrdup(verb);
    o.nf = nf;
    o.f = xcalloc((size_t)nf, sizeof(char *));
    va_start(ap, nf);
    for (int i = 0; i < nf; i++) {
        const char *s = va_arg(ap, const char *);
        o.f[i] = s ? xstrdup(s) : NULL;
    }
    va_end(ap);
    return o;
}

void op_free(op_t *o)
{
    for (int i = 0; i < o->nf; i++)
        free(o->f[i]);
    free(o->f);
    free(o->verb);
    memset(o, 0, sizeof *o);
}

static void record_free(record_t *r)
{
    free(r->time);
    free(r->author);
    free(r->kind);
    free(r->hash);
    free(r->prev);
    free(r->msg);
    for (int i = 0; i < r->nops; i++)
        op_free(&r->ops[i]);
    free(r->ops);
    free(r->text);
}

void journal_free(journal_t *j)
{
    for (int i = 0; i < j->n; i++)
        record_free(&j->r[i]);
    free(j->r);
    free(j->bad_why);
    memset(j, 0, sizeof *j);
}

static char *read_journal(const char *path, int *missing)
{
    FILE *f = fopen(path, "rb");
    sb_t b = {0};
    char buf[8192];
    size_t n;

    *missing = 0;
    if (!f) {
        *missing = errno == ENOENT;
        return NULL;
    }
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        sb_addn(&b, buf, n);
    fclose(f);
    return sb_take(&b);
}

static op_t parse_op(const char *line)
{
    op_t o = {0};
    strv_t parts = {0};
    const char *p = line;

    /* split on tabs, keeping empty fields */
    for (;;) {
        const char *t = strchr(p, '\t');
        size_t n = t ? (size_t)(t - p) : strlen(p);
        strv_push(&parts, xstrndup(p, n));
        if (!t)
            break;
        p = t + 1;
    }
    o.verb = xstrdup(parts.v[0]);
    o.nf = parts.n - 1;
    o.f = xcalloc((size_t)(o.nf ? o.nf : 1), sizeof(char *));
    for (int i = 0; i < o.nf; i++)
        o.f[i] = field_unescape(parts.v[i + 1]);
    strv_free(&parts);
    return o;
}

static void hash_record(int id, const char *time, const char *author, const char *kind,
                        const char *prev, const char *body, char out[65])
{
    sb_t b = {0};
    sb_addf(&b, "#%d %s %s %s prev=%s\n", id, time, author, kind, prev);
    sb_add(&b, body);
    sha256_hex(b.s, b.len, out);
    sb_free(&b);
}

int journal_load(const char *path, journal_t *j, char **err)
{
    int missing;
    char *data = read_journal(path, &missing);
    char *p, *line_end;
    const char *prev = ZERO;

    memset(j, 0, sizeof *j);
    if (!data) {
        if (missing)
            return 0;
        *err = xasprintf("cannot read %s: %s", path, strerror(errno));
        return -1;
    }
    p = data;
    while (*p) {
        record_t r = {0};
        char hdr_time[64], hdr_author[256], hdr_kind[64], hdr_hash[80], hdr_prev[80];
        char *rec_start = p;
        sb_t body = {0};
        int ended = 0;
        char want[65];

        line_end = strchr(p, '\n');
        if (!line_end) {
            j->torn = 1;
            break;
        }
        *line_end = 0;
        if (sscanf(p, "#%d %63s %255s %63s sha256=%79s prev=%79s", &r.id, hdr_time, hdr_author, hdr_kind,
                   hdr_hash, hdr_prev) != 6) {
            *err = xasprintf("%s: bad record header: %s", path, p);
            free(data);
            journal_free(j);
            return -1;
        }
        *line_end = '\n';
        p = line_end + 1;
        while (*p) {
            line_end = strchr(p, '\n');
            if (!line_end)
                break;
            *line_end = 0;
            if (!strncmp(p, "end #", 5)) {
                ended = 1;
                *line_end = '\n';
                p = line_end + 1;
                break;
            }
            sb_add(&body, p);
            sb_addc(&body, '\n');
            if (!strncmp(p, "msg\t", 4)) {
                free(r.msg);
                r.msg = field_unescape(p + 4);
            } else {
                r.ops = xrealloc(r.ops, sizeof(op_t) * (size_t)(r.nops + 1));
                r.ops[r.nops++] = parse_op(p);
            }
            *line_end = '\n';
            p = line_end + 1;
        }
        if (!ended) {
            j->torn = 1;
            sb_free(&body);
            record_free(&r);
            break;
        }
        r.time = xstrdup(hdr_time);
        r.author = xstrdup(hdr_author);
        r.kind = xstrdup(hdr_kind);
        r.hash = xstrdup(hdr_hash);
        r.prev = xstrdup(hdr_prev);
        r.text = xstrndup(rec_start, (size_t)(p - rec_start));
        hash_record(r.id, r.time, r.author, r.kind, r.prev, body.s ? body.s : "", want);
        sb_free(&body);
        if (!j->bad) {
            if (r.id != j->n + 1) {
                j->bad = r.id;
                j->bad_why = xasprintf("record #%d where #%d was expected", r.id, j->n + 1);
            } else if (strcmp(r.prev, prev) != 0) {
                j->bad = r.id;
                j->bad_why = xasprintf("#%d does not follow #%d (prev hash differs)", r.id, r.id - 1);
            } else if (strcmp(r.hash, want) != 0) {
                j->bad = r.id;
                j->bad_why = xasprintf("#%d was changed after it was written (hash differs)", r.id);
            }
        }
        j->r = xrealloc(j->r, sizeof(record_t) * (size_t)(j->n + 1));
        j->r[j->n++] = r;
        prev = j->r[j->n - 1].hash;
    }
    free(data);
    return 0;
}

int journal_append(const char *path, journal_t *j, const char *author, const char *kind,
                   const char *msg, const op_t *ops, int nops, char **err)
{
    sb_t body = {0}, rec = {0};
    char hash[65], tbuf[64];
    const char *prev = j->n ? j->r[j->n - 1].hash : ZERO;
    int id = j->n + 1;
    time_t now = time(NULL);
    struct tm tm;
    int fd;
    char *auth = xstrdup(author && *author ? author : "unknown");

    for (char *a = auth; *a; a++)
        if (*a == ' ' || *a == '\t' || *a == '\n')
            *a = '_';
    gmtime_r(&now, &tm);
    strftime(tbuf, sizeof tbuf, "%Y-%m-%dT%H:%M:%SZ", &tm);

    if (msg && *msg) {
        char *e = field_escape(msg);
        sb_addf(&body, "msg\t%s\n", e);
        free(e);
    }
    for (int i = 0; i < nops; i++) {
        sb_add(&body, ops[i].verb);
        for (int k = 0; k < ops[i].nf; k++) {
            char *e = field_escape(ops[i].f[k]);
            sb_addc(&body, '\t');
            sb_add(&body, e);
            free(e);
        }
        sb_addc(&body, '\n');
    }
    hash_record(id, tbuf, auth, kind, prev, body.s ? body.s : "", hash);
    sb_addf(&rec, "#%d %s %s %s sha256=%s prev=%s\n", id, tbuf, auth, kind, hash, prev);
    sb_add(&rec, body.s ? body.s : "");
    sb_addf(&rec, "end #%d\n", id);

    fd = open(path, O_WRONLY | O_APPEND | O_CREAT, 0640);
    if (fd < 0) {
        *err = xasprintf("cannot open %s: %s", path, strerror(errno));
        goto fail;
    }
    {
        size_t off = 0;
        while (off < rec.len) {
            ssize_t w = write(fd, rec.s + off, rec.len - off);
            if (w < 0) {
                if (errno == EINTR)
                    continue;
                *err = xasprintf("cannot write %s: %s", path, strerror(errno));
                close(fd);
                goto fail;
            }
            off += (size_t)w;
        }
    }
    if (fsync(fd) < 0) {
        *err = xasprintf("cannot sync %s: %s", path, strerror(errno));
        close(fd);
        goto fail;
    }
    close(fd);

    /* keep the in-memory journal in step */
    {
        record_t r = {0};
        r.id = id;
        r.time = xstrdup(tbuf);
        r.author = auth;
        r.kind = xstrdup(kind);
        r.hash = xstrdup(hash);
        r.prev = xstrdup(prev);
        r.msg = msg && *msg ? xstrdup(msg) : NULL;
        r.nops = nops;
        r.ops = xcalloc((size_t)(nops ? nops : 1), sizeof(op_t));
        for (int i = 0; i < nops; i++) {
            r.ops[i].verb = xstrdup(ops[i].verb);
            r.ops[i].nf = ops[i].nf;
            r.ops[i].f = xcalloc((size_t)(ops[i].nf ? ops[i].nf : 1), sizeof(char *));
            for (int k = 0; k < ops[i].nf; k++)
                r.ops[i].f[k] = ops[i].f[k] ? xstrdup(ops[i].f[k]) : NULL;
        }
        r.text = sb_take(&rec);
        j->r = xrealloc(j->r, sizeof(record_t) * (size_t)(j->n + 1));
        j->r[j->n++] = r;
    }
    sb_free(&body);
    return id;
fail:
    free(auth);
    sb_free(&body);
    sb_free(&rec);
    return -1;
}

static int need(const op_t *o, int nf, char **err)
{
    if (o->nf < nf) {
        *err = xasprintf("'%s' needs %d fields, has %d", o->verb, nf, o->nf);
        return -1;
    }
    for (int i = 0; i < nf; i++)
        if (!o->f[i] && !(i >= 1 && (!strcmp(o->verb, "set") || !strcmp(o->verb, "rm")))) {
            *err = xasprintf("'%s' field %d is empty", o->verb, i + 1);
            return -1;
        }
    return 0;
}

int op_apply(cluster_t *c, const op_t *o, char **err)
{
    if (!strcmp(o->verb, "init")) {
        if (need(o, 1, err) < 0)
            return -1;
        free(c->name);
        c->name = xstrdup(o->f[0]);
        return 0;
    }
    if (!strcmp(o->verb, "group")) {
        strv_t roles;
        if (need(o, 2, err) < 0)
            return -1;
        if (find_group(c, o->f[0])) {
            *err = xasprintf("group %s exists", o->f[0]);
            return -1;
        }
        roles = strv_split(o->f[1], ',');
        add_group(c, o->f[0], &roles);
        strv_free(&roles);
        return 0;
    }
    if (!strcmp(o->verb, "node")) {
        strv_t roles;
        if (need(o, 4, err) < 0)
            return -1;
        if (!find_group(c, o->f[0])) {
            *err = xasprintf("no group %s", o->f[0]);
            return -1;
        }
        if (find_node(c, o->f[0], atoi(o->f[1]))) {
            *err = xasprintf("%s[%s] exists", o->f[0], o->f[1]);
            return -1;
        }
        roles = strv_split(o->f[3], ',');
        add_node(c, o->f[0], atoi(o->f[1]), o->f[2], &roles);
        strv_free(&roles);
        return 0;
    }
    if (!strcmp(o->verb, "set") || !strcmp(o->verb, "rm")) {
        int is_set = !strcmp(o->verb, "set");
        addr_t a;
        level_t lv;
        char *role;
        int index;
        char *old;

        if (need(o, is_set ? 3 : 2, err) < 0)
            return -1;
        if (!o->f[0]) {
            *err = xstrdup("empty address");
            return -1;
        }
        if (addr_parse(c, o->f[0], &a, err) < 0)
            return -1;
        if (!*a.path) {
            *err = xasprintf("%s names no setting", o->f[0]);
            addr_free(&a);
            return -1;
        }
        if (addr_level(c, &a, &lv, &role, &index, err) < 0) {
            addr_free(&a);
            return -1;
        }
        old = put_setting(c, lv, a.group, role, index, a.path, is_set ? o->f[2] : NULL);
        free(old);
        addr_free(&a);
        return 0;
    }
    if (!strcmp(o->verb, "host")) {
        /* host G[I] OLD NEW: the node's hardware was replaced; index, roles and settings stay */
        const char *br;
        char *g;
        node_t *n;
        if (need(o, 3, err) < 0)
            return -1;
        br = strrchr(o->f[0], '[');
        if (!br) {
            *err = xasprintf("host: %s is not a node", o->f[0]);
            return -1;
        }
        g = xstrndup(o->f[0], (size_t)(br - o->f[0]));
        n = find_node(c, g, atoi(br + 1));
        free(g);
        if (!n) {
            *err = xasprintf("host: no node %s", o->f[0]);
            return -1;
        }
        free(n->host);
        n->host = xstrdup(o->f[2]);
        return 0;
    }
    if (!strcmp(o->verb, "res"))
        return 0; /* the result of an apply on a node: history, not state */
    *err = xasprintf("unknown journal verb '%s'", o->verb);
    return -1;
}

int journal_replay(const journal_t *j, cluster_t *c, char **err)
{
    return journal_replay_range(j, 0, j->n, c, err);
}

int journal_replay_range(const journal_t *j, int from, int to, cluster_t *c, char **err)
{
    for (int i = from; i < to; i++)
        for (int k = 0; k < j->r[i].nops; k++) {
            char *e = NULL;
            if (op_apply(c, &j->r[i].ops[k], &e) < 0) {
                *err = xasprintf("record #%d: %s", j->r[i].id, e);
                free(e);
                return -1;
            }
        }
    return 0;
}
