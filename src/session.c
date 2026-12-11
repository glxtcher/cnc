/* session.c - analysis sessions: pulled logs kept compressed, read back merged */
#define _GNU_SOURCE
#include "session.h"
#include "apply.h"
#include "conn.h"
#include "gz.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

#define BLK_HDR 28
#define SEG_MAGIC "cncseg1\n"

/* ---- bytes ---- */

static void put_varint(sb_t *b, uint64_t v)
{
    while (v >= 0x80) {
        sb_addc(b, (char)(v | 0x80));
        v >>= 7;
    }
    sb_addc(b, (char)v);
}

static void put_zz(sb_t *b, int64_t d)
{
    put_varint(b, ((uint64_t)d << 1) ^ (uint64_t)(d >> 63));
}

static int get_varint(const uint8_t **p, const uint8_t *end, uint64_t *v)
{
    uint64_t r = 0;
    for (int shift = 0; shift < 64; shift += 7) {
        uint8_t c;
        if (*p >= end)
            return -1;
        c = *(*p)++;
        r |= (uint64_t)(c & 0x7f) << shift;
        if (!(c & 0x80)) {
            *v = r;
            return 0;
        }
    }
    return -1;
}

static int get_zz(const uint8_t **p, const uint8_t *end, int64_t *v)
{
    uint64_t z;
    if (get_varint(p, end, &z) < 0)
        return -1;
    *v = (int64_t)((z >> 1) ^ (~(z & 1) + 1));
    return 0;
}

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void be64(uint8_t *p, int64_t v)
{
    be32(p, (uint32_t)((uint64_t)v >> 32));
    be32(p + 4, (uint32_t)v);
}

static int64_t rd64(const uint8_t *p)
{
    return (int64_t)((uint64_t)rd32(p) << 32 | rd32(p + 4));
}

static char *num(int64_t v)
{
    return xasprintf("%lld", (long long)v);
}

static int64_t tlv_num(const uint8_t *b, size_t l, uint8_t tag)
{
    char *s = tlv_get_str(b, l, tag, 0);
    int64_t v = s ? strtoll(s, NULL, 10) : 0;
    free(s);
    return v;
}

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---- records held while writing ---- */

typedef struct {
    int64_t ms;
    uint64_t seq, offset;
    int32_t file;
    uint8_t level;
    uint32_t len;
    size_t text; /* in the writer's arena */
} wrec_t;

static int wrec_cmp(const void *a, const void *b)
{
    const wrec_t *x = a, *y = b;
    if (x->ms != y->ms)
        return x->ms < y->ms ? -1 : 1;
    if (x->seq != y->seq)
        return x->seq < y->seq ? -1 : 1;
    return 0;
}

/* the block of k records (sorted) to f; its size, or -1 */
static long write_block(FILE *f, const wrec_t *v, int k, const char *arena)
{
    sb_t raw = {0};
    uint8_t hdr[BLK_HDR];
    char *z;
    size_t zl;
    int64_t prev = v[0].ms;
    uint64_t pseq = 0, poff = 0;
    long rc;

    for (int i = 0; i < k; i++) {
        put_zz(&raw, v[i].ms - prev);
        prev = v[i].ms;
    }
    for (int i = 0; i < k; i++) {
        put_zz(&raw, (int64_t)(v[i].seq - pseq));
        pseq = v[i].seq;
    }
    for (int i = 0; i < k; i++)
        sb_addc(&raw, (char)v[i].level);
    for (int i = 0; i < k; i++)
        put_varint(&raw, (uint64_t)(v[i].file + 1));
    for (int i = 0; i < k; i++) {
        put_zz(&raw, (int64_t)(v[i].offset - poff));
        poff = v[i].offset;
    }
    for (int i = 0; i < k; i++)
        put_varint(&raw, v[i].len);
    for (int i = 0; i < k; i++)
        sb_addn(&raw, arena + v[i].text, v[i].len);
    deflate_raw(raw.s ? raw.s : "", raw.len, &z, &zl);
    be32(hdr, (uint32_t)zl);
    be32(hdr + 4, (uint32_t)raw.len);
    be32(hdr + 8, (uint32_t)k);
    be64(hdr + 12, v[0].ms);
    be64(hdr + 20, v[k - 1].ms);
    rc = fwrite(hdr, 1, BLK_HDR, f) == BLK_HDR && fwrite(z, 1, zl, f) == zl ? (long)(BLK_HDR + zl) : -1;
    free(z);
    sb_free(&raw);
    return rc;
}

