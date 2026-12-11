/* logread.c - a log source's files in rotation order, read as records */
#include "logread.h"
#include "gz.h"
#include "util.h"

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- finding the files ---- */

typedef struct {
    logfile_t f;
    int kind;  /* 0 dated (name-YYYYMMDD), 1 numbered (name.N), 2 the live file */
    long n;    /* N, for numbered */
    char *key; /* the date digits, for dated */
} cand_t;

static int cand_cmp(const void *a, const void *b)
{
    const cand_t *x = a, *y = b;
    if (x->kind == 2 || y->kind == 2)
        return x->kind == 2 ? (y->kind == 2 ? 0 : 1) : -1;
    if (x->kind != y->kind) /* both kinds in one directory: by age */
        return x->f.mtime < y->f.mtime ? -1 : x->f.mtime > y->f.mtime;
    if (x->kind == 1)
        return x->n > y->n ? -1 : x->n < y->n; /* .3 before .2 before .1 */
    return strcmp(x->key, y->key);
}

static int mtime_cmp(const void *a, const void *b)
{
    const cand_t *x = a, *y = b;
    if (x->f.mtime != y->f.mtime)
        return x->f.mtime < y->f.mtime ? -1 : 1;
    return strcmp(x->f.path, y->f.path);
}

static int stat_into(const char *path, logfile_t *f)
{
    struct stat st;
    if (stat(path, &st) < 0 || !S_ISREG(st.st_mode))
        return -1;
    memset(f, 0, sizeof *f);
    f->path = xstrdup(path);
    f->size = st.st_size;
    f->mtime = st.st_mtime;
    f->dev = st.st_dev;
    f->ino = st.st_ino;
    f->gz = gz_is(path);
    return 0;
}

/* the part after the base name: "", ".3", ".3.gz", "-20261210", "-20261210.gz" */
static int rotated_suffix(const char *rest, int *kind, long *n, char **key)
{
    size_t len = strlen(rest), digits = 0;
    if (len > 3 && !strcmp(rest + len - 3, ".gz"))
        len -= 3;
    if (len < 2 || (rest[0] != '.' && rest[0] != '-'))
        return 0;
    for (size_t i = 1; i < len; i++) {
        if (!isdigit((unsigned char)rest[i]))
            return 0;
        digits++;
    }
    if (rest[0] == '.' && digits <= 4) {
        *kind = 1;
        *n = strtol(rest + 1, NULL, 10);
        return 1;
    }
    if (digits >= 8) { /* logrotate dateext: -YYYYMMDD, -YYYYMMDDHH, or .YYYYMMDD */
        *kind = 0;
        *key = xstrndup(rest + 1, digits);
        return 1;
    }
    return 0;
}

int logfiles_find(const char *pattern, logfile_t **out, char **err)
{
    cand_t *c = NULL;
    int n = 0;

    *out = NULL;
    if (strpbrk(pattern, "*?[")) {
        glob_t g;
        int rc = glob(pattern, 0, NULL, &g);
        if (rc != 0 && rc != GLOB_NOMATCH) {
            *err = xasprintf("%s: cannot list the files", pattern);
            return -1;
        }
        for (size_t i = 0; rc == 0 && i < g.gl_pathc; i++) {
            c = xrealloc(c, sizeof(cand_t) * (size_t)(n + 1));
            memset(&c[n], 0, sizeof c[n]);
            if (stat_into(g.gl_pathv[i], &c[n].f) == 0)
                n++;
        }
        if (rc == 0)
            globfree(&g);
        if (n)
            qsort(c, (size_t)n, sizeof *c, mtime_cmp);
    } else {
        const char *slash = strrchr(pattern, '/');
        char *dir = slash ? xstrndup(pattern, slash == pattern ? 1 : (size_t)(slash - pattern)) : xstrdup(".");
        const char *base = slash ? slash + 1 : pattern;
        size_t bl = strlen(base);
        DIR *d = opendir(dir);
        struct dirent *e;
        if (!d) {
            if (errno == ENOENT) { /* no directory: no files yet, as with no file */
                free(dir);
                return 0;
            }
            *err = xasprintf("%s: %s", dir, strerror(errno));
            free(dir);
            return -1;
        }
        while ((e = readdir(d))) {
            int kind = 2;
            long num = 0;
            char *key = NULL, *path;
            if (strncmp(e->d_name, base, bl))
                continue;
            if (e->d_name[bl] && !rotated_suffix(e->d_name + bl, &kind, &num, &key))
                continue;
            path = xasprintf("%s/%s", dir, e->d_name);
            c = xrealloc(c, sizeof(cand_t) * (size_t)(n + 1));
            memset(&c[n], 0, sizeof c[n]);
            if (stat_into(path, &c[n].f) == 0) {
                c[n].kind = kind;
                c[n].n = num;
                c[n].key = key;
                n++;
            } else {
                free(key);
            }
            free(path);
        }
        closedir(d);
        free(dir);
        if (n)
            qsort(c, (size_t)n, sizeof *c, cand_cmp);
    }
    if (n)
        *out = xcalloc((size_t)n, sizeof(logfile_t));
    for (int i = 0; i < n; i++) {
        (*out)[i] = c[i].f;
        free(c[i].key);
    }
    free(c);
    return n;
}

