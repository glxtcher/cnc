/* snapshot.c - the cluster at a record, so that loading replays only what came after it */
#include "snapshot.h"
#include "sha256.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int snap_every(void)
{
    const char *e = getenv("CNC_SNAPSHOT_EVERY");
    int n = e && is_int(e) ? atoi(e) : 500;
    return n > 0 ? n : 500;
}

static const char LV[] = "CGRN"; /* cluster, group, role, node */

static void field(sb_t *b, const char *s)
{
    char *e = field_escape(s);
    sb_addc(b, '\t');
    sb_add(b, e);
    free(e);
}

char *snapshot_text(const cluster_t *c, int id, const char *hash)
{
    sb_t b = {0};
    char sum[65];

    sb_addf(&b, "cnc-snapshot 1\nrecord %d %s\ncluster", id, hash);
    field(&b, c->name);
    sb_addc(&b, '\n');
    for (int i = 0; i < c->ngroups; i++) {
        char *r = strv_join(&c->groups[i].roles, ",");
        sb_add(&b, "group");
        field(&b, c->groups[i].name);
        field(&b, r);
        sb_addc(&b, '\n');
        free(r);
    }
    for (int i = 0; i < c->nnodes; i++) {
        const node_t *n = &c->nodes[i];
        char *r = strv_join(&n->roles, ",");
        sb_add(&b, "node");
        field(&b, n->group);
        sb_addf(&b, "\t%d", n->index);
        field(&b, n->host);
        field(&b, r);
        sb_addc(&b, '\n');
        free(r);
    }
    /* in the cluster's own order, so that what comes after replays the same */
    for (int i = 0; i < c->nsettings; i++) {
        const setting_t *s = &c->settings[i];
        sb_addf(&b, "setting\t%c", LV[s->lv]);
        field(&b, s->group);
        field(&b, s->role);
        sb_addf(&b, "\t%d", s->index);
        field(&b, s->path);
        field(&b, s->value);
        sb_addc(&b, '\n');
    }
    sha256_hex(b.s, b.len, sum);
    sb_addf(&b, "end %s\n", sum);
    return sb_take(&b);
}

/* the tab-separated fields of a line, unescaped */
static strv_t fields(const char *line, size_t len)
{
    strv_t v = {0};
    const char *p = line, *end = line + len;
    for (;;) {
        const char *t = memchr(p, '\t', (size_t)(end - p));
        char *raw = xstrndup(p, t ? (size_t)(t - p) : (size_t)(end - p));
        strv_push(&v, field_unescape(raw));
        free(raw);
        if (!t)
            break;
        p = t + 1;
    }
    return v;
}

int snapshot_parse(const char *text, cluster_t *c, int *id, char **hash, char **err)
{
    const char *end = strstr(text, "\nend "), *p;
    char sum[65], h[80];
    int line = 0;

    *hash = NULL;
    if (strncmp(text, "cnc-snapshot 1\n", 15) || !end) {
        *err = xstrdup("not a cnc snapshot, or cut short");
        return -1;
    }
    end++; /* past the newline: the checksum covers everything before "end" */
    sha256_hex(text, (size_t)(end - text), sum);
    if (strncmp(end + 4, sum, 64) || end[68] != '\n') {
        *err = xstrdup("its checksum does not match its content");
        return -1;
    }
    p = text + 15;
    if (sscanf(p, "record %d %79s", id, h) != 2 || strlen(h) != 64) {
        *err = xstrdup("no record line");
        return -1;
    }
    p = strchr(p, '\n') + 1;
    while (p < end) {
        const char *nl = strchr(p, '\n');
        strv_t f = fields(p, (size_t)(nl - p));
        line++;
        if (!strcmp(f.v[0], "cluster") && f.n == 2 && f.v[1]) {
            free(c->name);
            c->name = xstrdup(f.v[1]);
        } else if (!strcmp(f.v[0], "group") && f.n == 3 && f.v[1] && f.v[2]) {
            strv_t roles = strv_split(f.v[2], ',');
            add_group(c, f.v[1], &roles);
            strv_free(&roles);
        } else if (!strcmp(f.v[0], "node") && f.n == 5 && f.v[1] && f.v[2] && f.v[3] && f.v[4] &&
                   is_int(f.v[2])) {
            strv_t roles = strv_split(f.v[4], ',');
            add_node(c, f.v[1], atoi(f.v[2]), f.v[3], &roles);
            strv_free(&roles);
        } else if (!strcmp(f.v[0], "setting") && f.n == 7 && f.v[1] && strlen(f.v[1]) == 1 &&
                   strchr(LV, f.v[1][0]) && f.v[4] && is_int(f.v[4]) && f.v[5] && f.v[6]) {
            free(put_setting(c, (level_t)(strchr(LV, f.v[1][0]) - LV), f.v[2], f.v[3], atoi(f.v[4]), f.v[5],
                             f.v[6]));
        } else {
            *err = xasprintf("line %d: cannot read '%s'", line + 2, f.v[0] ? f.v[0] : "");
            strv_free(&f);
            return -1;
        }
        strv_free(&f);
        p = nl + 1;
    }
    *hash = xstrdup(h);
    return 0;
}