static void write_trailer(sb_t *out, const char *node, const char *host, const char *service, const char *source,
                          const char *group, int index, const strv_t *files, const char *format, int64_t pulled,
                          int64_t since, int64_t until, uint64_t records)
{
    tlv_t t = {0};
    char *s;
    uint8_t l[4];
    tlv_add_str(&t, 1, node ? node : "");
    tlv_add_str(&t, 2, host ? host : "");
    tlv_add_str(&t, 3, service ? service : "");
    tlv_add_str(&t, 4, source ? source : "");
    tlv_add_str(&t, 5, group ? group : "");
    tlv_add_u32(&t, 6, (uint32_t)index);
    for (int i = 0; files && i < files->n; i++)
        tlv_add_str(&t, 7, files->v[i]);
    tlv_add_str(&t, 8, format ? format : "");
    s = num(pulled);
    tlv_add_str(&t, 9, s);
    free(s);
    s = num(since);
    tlv_add_str(&t, 10, s);
    free(s);
    s = num(until);
    tlv_add_str(&t, 11, s);
    free(s);
    s = num((int64_t)records);
    tlv_add_str(&t, 12, s);
    free(s);
    sb_addn(out, (const char *)t.buf, t.len);
    be32(l, (uint32_t)t.len);
    sb_addn(out, (const char *)l, 4);
    sb_add(out, SEG_MAGIC);
    tlv_free(&t);
}

struct segw {
    char *path, *tmp;
    FILE *f;
    wrec_t *v;
    int n, cap;
    sb_t arena;
    uint64_t records;
    off_t bytes;
    int failed;
};

static char *seg_file(const char *dir, const char *node, const char *source)
{
    char *name = xasprintf("%s@%s.seg", node, source);
    for (char *p = name; *p; p++)
        if (*p == '/' || *p == ' ')
            *p = '_';
    char *path = xasprintf("%s/%s", dir, name);
    free(name);
    return path;
}

segw_t *segw_open(const char *dir, const char *node, const char *source, char **err)
{
    segw_t *w = xcalloc(1, sizeof *w);
    w->path = seg_file(dir, node, source);
    w->tmp = xasprintf("%s.tmp%ld", w->path, (long)getpid());
    {
        int fd = open(w->tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600); /* logs: for the controller's user only */
        w->f = fd >= 0 ? fdopen(fd, "wb") : NULL;
        if (fd >= 0 && !w->f)
            close(fd);
    }
    if (!w->f) {
        *err = xasprintf("%s: %s", w->tmp, strerror(errno));
        free(w->path);
        free(w->tmp);
        free(w);
        return NULL;
    }
    return w;
}

/* writes the oldest records: one block's worth, or all with all set */
static int flush_some(segw_t *w, int all)
{
    int k;
    size_t bytes = 0;
    sb_t keep = {0};
    if (!w->n)
        return 0;
    qsort(w->v, (size_t)w->n, sizeof *w->v, wrec_cmp);
    do {
        for (k = 0; k < w->n && k < SEG_BLOCK_RECORDS && bytes < SEG_BLOCK_BYTES; k++)
            bytes += w->v[k].len;
        long sz = write_block(w->f, w->v, k, w->arena.s);
        if (sz < 0) {
            w->failed = 1;
            return -1;
        }
        w->bytes += sz;
        /* the rest stays, its text moved to the front of a new arena */
        for (int i = k; i < w->n; i++) {
            size_t at = keep.len;
            sb_addn(&keep, w->arena.s + w->v[i].text, w->v[i].len);
            w->v[i].text = at;
        }
        memmove(w->v, w->v + k, sizeof *w->v * (size_t)(w->n - k));
        w->n -= k;
        sb_free(&w->arena);
        w->arena = keep;
        memset(&keep, 0, sizeof keep);
        bytes = 0;
    } while (all && w->n);
    return 0;
}

int segw_add(segw_t *w, const logrec_t *r)
{
    wrec_t *x;
    if (w->failed)
        return -1;
    if (w->n == w->cap) {
        w->cap = w->cap ? w->cap * 2 : 1024;
        w->v = xrealloc(w->v, sizeof *w->v * (size_t)w->cap);
    }
    x = &w->v[w->n++];
    x->ms = r->ms;
    x->seq = r->seq;
    x->offset = r->offset;
    x->file = r->file;
    x->level = (uint8_t)r->level;
    x->len = (uint32_t)r->len;
    x->text = w->arena.len;
    sb_addn(&w->arena, r->text, r->len);
    w->records++;
    if (w->n >= 2 * SEG_BLOCK_RECORDS || w->arena.len >= 2 * SEG_BLOCK_BYTES)
        return flush_some(w, 0);
    return 0;
}

uint64_t segw_records(const segw_t *w)
{
    return w->records;
}