void logfiles_free(logfile_t *f, int n)
{
    for (int i = 0; i < n; i++)
        free(f[i].path);
    free(f);
}

/* ---- bytes to lines to records ---- */

typedef struct {
    logparser_t *p;
    const logquery_t *q;
    regex_t grep;
    int has_grep;
    logrec_fn fn;
    void *ctx;
    /* the line being read */
    sb_t line;
    uint64_t off, line_off;
    /* the record being built */
    sb_t rec;
    int have, has_ts, level;
    int64_t ms, last_ms;
    uint64_t rec_off, seq;
    int file;
    long passed;
    int stop;
    /* first-timestamp and sampling modes */
    int first_only, sample;
    int64_t first;
    strv_t lines;
    long seen;
} reader_t;

static void emit(reader_t *r)
{
    logrec_t out;
    int pass = 1;
    if (!r->have)
        return;
    r->have = 0;
    if (!r->has_ts)
        r->ms = r->last_ms;
    out.ms = r->ms;
    out.level = r->level;
    out.text = r->rec.s ? r->rec.s : "";
    out.len = r->rec.len;
    out.file = r->file;
    out.offset = r->rec_off;
    out.seq = r->seq++;
    out.cursor = NULL;
    if (r->q->since && out.ms < r->q->since)
        pass = 0;
    if (r->q->until && out.ms > r->q->until) {
        pass = 0;
        if (out.ms > r->q->until + 300000) /* well past the end, even for lines a little out of order */
            r->stop = 1;
    }
    if (pass && r->q->min_level && out.level < r->q->min_level)
        pass = 0;
    if (pass && r->has_grep) {
        sb_addc(&r->rec, 0); /* regexec wants a string */
        r->rec.len--;
        pass = regexec(&r->grep, r->rec.s, 0, NULL, 0) == 0;
    }
    if (pass) {
        r->passed++;
        if (r->fn(r->ctx, &out))
            r->stop = 1;
    }
    r->rec.len = 0;
}

static void on_line(reader_t *r, char *s, size_t len)
{
    int64_t ms;
    int ts;
    if (len && s[len - 1] == '\r')
        len--;
    r->seen++;
    if (r->sample) {
        if (len)
            strv_push(&r->lines, xstrndup(s, len));
        if (r->lines.n >= 200)
            r->stop = 1;
        return;
    }
    ts = log_time(r->p, s, len, &ms);
    if (r->first_only) {
        if (ts) {
            r->first = ms;
            r->stop = 1;
        } else if (r->seen > 1000) {
            r->stop = 1;
        }
        return;
    }
    if (ts) {
        if (r->have && !r->has_ts && !r->last_ms) {
            r->ms = ms; /* lines before the first timestamp take it */
            r->has_ts = 1;
        }
        emit(r);
        r->have = 1;
        r->has_ts = 1;
        r->ms = r->last_ms = ms;
        r->level = log_level(r->p, s, len);
        r->rec_off = r->line_off;
        sb_addn(&r->rec, s, len < LOG_RECORD_MAX ? len : LOG_RECORD_MAX);
    } else if (r->have) {
        if (r->rec.len + 1 + len <= LOG_RECORD_MAX) {
            sb_addc(&r->rec, '\n');
            sb_addn(&r->rec, s, len);
        }
    } else {
        r->have = 1;
        r->has_ts = 0;
        r->level = log_level(r->p, s, len);
        r->rec_off = r->line_off;
        sb_addn(&r->rec, s, len < LOG_RECORD_MAX ? len : LOG_RECORD_MAX);
    }
}