static int cmp_int(const void *a, const void *b)
{
    int x = *(const int *)a, y = *(const int *)b;
    return x < y ? -1 : x > y;
}

int snapshot_ids(const char *dir, int **ids)
{
    char *sd = xasprintf("%s/snapshots", dir);
    DIR *d = opendir(sd);
    struct dirent *e;
    int n = 0;

    *ids = NULL;
    free(sd);
    if (!d)
        return 0;
    while ((e = readdir(d))) {
        if (!is_int(e->d_name) || e->d_name[0] == '-')
            continue;
        *ids = xrealloc(*ids, sizeof(int) * (size_t)(n + 1));
        (*ids)[n++] = atoi(e->d_name);
    }
    closedir(d);
    if (n)
        qsort(*ids, (size_t)n, sizeof(int), cmp_int);
    return n;
}

int snapshot_write(const char *dir, const char *text, int id, char **err)
{
    char *sd = xasprintf("%s/snapshots", dir), *path = xasprintf("%s/%d", sd, id);
    int *ids, n, rc = 0;

    mkdir(sd, 0750);
    if (write_file_atomic(path, text, strlen(text), 0640) < 0) {
        *err = xasprintf("cannot write %s: %s", path, strerror(errno));
        rc = -1;
    }
    n = snapshot_ids(dir, &ids);
    for (int i = 0; i + SNAP_KEEP < n; i++) {
        char *old = xasprintf("%s/%d", sd, ids[i]);
        unlink(old);
        free(old);
    }
    free(ids);
    free(sd);
    free(path);
    return rc;
}

int cluster_load(const char *dir, const journal_t *j, cluster_t *c, char **err)
{
    int *ids, n = dir ? snapshot_ids(dir, &ids) : 0, from = 0;

    /* the newest that fits this journal; a damaged journal replays from the start */
    for (int i = n - 1; i >= 0 && !j->bad; i--) {
        char *path, *text, *hash = NULL, *e = NULL;
        cluster_t t;
        int id;
        if (ids[i] > j->n || ids[i] < 1)
            continue;
        path = xasprintf("%s/snapshots/%d", dir, ids[i]);
        text = read_file(path, NULL);
        cluster_init(&t, c->name);
        if (!text)
            e = xasprintf("cannot read it: %s", strerror(errno));
        else if (snapshot_parse(text, &t, &id, &hash, &e) == 0 &&
                 (id != ids[i] || strcmp(hash, j->r[id - 1].hash)))
            e = xasprintf("it was taken from another journal (#%d differs)", ids[i]);
        if (e) {
            fprintf(stderr, "%s: warning: snapshot %s is not used: %s (cnc fsck)\n", prog_name, path, e);
            cluster_free(&t);
        } else {
            cluster_free(c);
            *c = t;
            from = id;
        }
        free(e);
        free(hash);
        free(text);
        free(path);
        if (from)
            break;
    }
    if (n)
        free(ids);
    if (journal_replay_range(j, from, j->n, c, err) < 0)
        return -1;
    return from;
}

void snapshot_maybe(const char *dir, const journal_t *j, const char *name)
{
    int *ids, n = snapshot_ids(dir, &ids), newest = n ? ids[n - 1] : 0;
    cluster_t c;
    char *err = NULL;

    if (n)
        free(ids);
    if (j->bad || j->n - newest < snap_every())
        return;
    cluster_init(&c, name);
    if (cluster_load(dir, j, &c, &err) >= 0) {
        char *text = snapshot_text(&c, j->n, j->r[j->n - 1].hash);
        if (snapshot_write(dir, text, j->n, &err) < 0)
            fprintf(stderr, "%s: warning: %s\n", prog_name, err);
        free(text);
    } else {
        fprintf(stderr, "%s: warning: no snapshot: %s\n", prog_name, err);
    }
    free(err);
    cluster_free(&c);
}