off_t segw_bytes(const segw_t *w)
{
    return w->bytes;
}

static void segw_free(segw_t *w)
{
    free(w->path);
    free(w->tmp);
    free(w->v);
    sb_free(&w->arena);
    free(w);
}

int segw_close(segw_t *w, const segmeta_t *m, char **err)
{
    sb_t tr = {0};
    int rc = -1;
    if (flush_some(w, 1) < 0 || w->failed) {
        *err = xasprintf("%s: %s", w->tmp, strerror(errno ? errno : EIO));
        goto out;
    }
    write_trailer(&tr, m->node, m->host, m->service, m->source, m->group, m->index, m->files, m->format, now_ms(),
                  m->since, m->until, w->records);
    if (fwrite(tr.s, 1, tr.len, w->f) != tr.len || fflush(w->f) != 0 || fsync(fileno(w->f)) != 0) {
        *err = xasprintf("%s: %s", w->tmp, strerror(errno));
        goto out;
    }
    fclose(w->f);
    w->f = NULL;
    if (rename(w->tmp, w->path) < 0) {
        *err = xasprintf("%s: %s", w->path, strerror(errno));
        goto out;
    }
    rc = 0;
out:
    if (w->f)
        fclose(w->f);
    if (rc < 0)
        unlink(w->tmp);
    sb_free(&tr);
    segw_free(w);
    return rc;
}

void segw_abort(segw_t *w)
{
    if (w->f)
        fclose(w->f);
    unlink(w->tmp);
    segw_free(w);
}

/* ---- reading a segment's index ---- */

static void seg_free(segment_t *g)
{
    free(g->path);
    free(g->node);
    free(g->host);
    free(g->service);
    free(g->source);
    free(g->group);
    free(g->format);
    strv_free(&g->files);
    free(g->blk);
    memset(g, 0, sizeof *g);
}

static int seg_load(const char *path, segment_t *g, char **err)
{
    FILE *f = fopen(path, "rb");
    uint8_t tail[12], hdr[BLK_HDR], *tr = NULL;
    struct stat st;
    uint32_t tl;
    off_t end, off = 0;
    char *s;

    memset(g, 0, sizeof *g);
    if (!f || fstat(fileno(f), &st) < 0) {
        *err = xasprintf("%s: %s", path, strerror(errno));
        if (f)
            fclose(f);
        return -1;
    }
    if (st.st_size < 12 || fseeko(f, st.st_size - 12, SEEK_SET) < 0 || fread(tail, 1, 12, f) != 12 ||
        memcmp(tail + 4, SEG_MAGIC, 8))
        goto bad;
    tl = rd32(tail);
    if ((off_t)tl + 12 > st.st_size)
        goto bad;
    end = st.st_size - 12 - (off_t)tl;
    tr = xmalloc(tl + 1);
    if (fseeko(f, end, SEEK_SET) < 0 || fread(tr, 1, tl, f) != tl)
        goto bad;
    g->path = xstrdup(path);
    g->node = tlv_get_str(tr, tl, 1, 0);
    g->host = tlv_get_str(tr, tl, 2, 0);
    g->service = tlv_get_str(tr, tl, 3, 0);
    g->source = tlv_get_str(tr, tl, 4, 0);
    g->group = tlv_get_str(tr, tl, 5, 0);
    g->index = (int)tlv_get_u32(tr, tl, 6, 0);
    for (int i = 0; (s = tlv_get_str(tr, tl, 7, i)); i++)
        strv_push(&g->files, s);
    g->format = tlv_get_str(tr, tl, 8, 0);
    g->pulled = tlv_num(tr, tl, 9);
    g->since = tlv_num(tr, tl, 10);
    g->until = tlv_num(tr, tl, 11);
    g->records = (uint64_t)tlv_num(tr, tl, 12);
    g->size = st.st_size;
    if (!g->node || !g->host || !g->service || !g->source)
        goto bad;
    if (fseeko(f, 0, SEEK_SET) < 0)
        goto bad;
    while (off < end) {
        segblk_t *b;
        if (fread(hdr, 1, BLK_HDR, f) != BLK_HDR)
            goto bad;
        g->blk = xrealloc(g->blk, sizeof *g->blk * (size_t)(g->nblk + 1));
        b = &g->blk[g->nblk];
        b->off = off;
        b->zlen = rd32(hdr);
        b->rawlen = rd32(hdr + 4);
        b->n = rd32(hdr + 8);
        b->first = rd64(hdr + 12);
        b->last = rd64(hdr + 20);
        if (!b->n || b->first > b->last || off + BLK_HDR + (off_t)b->zlen > end ||
            fseeko(f, (off_t)b->zlen, SEEK_CUR) < 0)
            goto bad;
        /* a block that starts before the one before it ends starts a new run */
        b->run = !g->nblk ? 0 : b->first >= g->blk[g->nblk - 1].last ? g->blk[g->nblk - 1].run : g->blk[g->nblk - 1].run + 1;
        g->nruns = b->run + 1;
        g->nblk++;
        off += BLK_HDR + (off_t)b->zlen;
    }
    free(tr);
    fclose(f);
    return 0;
bad:
    *err = xasprintf("%s: not a whole segment (a pull cut short?)", path);
    free(tr);
    fclose(f);
    seg_free(g);
    return -1;
}