static int feed(void *ctx, const char *p, size_t n)
{
    reader_t *r = ctx;
    while (n && !r->stop) {
        const char *nl = memchr(p, '\n', n);
        size_t take = nl ? (size_t)(nl - p) : n;
        if (r->line.len < LOG_RECORD_MAX)
            sb_addn(&r->line, p, take);
        r->off += take;
        p += take;
        n -= take;
        if (nl) {
            on_line(r, r->line.s ? r->line.s : (char *)"", r->line.len);
            r->line.len = 0;
            r->off++;
            r->line_off = r->off;
            p++;
            n--;
        }
    }
    return r->stop;
}

/* the whole file through the reader, plain or gzip */
static int read_file_into(reader_t *r, const logfile_t *f, char **err)
{
    FILE *fp = fopen(f->path, "rb");
    int rc = 0;
    if (!fp) {
        *err = xasprintf("%s: %s", f->path, strerror(errno));
        return -1;
    }
    r->off = r->line_off = 0;
    r->line.len = 0;
    r->p->year_ref = f->mtime;
    if (f->gz) {
        char *e = NULL;
        if (gz_read(fp, feed, r, &e) < 0) {
            *err = xasprintf("%s: %s", f->path, e);
            free(e);
            rc = -1;
        }
    } else {
        char *buf = xmalloc(65536);
        size_t n;
        while (!r->stop && (n = fread(buf, 1, 65536, fp)) > 0)
            feed(r, buf, n);
        free(buf);
    }
    if (!r->stop && r->line.len) /* a last line with no newline yet */
        on_line(r, r->line.s, r->line.len);
    r->line.len = 0;
    fclose(fp);
    return rc;
}

static void reader_init(reader_t *r, logparser_t *p, const logquery_t *q)
{
    memset(r, 0, sizeof *r);
    r->p = p;
    r->q = q;
}

static void reader_free(reader_t *r)
{
    if (r->has_grep)
        regfree(&r->grep);
    sb_free(&r->line);
    sb_free(&r->rec);
    strv_free(&r->lines);
}

/* the format from up to 200 lines of the newest file that has any */
static logfmt_t detect(const logfile_t *f, int n)
{
    static const logquery_t none;
    logparser_t p;
    char *err = NULL;
    logfmt_t fmt = LF_ISO;
    logparser_init(&p, "auto", "UTC", &err);
    for (int i = n - 1; i >= 0; i--) {
        reader_t r;
        reader_init(&r, &p, &none);
        r.sample = 1;
        read_file_into(&r, &f[i], &err);
        free(err);
        err = NULL;
        if (r.lines.n) {
            fmt = logfmt_detect((const char *const *)r.lines.v, r.lines.n);
            reader_free(&r);
            break;
        }
        reader_free(&r);
    }
    logparser_free(&p);
    return fmt;
}

static int setup(const char *source, const char *format, const char *tz, logfile_t **files, int *nfiles,
                 logparser_t *p, logfmt_t *fmt_out, char **err)
{
    int n = logfiles_find(source, files, err);
    if (n < 0)
        return -1;
    *nfiles = n;
    if (logparser_init(p, format, tz, err) < 0) {
        logfiles_free(*files, n);
        return -1;
    }
    if (p->fmt == LF_AUTO) {
        p->fmt = detect(*files, n);
        p->http_level = p->fmt == LF_CLF; /* an access log: the level from the status */
    }
    if (fmt_out)
        *fmt_out = p->fmt;
    /* each file's first timestamp, to skip what lies outside a range */
    for (int i = 0; i < n; i++) {
        static const logquery_t none;
        reader_t r;
        char *e = NULL;
        reader_init(&r, p, &none);
        r.first_only = 1;
        if (read_file_into(&r, &(*files)[i], &e) == 0)
            (*files)[i].first_ms = r.first;
        free(e);
        reader_free(&r);
    }
    return 0;
}