/* ---- sessions ---- */

static char *analyse_dir(const char *store)
{
    return xasprintf("%s/analyse", store);
}

int asession_name_ok(const char *name)
{
    size_t n = strlen(name);
    if (!n || n > 64 || name[0] == '.' || name[0] == '-')
        return 0;
    for (const char *p = name; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' ||
              *p == '_' || *p == '.'))
            return 0;
    return strcmp(name, "current") != 0;
}

char *asession_pick(const char *store, const char *name)
{
    char *p, *s;
    if (name)
        return xstrdup(name);
    p = xasprintf("%s/analyse/current", store);
    s = read_file(p, NULL);
    free(p);
    if (s) {
        trim(s);
        if (asession_name_ok(s))
            return s;
        free(s);
    }
    return xstrdup("default");
}

int asession_set_current(const char *store, const char *name)
{
    char *d = analyse_dir(store), *p = xasprintf("%s/current", d), *line = xasprintf("%s\n", name);
    int rc;
    mkdir(d, 0700);
    rc = write_file_atomic(p, line, strlen(line), 0600);
    free(d);
    free(p);
    free(line);
    return rc;
}

static int seg_cmp(const void *a, const void *b)
{
    return strcmp(((const segment_t *)a)->path, ((const segment_t *)b)->path);
}

static int load(const char *store, const char *name, asession_t *s, char **err)
{
    DIR *d;
    struct dirent *e;
    memset(s, 0, sizeof *s);
    s->name = xstrdup(name);
    s->dir = xasprintf("%s/analyse/%s", store, name);
    d = opendir(s->dir);
    if (!d) {
        *err = errno == ENOENT ? xasprintf("no analysis session %s (cnc analyse list shows them)", name)
                               : xasprintf("%s: %s", s->dir, strerror(errno));
        asession_close(s);
        return -1;
    }
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        char *p, *e2 = NULL;
        segment_t g;
        if (l < 5 || strcmp(e->d_name + l - 4, ".seg"))
            continue; /* also leaves out a pull's .tmp files */
        p = xasprintf("%s/%s", s->dir, e->d_name);
        if (seg_load(p, &g, &e2) == 0) {
            s->seg = xrealloc(s->seg, sizeof *s->seg * (size_t)(s->nseg + 1));
            s->seg[s->nseg++] = g;
        } else {
            fprintf(stderr, "cnc: %s, left out\n", e2);
            free(e2);
        }
        free(p);
    }
    closedir(d);
    if (s->nseg > 1)
        qsort(s->seg, (size_t)s->nseg, sizeof *s->seg, seg_cmp);
    return 0;
}

int asession_open(const char *store, const char *name, int create, asession_t *s, char **err)
{
    char *d, *info;
    if (!asession_name_ok(name)) {
        *err = xasprintf("%s: a session name is letters, digits, - _ and ., up to 64", name);
        return -1;
    }
    d = xasprintf("%s/analyse/%s", store, name);
    info = xasprintf("%s/info", d);
    if (create && access(d, F_OK) < 0) {
        char *top = analyse_dir(store), *line = xasprintf("created %lld\n", (long long)time(NULL));
        mkdir(top, 0700);
        if (mkdir(d, 0700) < 0 && errno != EEXIST) {
            *err = xasprintf("%s: %s", d, strerror(errno));
            free(top);
            free(line);
            free(d);
            free(info);
            return -1;
        }
        write_file_atomic(info, line, strlen(line), 0600);
        free(top);
        free(line);
    }
    utime(info, NULL); /* used now: it is not expired */
    free(d);
    free(info);
    return load(store, name, s, err);
}

void asession_close(asession_t *s)
{
    for (int i = 0; i < s->nseg; i++)
        seg_free(&s->seg[i]);
    free(s->seg);
    free(s->dir);
    free(s->name);
    memset(s, 0, sizeof *s);
}

static int info_cmp(const void *a, const void *b)
{
    return strcmp(((const asession_info_t *)a)->name, ((const asession_info_t *)b)->name);
}

int asession_list(const char *store, asession_info_t **out)
{
    char *top = analyse_dir(store);
    DIR *d = opendir(top);
    struct dirent *e;
    int n = 0;
    *out = NULL;
    if (!d) {
        free(top);
        return 0;
    }
    while ((e = readdir(d))) {
        asession_t s;
        asession_info_t *x;
        struct stat st;
        char *err = NULL, *info, *txt;
        if (!asession_name_ok(e->d_name))
            continue;
        info = xasprintf("%s/%s/info", top, e->d_name);
        if (stat(info, &st) < 0 || load(store, e->d_name, &s, &err) < 0) {
            free(err);
            free(info);
            continue;
        }
        *out = xrealloc(*out, sizeof **out * (size_t)(n + 1));
        x = &(*out)[n++];
        memset(x, 0, sizeof *x);
        x->name = xstrdup(e->d_name);
        x->used = st.st_mtime;
        txt = read_file(info, NULL);
        x->created = txt && !strncmp(txt, "created ", 8) ? (time_t)strtoll(txt + 8, NULL, 10) : st.st_mtime;
        free(txt);
        x->segments = s.nseg;
        for (int i = 0; i < s.nseg; i++) {
            segment_t *g = &s.seg[i];
            x->size += g->size;
            x->records += g->records;
            for (int b = 0; b < g->nblk; b++) {
                if (!x->first || g->blk[b].first < x->first)
                    x->first = g->blk[b].first;
                if (g->blk[b].last > x->last)
                    x->last = g->blk[b].last;
            }
        }
        asession_close(&s);
        free(info);
    }
    closedir(d);
    free(top);
    if (n > 1)
        qsort(*out, (size_t)n, sizeof **out, info_cmp);
    return n;
}

void asession_info_free(asession_info_t *v, int n)
{
    for (int i = 0; i < n; i++)
        free(v[i].name);
    free(v);
}

int asession_drop(const char *store, const char *name, char **err)
{
    char *d;
    if (!asession_name_ok(name)) {
        *err = xasprintf("%s: not a session name", name);
        return -1;
    }
    d = xasprintf("%s/analyse/%s", store, name);
    if (access(d, F_OK) < 0) {
        *err = xasprintf("no analysis session %s", name);
        free(d);
        return -1;
    }
    rmtree(d);
    free(d);
    {
        char *cur = asession_pick(store, NULL);
        if (!strcmp(cur, name)) { /* the next one is "default" again */
            char *p = xasprintf("%s/analyse/current", store);
            unlink(p);
            free(p);
        }
        free(cur);
    }
    return 0;
}

int asession_expire(const char *store, int days)
{
    char *top = analyse_dir(store);
    DIR *d = opendir(top);
    struct dirent *e;
    int n = 0;
    time_t now = time(NULL);
    if (!d) {
        free(top);
        return 0;
    }
    while ((e = readdir(d))) {
        struct stat st;
        char *info;
        if (!asession_name_ok(e->d_name))
            continue;
        info = xasprintf("%s/%s/info", top, e->d_name);
        if (stat(info, &st) == 0 && now - st.st_mtime > (time_t)days * 86400) {
            char *dir = xasprintf("%s/%s", top, e->d_name);
            rmtree(dir);
            free(dir);
            n++;
        }
        free(info);
    }
    closedir(d);
    free(top);
    return n;
}

typedef struct {
    int seg, blk;
    int64_t last;
} blkref_t;

static int blkref_cmp(const void *a, const void *b)
{
    const blkref_t *x = a, *y = b;
    return x->last != y->last ? (x->last < y->last ? -1 : 1) : 0;
}