int log_files(const char *source, const char *format, const char *tz, logfile_t **out, logfmt_t *fmt_out,
              char **err)
{
    logparser_t p;
    int n;
    if (!strncmp(source, "journal:", 8)) {
        *err = xstrdup("a journal source has no files");
        return -1;
    }
    if (setup(source, format, tz, out, &n, &p, fmt_out, err) < 0)
        return -1;
    logparser_free(&p);
    return n;
}

/* ---- the systemd journal, through libsystemd loaded at run time ---- */

typedef struct {
    void *lib;
    int (*open)(void **, int);
    int (*add_match)(void *, const void *, size_t);
    int (*seek_realtime)(void *, uint64_t);
    int (*seek_head)(void *);
    int (*next)(void *);
    int (*get_realtime)(void *, uint64_t *);
    int (*get_data)(void *, const char *, const void **, size_t *);
    int (*get_cursor)(void *, char **);
    void (*close)(void *);
} sdj_t;

static int sdj_load(sdj_t *s, char **err)
{
    memset(s, 0, sizeof *s);
    const char *name = getenv("CNCD_LIBSYSTEMD"); /* tests, or a library in another place */
    s->lib = dlopen(name && *name ? name : "libsystemd.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!s->lib) {
        *err = xstrdup("journal sources need libsystemd.so.0, which this node does not have");
        return -1;
    }
#define SYM(field, name)                                                                                          \
    do {                                                                                                          \
        *(void **)&s->field = dlsym(s->lib, name);                                                                \
        if (!s->field) {                                                                                          \
            *err = xasprintf("libsystemd.so.0 has no %s", name);                                                  \
            dlclose(s->lib);                                                                                      \
            return -1;                                                                                            \
        }                                                                                                         \
    } while (0)
    SYM(open, "sd_journal_open");
    SYM(add_match, "sd_journal_add_match");
    SYM(seek_realtime, "sd_journal_seek_realtime_usec");
    SYM(seek_head, "sd_journal_seek_head");
    SYM(next, "sd_journal_next");
    SYM(get_realtime, "sd_journal_get_realtime_usec");
    SYM(get_data, "sd_journal_get_data");
    SYM(get_cursor, "sd_journal_get_cursor");
    SYM(close, "sd_journal_close");
#undef SYM
    return 0;
}

/* FIELD=value -> value */
static int sdj_field(sdj_t *s, void *j, const char *field, const char **v, size_t *n)
{
    const void *d;
    size_t len, fl = strlen(field);
    if (s->get_data(j, field, &d, &len) < 0 || len <= fl)
        return -1;
    *v = (const char *)d + fl + 1;
    *n = len - fl - 1;
    return 0;
}

/* one entry of the journal at its cursor: 1 if fn stopped, 2 past until, 0 otherwise */
static int journal_entry(sdj_t *s, void *j, const logquery_t *q, const regex_t *re, uint64_t *seq, logrec_fn fn,
                         void *ctx, long *passed)
{
    uint64_t usec;
    const char *msg, *pri;
    size_t ml, pl;
    logrec_t r;
    char *cursor = NULL, *text;
    int rc;
    if (s->get_realtime(j, &usec) < 0)
        return 0;
    if (q->until && (int64_t)(usec / 1000) > q->until)
        return 2;
    if (sdj_field(s, j, "MESSAGE", &msg, &ml) < 0) {
        msg = "";
        ml = 0;
    }
    memset(&r, 0, sizeof r);
    r.ms = (int64_t)(usec / 1000);
    r.level = LL_NONE;
    if (sdj_field(s, j, "PRIORITY", &pri, &pl) == 0 && pl == 1 && isdigit((unsigned char)*pri)) {
        static const int lv[8] = {LL_CRIT, LL_CRIT, LL_CRIT, LL_ERROR, LL_WARN, LL_NOTICE, LL_INFO, LL_DEBUG};
        r.level = lv[*pri - '0' > 7 ? 7 : *pri - '0'];
    }
    r.seq = (*seq)++;
    r.file = -1;
    if (q->since && r.ms < q->since)
        return 0;
    if (q->min_level && r.level < q->min_level)
        return 0;
    text = xstrndup(msg, ml < LOG_RECORD_MAX ? ml : LOG_RECORD_MAX);
    if (re && regexec(re, text, 0, NULL, 0) != 0) {
        free(text);
        return 0;
    }
    s->get_cursor(j, &cursor);
    r.text = text;
    r.len = strlen(text);
    r.cursor = cursor;
    (*passed)++;
    rc = fn(ctx, &r);
    free(cursor); /* malloc'd by libsystemd */
    free(text);
    return rc ? 1 : 0;
}

static int journal_open(sdj_t *s, void **j, const char *unit, const logquery_t *q, char **err)
{
    char *match;
    int rc;
    if (sdj_load(s, err) < 0)
        return -1;
    if ((rc = s->open(j, 1 /* SD_JOURNAL_LOCAL_ONLY */)) < 0) {
        *err = xasprintf("cannot open the journal: %s", strerror(-rc));
        dlclose(s->lib);
        return -1;
    }
    match = strchr(unit, '.') ? xasprintf("_SYSTEMD_UNIT=%s", unit) : xasprintf("_SYSTEMD_UNIT=%s.service", unit);
    s->add_match(*j, match, strlen(match));
    free(match);
    if (q->since)
        s->seek_realtime(*j, (uint64_t)q->since * 1000);
    else
        s->seek_head(*j);
    return 0;
}

static long scan_journal(const char *unit, const logquery_t *q, logrec_fn fn, void *ctx, char **err)
{
    sdj_t s;
    void *j = NULL;
    long passed = 0;
    uint64_t seq = 0;
    regex_t re;
    int has_re = 0;

    if (journal_open(&s, &j, unit, q, err) < 0)
        return -1;
    if (q->grep && regcomp(&re, q->grep, REG_EXTENDED | REG_NOSUB) == 0)
        has_re = 1;
    while (s.next(j) > 0)
        if (journal_entry(&s, j, q, has_re ? &re : NULL, &seq, fn, ctx, &passed))
            break;
    if (has_re)
        regfree(&re);
    s.close(j);
    dlclose(s.lib);
    return passed;
}

long log_scan(const char *source, const logquery_t *q, logrec_fn fn, void *ctx, logfmt_t *fmt_out, char **err)
{
    logfile_t *files;
    int n;
    logparser_t p;
    reader_t r;
    long passed;

    if (!strncmp(source, "journal:", 8)) {
        if (fmt_out)
            *fmt_out = LF_AUTO;
        return scan_journal(source + 8, q, fn, ctx, err);
    }
    if (setup(source, q->format, q->tz, &files, &n, &p, fmt_out, err) < 0)
        return -1;
    reader_init(&r, &p, q);
    r.fn = fn;
    r.ctx = ctx;
    if (q->grep) {
        int rc = regcomp(&r.grep, q->grep, REG_EXTENDED | REG_NOSUB);
        if (rc) {
            char buf[128];
            regerror(rc, &r.grep, buf, sizeof buf);
            *err = xasprintf("--grep %s: %s", q->grep, buf);
            logfiles_free(files, n);
            logparser_free(&p);
            return -1;
        }
        r.has_grep = 1;
    }
    for (int i = 0; i < n && !r.stop; i++) {
        char *e = NULL;
        /* all of it before the range: the next file starts at or before since */
        if (q->since && i + 1 < n && files[i + 1].first_ms && files[i + 1].first_ms <= q->since)
            continue;
        if (q->until && files[i].first_ms > q->until)
            break;
        r.file = i;
        if (read_file_into(&r, &files[i], &e) < 0) {
            *err = e;
            reader_free(&r);
            logfiles_free(files, n);
            logparser_free(&p);
            return -1;
        }
        if (!r.stop)
            emit(&r); /* a record does not run on into the next file */
    }
    passed = r.passed;
    reader_free(&r);
    logfiles_free(files, n);
    logparser_free(&p);
    return passed;
}