/* a segment without the blocks marked in drop, written anew */
static int seg_rewrite(segment_t *g, const unsigned char *drop, char **err)
{
    char *tmp = xasprintf("%s.tmp%ld", g->path, (long)getpid());
    FILE *in = fopen(g->path, "rb"), *out = NULL;
    sb_t tr = {0};
    uint64_t records = 0;
    int kept = 0, rc = -1;
    char *buf = NULL;

    if (!in) {
        *err = xasprintf("%s: %s", g->path, strerror(errno));
        goto out;
    }
    for (int b = 0; b < g->nblk; b++)
        kept += !drop[b];
    if (!kept) {
        fclose(in);
        in = NULL;
        rc = unlink(g->path) < 0 ? -1 : 0;
        if (rc < 0)
            *err = xasprintf("%s: %s", g->path, strerror(errno));
        goto out;
    }
    {
        int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        out = fd >= 0 ? fdopen(fd, "wb") : NULL;
        if (fd >= 0 && !out)
            close(fd);
    }
    if (!out) {
        *err = xasprintf("%s: %s", tmp, strerror(errno));
        goto out;
    }
    for (int b = 0; b < g->nblk; b++) {
        size_t len = BLK_HDR + g->blk[b].zlen;
        if (drop[b])
            continue;
        buf = xrealloc(buf, len);
        if (fseeko(in, g->blk[b].off, SEEK_SET) < 0 || fread(buf, 1, len, in) != len || fwrite(buf, 1, len, out) != len) {
            *err = xasprintf("%s: cannot copy a block", g->path);
            goto out;
        }
        records += g->blk[b].n;
    }
    write_trailer(&tr, g->node, g->host, g->service, g->source, g->group, g->index, &g->files, g->format, g->pulled,
                  g->since, g->until, records);
    if (fwrite(tr.s, 1, tr.len, out) != tr.len || fflush(out) != 0 || fsync(fileno(out)) != 0 ||
        rename(tmp, g->path) < 0) {
        *err = xasprintf("%s: %s", g->path, strerror(errno));
        goto out;
    }
    rc = 0;
out:
    if (in)
        fclose(in);
    if (out)
        fclose(out);
    if (rc < 0)
        unlink(tmp);
    free(buf);
    free(tmp);
    sb_free(&tr);
    return rc;
}

long asession_trim(asession_t *s, uint64_t max, char **err)
{
    uint64_t total = 0;
    blkref_t *refs = NULL;
    int nref = 0;
    long dropped = 0;
    unsigned char **drop;

    for (int i = 0; i < s->nseg; i++)
        total += (uint64_t)s->seg[i].size;
    if (total <= max)
        return 0;
    for (int i = 0; i < s->nseg; i++)
        for (int b = 0; b < s->seg[i].nblk; b++) {
            refs = xrealloc(refs, sizeof *refs * (size_t)(nref + 1));
            refs[nref++] = (blkref_t){i, b, s->seg[i].blk[b].last};
        }
    qsort(refs, (size_t)nref, sizeof *refs, blkref_cmp);
    drop = xcalloc((size_t)s->nseg + 1, sizeof *drop);
    for (int i = 0; i < s->nseg; i++)
        drop[i] = xcalloc((size_t)s->seg[i].nblk + 1, 1);
    for (int r = 0; r < nref && total > max; r++) {
        segment_t *g = &s->seg[refs[r].seg];
        drop[refs[r].seg][refs[r].blk] = 1;
        total -= BLK_HDR + g->blk[refs[r].blk].zlen;
        dropped++;
    }
    for (int i = 0; i < s->nseg && dropped >= 0; i++) {
        int any = 0;
        for (int b = 0; b < s->seg[i].nblk; b++)
            any |= drop[i][b];
        if (any && seg_rewrite(&s->seg[i], drop[i], err) < 0)
            dropped = -1;
    }
    for (int i = 0; i < s->nseg; i++)
        free(drop[i]);
    free(drop);
    free(refs);
    if (dropped > 0) { /* read it again as it is now */
        char *store = xstrndup(s->dir, strlen(s->dir) - strlen(s->name) - strlen("/analyse/")),
             *name = xstrdup(s->name), *e = NULL;
        asession_close(s);
        if (load(store, name, s, &e) < 0) {
            *err = e;
            dropped = -1;
        }
        free(store);
        free(name);
    }
    return dropped;
}

/* ---- the merge ---- */

typedef struct {
    int seg, run;
    int b, bend;      /* the run's blocks: [b, bend) of the segment, b the next to read */
    uint32_t rank;
    /* the decoded block */
    char *raw, *texts;
    int64_t *ms;
    uint64_t *seq, *off;
    uint8_t *lvl;
    int32_t *file;
    uint32_t *len;
    size_t *at;
    uint32_t n, pos, cap;
    int live; /* has a record at pos */
} cur_t;

struct amerge {
    asession_t *s;
    aquery_t q;
    FILE **f;
    cur_t *c;
    int nc;
    int *heap, nh;
};

typedef struct {
    const char *host, *service, *node, *source;
    int seg;
} rk_t;

static int rk_cmp(const void *a, const void *b)
{
    const rk_t *x = a, *y = b;
    int c = strcmp(x->host, y->host);
    if (!c)
        c = strcmp(x->service, y->service);
    if (!c)
        c = strcmp(x->node, y->node);
    if (!c)
        c = strcmp(x->source, y->source);
    return c;
}

static int block_wanted(const aquery_t *q, const segblk_t *b)
{
    return !((q->since && b->last < q->since) || (q->until && b->first > q->until));
}

static int decode(amerge_t *m, cur_t *c, char **err)
{
    segment_t *g = &m->s->seg[c->seg];
    segblk_t *b = &g->blk[c->b];
    uint8_t *z = xmalloc(b->zlen + 1);
    const uint8_t *p, *end;
    size_t rl, tl = 0;
    char *raw;
    int64_t ms = b->first;
    uint64_t seq = 0, off = 0;

    if (!m->f[c->seg] && !(m->f[c->seg] = fopen(g->path, "rb"))) {
        *err = xasprintf("%s: %s", g->path, strerror(errno));
        free(z);
        return -1;
    }
    if (fseeko(m->f[c->seg], b->off + BLK_HDR, SEEK_SET) < 0 || fread(z, 1, b->zlen, m->f[c->seg]) != b->zlen) {
        *err = xasprintf("%s: cannot read a block", g->path);
        free(z);
        return -1;
    }
    if (inflate_raw(z, b->zlen, b->rawlen, &raw, &rl, err) < 0) {
        free(z);
        return -1;
    }
    free(z);
    if (b->n > c->cap) {
        c->cap = b->n;
        c->ms = xrealloc(c->ms, sizeof *c->ms * c->cap);
        c->seq = xrealloc(c->seq, sizeof *c->seq * c->cap);
        c->off = xrealloc(c->off, sizeof *c->off * c->cap);
        c->lvl = xrealloc(c->lvl, c->cap);
        c->file = xrealloc(c->file, sizeof *c->file * c->cap);
        c->len = xrealloc(c->len, sizeof *c->len * c->cap);
        c->at = xrealloc(c->at, sizeof *c->at * c->cap);
    }
    p = (const uint8_t *)raw;
    end = p + rl;
    for (uint32_t i = 0; i < b->n; i++) {
        int64_t d;
        if (get_zz(&p, end, &d) < 0)
            goto bad;
        ms += d;
        c->ms[i] = ms;
    }
    for (uint32_t i = 0; i < b->n; i++) {
        int64_t d;
        if (get_zz(&p, end, &d) < 0)
            goto bad;
        seq += (uint64_t)d;
        c->seq[i] = seq;
    }
    if ((size_t)(end - p) < b->n)
        goto bad;
    memcpy(c->lvl, p, b->n);
    p += b->n;
    for (uint32_t i = 0; i < b->n; i++) {
        uint64_t v;
        if (get_varint(&p, end, &v) < 0)
            goto bad;
        c->file[i] = (int32_t)v - 1;
    }
    for (uint32_t i = 0; i < b->n; i++) {
        int64_t d;
        if (get_zz(&p, end, &d) < 0)
            goto bad;
        off += (uint64_t)d;
        c->off[i] = off;
    }
    for (uint32_t i = 0; i < b->n; i++) {
        uint64_t v;
        if (get_varint(&p, end, &v) < 0 || v > rl)
            goto bad;
        c->len[i] = (uint32_t)v;
        tl += v + 1;
    }
    if (tl - b->n != (size_t)(end - p))
        goto bad;
    /* each text NUL-terminated, for the regex */
    free(c->texts);
    c->texts = xmalloc(tl + 1);
    tl = 0;
    for (uint32_t i = 0; i < b->n; i++) {
        memcpy(c->texts + tl, p, c->len[i]);
        c->texts[tl + c->len[i]] = 0;
        c->at[i] = tl;
        p += c->len[i];
        tl += c->len[i] + 1;
    }
    free(raw);
    c->n = b->n;
    c->pos = 0;
    return 0;
bad:
    free(raw);
    *err = xasprintf("%s: a damaged block", g->path);
    return -1;
}

/* moves c to its next record that the query wants; 0 with c->live set or not, -1 on error */
static int advance(amerge_t *m, cur_t *c, int first, char **err)
{
    segment_t *g = &m->s->seg[c->seg];
    if (!first)
        c->pos++;
    for (;;) {
        while (c->pos < c->n) {
            uint32_t i = c->pos;
            if (m->q.until && c->ms[i] > m->q.until) { /* sorted: nothing later in this run */
                c->live = 0;
                return 0;
            }
            if ((!m->q.since || c->ms[i] >= m->q.since) && (!m->q.min_level || c->lvl[i] >= m->q.min_level) &&
                (!m->q.grep || regexec(m->q.grep, c->texts + c->at[i], 0, NULL, 0) == 0)) {
                c->live = 1;
                return 0;
            }
            c->pos++;
        }
        while (c->b < c->bend && !block_wanted(&m->q, &g->blk[c->b]))
            c->b++;
        if (c->b >= c->bend) {
            c->live = 0;
            return 0;
        }
        if (decode(m, c, err) < 0)
            return -1;
        c->b++;
    }
}