/* ---- following a source as it is written ---- */

struct logtail {
    int journal;
    /* files */
    logparser_t p;
    reader_t r;
    logquery_t q;
    char *path;          /* the live file, or the pattern */
    int glob, fd, ifd, idle, live;
    char *cur;           /* the file read now (the newest, for a pattern) */
    dev_t dev;
    ino_t ino;
    off_t pos;
    /* journal */
    sdj_t s;
    void *j;
    uint64_t seq;
    regex_t re;
    int has_re;
    logrec_fn fn;
    void *ctx;
    long passed;
};

/* the file to follow: the live one, or a pattern's newest */
static char *tail_target(logtail_t *t)
{
    logfile_t *f;
    char *e = NULL, *r;
    int n;
    if (!t->glob)
        return xstrdup(t->path);
    n = logfiles_find(t->path, &f, &e);
    free(e);
    if (n <= 0)
        return NULL;
    r = xstrdup(f[n - 1].path);
    logfiles_free(f, n);
    return r;
}

static int tail_open_file(logtail_t *t, const char *path, off_t at)
{
    struct stat st;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || gz_is(path)) {
        close(fd);
        return -1;
    }
    if (at > st.st_size)
        at = 0;
    lseek(fd, at, SEEK_SET);
    t->fd = fd;
    t->dev = st.st_dev;
    t->ino = st.st_ino;
    t->pos = at;
    free(t->cur);
    t->cur = xstrdup(path);
    t->r.off = t->r.line_off = (uint64_t)at;
    t->r.line.len = 0;
    t->r.p->year_ref = st.st_mtime;
    return 0;
}

/* to the end of the open file; 1 if anything came */
static int tail_drain(logtail_t *t)
{
    char buf[65536];
    ssize_t n;
    int got = 0;
    while (!t->r.stop && (n = read(t->fd, buf, sizeof buf)) > 0) {
        feed(&t->r, buf, (size_t)n);
        t->pos += n;
        got = 1;
    }
    return got;
}

/* the open file is done with: its last line, even without a newline, then the record */
static void tail_finish(logtail_t *t)
{
    if (t->r.line.len)
        on_line(&t->r, t->r.line.s, t->r.line.len);
    t->r.line.len = 0;
    emit(&t->r);
    close(t->fd);
    t->fd = -1;
}