static int cur_less(const amerge_t *m, int a, int b)
{
    const cur_t *x = &m->c[a], *y = &m->c[b];
    int64_t xm = x->ms[x->pos], ym = y->ms[y->pos];
    if (xm != ym)
        return xm < ym;
    if (x->rank != y->rank)
        return x->rank < y->rank;
    if (x->seq[x->pos] != y->seq[y->pos])
        return x->seq[x->pos] < y->seq[y->pos];
    return a < b;
}

static void sift_down(amerge_t *m, int i)
{
    for (;;) {
        int l = 2 * i + 1, r = l + 1, s = i, t;
        if (l < m->nh && cur_less(m, m->heap[l], m->heap[s]))
            s = l;
        if (r < m->nh && cur_less(m, m->heap[r], m->heap[s]))
            s = r;
        if (s == i)
            return;
        t = m->heap[i];
        m->heap[i] = m->heap[s];
        m->heap[s] = t;
        i = s;
    }
}

amerge_t *amerge_open(asession_t *s, const aquery_t *q, char **err)
{
    amerge_t *m = xcalloc(1, sizeof *m);
    rk_t *rk = xcalloc((size_t)s->nseg + 1, sizeof *rk);
    uint32_t *rank = xcalloc((size_t)s->nseg + 1, sizeof *rank);

    m->s = s;
    m->q = *q;
    m->f = xcalloc((size_t)s->nseg + 1, sizeof *m->f);
    for (int i = 0; i < s->nseg; i++)
        rk[i] = (rk_t){s->seg[i].host, s->seg[i].service, s->seg[i].node, s->seg[i].source, i};
    qsort(rk, (size_t)s->nseg, sizeof *rk, rk_cmp);
    for (int i = 0; i < s->nseg; i++)
        rank[rk[i].seg] = (uint32_t)i;
    free(rk);
    for (int i = 0; i < s->nseg; i++) {
        segment_t *g = &s->seg[i];
        if (q->pick && !q->pick[i])
            continue;
        for (int b = 0; b < g->nblk;) {
            int e = b;
            cur_t *c;
            while (e < g->nblk && g->blk[e].run == g->blk[b].run)
                e++;
            m->c = xrealloc(m->c, sizeof *m->c * (size_t)(m->nc + 1));
            c = &m->c[m->nc++];
            memset(c, 0, sizeof *c);
            c->seg = i;
            c->run = g->blk[b].run;
            c->b = b;
            c->bend = e;
            c->rank = rank[i];
            b = e;
        }
    }
    free(rank);
    m->heap = xcalloc((size_t)m->nc + 1, sizeof *m->heap);
    for (int i = 0; i < m->nc; i++) {
        if (advance(m, &m->c[i], 1, err) < 0) {
            amerge_close(m);
            return NULL;
        }
        if (m->c[i].live)
            m->heap[m->nh++] = i;
    }
    for (int i = m->nh / 2 - 1; i >= 0; i--)
        sift_down(m, i);
    return m;
}

int amerge_next(amerge_t *m, int *seg, logrec_t *r, char **err)
{
    /* the top was handed out last time: move it on first */
    if (m->nh && m->c[m->heap[0]].live == 2) {
        cur_t *c = &m->c[m->heap[0]];
        if (advance(m, c, 0, err) < 0)
            return -1;
        if (!c->live)
            m->heap[0] = m->heap[--m->nh];
        if (m->nh)
            sift_down(m, 0);
    }
    if (!m->nh)
        return 0;
    {
        cur_t *c = &m->c[m->heap[0]];
        uint32_t i = c->pos;
        memset(r, 0, sizeof *r);
        r->ms = c->ms[i];
        r->level = c->lvl[i];
        r->text = c->texts + c->at[i];
        r->len = c->len[i];
        r->file = c->file[i];
        r->offset = c->off[i];
        r->seq = c->seq[i];
        *seg = c->seg;
        c->live = 2;
    }
    return 1;
}

void amerge_close(amerge_t *m)
{
    if (!m)
        return;
    for (int i = 0; i < m->nc; i++) {
        cur_t *c = &m->c[i];
        free(c->texts);
        free(c->ms);
        free(c->seq);
        free(c->off);
        free(c->lvl);
        free(c->file);
        free(c->len);
        free(c->at);
        free(c->raw);
    }
    for (int i = 0; i < m->s->nseg; i++)
        if (m->f[i])
            fclose(m->f[i]);
    free(m->f);
    free(m->c);
    free(m->heap);
    free(m);
}