logtail_t *logtail_open(const char *source, const logquery_t *q, logrec_fn fn, void *ctx, logfmt_t *fmt_out,
                        long *passed, char **err)
{
    logtail_t *t = xcalloc(1, sizeof *t);
    logfile_t *files = NULL;
    int n = 0;

    t->fd = t->ifd = -1;
    t->q = *q;
    t->q.until = 0; /* following has no end */
    t->fn = fn;
    t->ctx = ctx;
    if (!strncmp(source, "journal:", 8)) {
        t->journal = 1;
        if (fmt_out)
            *fmt_out = LF_AUTO;
        if (journal_open(&t->s, &t->j, source + 8, &t->q, err) < 0) {
            free(t);
            return NULL;
        }
        if (q->grep && regcomp(&t->re, q->grep, REG_EXTENDED | REG_NOSUB) == 0)
            t->has_re = 1;
        while (t->s.next(t->j) > 0)
            if (journal_entry(&t->s, t->j, &t->q, t->has_re ? &t->re : NULL, &t->seq, fn, ctx, &t->passed) == 1)
                break;
        if (passed)
            *passed = t->passed;
        return t;
    }

    if (setup(source, q->format, q->tz, &files, &n, &t->p, fmt_out, err) < 0) {
        free(t);
        return NULL;
    }
    t->path = xstrdup(source);
    t->glob = strpbrk(source, "*?[") != NULL;
    reader_init(&t->r, &t->p, &t->q);
    t->r.fn = fn;
    t->r.ctx = ctx;
    if (q->grep) {
        if (regcomp(&t->r.grep, q->grep, REG_EXTENDED | REG_NOSUB) != 0) {
            *err = xasprintf("--grep %s: not an extended regular expression", q->grep);
            logfiles_free(files, n);
            logtail_close(t);
            return NULL;
        }
        t->r.has_grep = 1;
    }
    /* what is there: the rotated files whole, the newest one kept open at its end */
    for (int i = 0; i < n && !t->r.stop; i++) {
        char *e = NULL;
        int last = i == n - 1;
        if (q->since && !last && files[i + 1].first_ms && files[i + 1].first_ms <= q->since)
            continue;
        t->r.file = i;
        if (last && !files[i].gz && tail_open_file(t, files[i].path, 0) == 0) {
            tail_drain(t);
            continue; /* a record at the end stays open: the next lines may belong to it */
        }
        if (read_file_into(&t->r, &files[i], &e) < 0) {
            *err = e;
            logfiles_free(files, n);
            logtail_close(t);
            return NULL;
        }
        emit(&t->r);
    }
    t->live = n ? n - 1 : 0;
    t->r.file = t->live;
    logfiles_free(files, n);
    {
        /* woken by inotify on the directory; a tick reads anyway */
        char *dir = xstrdup(source), *slash = strrchr(dir, '/');
        if (slash)
            *slash = slash == dir ? (slash[1] = 0, '/') : 0;
        t->ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (t->ifd >= 0 && inotify_add_watch(t->ifd, slash ? dir : ".",
                                             IN_MODIFY | IN_CREATE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE |
                                                 IN_CLOSE_WRITE) < 0) {
            close(t->ifd);
            t->ifd = -1;
        }
        free(dir);
    }
    if (passed)
        *passed = t->r.passed;
    return t;
}

int logtail_fd(const logtail_t *t)
{
    return t->ifd;
}

long logtail_read(logtail_t *t, char **err)
{
    long before;
    int got = 0;
    if (t->journal) {
        before = t->passed;
        while (t->s.next(t->j) > 0)
            if (journal_entry(&t->s, t->j, &t->q, t->has_re ? &t->re : NULL, &t->seq, t->fn, t->ctx, &t->passed) == 1)
                break;
        return t->passed - before;
    }
    before = t->r.passed;
    if (t->ifd >= 0) {
        char ev[4096];
        while (read(t->ifd, ev, sizeof ev) > 0)
            ; /* only a wake-up */
    }
    if (t->fd >= 0) {
        struct stat st, now;
        char *target;
        if (fstat(t->fd, &st) == 0 && st.st_size < t->pos) {
            /* copytruncate: cut while open; what is in it now is new */
            if (t->r.line.len)
                on_line(&t->r, t->r.line.s, t->r.line.len);
            t->r.line.len = 0;
            emit(&t->r);
            lseek(t->fd, 0, SEEK_SET);
            t->pos = 0;
            t->r.off = t->r.line_off = 0;
        }
        got |= tail_drain(t);
        target = tail_target(t);
        if (!target || stat(target, &now) < 0 || now.st_ino != t->ino || now.st_dev != t->dev ||
            strcmp(target, t->cur)) {
            /* renamed away (or a newer file for a pattern): the old one to its end, then the new one */
            got |= tail_drain(t);
            tail_finish(t);
        }
        free(target);
    }
    if (t->fd < 0) {
        char *target = tail_target(t);
        if (target && tail_open_file(t, target, 0) == 0)
            got |= tail_drain(t);
        free(target);
    }
    t->idle = got ? 0 : t->idle + 1;
    if (t->idle == 2) /* quiet for a while: the record at the end is whole */
        emit(&t->r);
    return t->r.passed - before;
}

void logtail_close(logtail_t *t)
{
    if (!t)
        return;
    if (t->journal) {
        if (t->has_re)
            regfree(&t->re);
        t->s.close(t->j);
        dlclose(t->s.lib);
    } else {
        if (t->fd >= 0)
            close(t->fd);
        reader_free(&t->r);
        logparser_free(&t->p);
    }
    if (t->ifd >= 0)
        close(t->ifd);
    free(t->path);
    free(t->cur);
    free(t);
}
