/* mon.c - checks: settings, wire form, thresholds, the state file (see mon.h) */
#define _GNU_SOURCE
#include "mon.h"
#include "logparse.h"
#include "logsrc.h"
#include "logwire.h"

#include <ctype.h>
#include <errno.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const KINDS[] = {"disk", "mem", "load", "svc", "http", "tcp", "haproxy", "cmd", "log", NULL};

static int is_kind(const char *f)
{
    for (int i = 0; KINDS[i]; i++)
        if (!strcmp(f, KINDS[i]))
            return 1;
    return 0;
}

static int is_time_kind(const char *kind)
{
    return !strcmp(kind, "http") || !strcmp(kind, "tcp");
}

int64_t mon_dur_ms(const char *s)
{
    char *end;
    double v;
    if (!s || !*s)
        return -1;
    errno = 0;
    v = strtod(s, &end);
    if (errno || end == s || v < 0)
        return -1;
    if (!*end || !strcmp(end, "s"))
        v *= 1000;
    else if (!strcmp(end, "ms"))
        ;
    else if (!strcmp(end, "m"))
        v *= 60000;
    else if (!strcmp(end, "h"))
        v *= 3600000;
    else
        return -1;
    if (v > 7.0 * 86400000)
        return -1;
    return (int64_t)v;
}

int mon_threshold(const char *kind, const char *s, double *v)
{
    char *end;
    if (!s || !*s)
        return -1;
    if (is_time_kind(kind)) {
        int64_t ms;
        /* a bare number is milliseconds here: that is what the value shows */
        errno = 0;
        *v = strtod(s, &end);
        if (!errno && end != s && !*end && *v >= 0)
            return 0;
        ms = mon_dur_ms(s);
        if (ms < 0)
            return -1;
        *v = (double)ms;
        return 0;
    }
    errno = 0;
    *v = strtod(s, &end);
    if (errno || end == s || *v < 0)
        return -1;
    if (*end == '%' && (!strcmp(kind, "disk") || !strcmp(kind, "mem")))
        end++;
    if (!strcmp(kind, "log") && *v != (double)(long long)*v)
        return -1; /* a count */
    return *end ? -1 : 0;
}

int mon_grade(const moncheck_t *k, double v)
{
    double t;
    if (k->crit && *k->crit && mon_threshold(k->kind, k->crit, &t) == 0 && v >= t)
        return MON_CRIT;
    if (k->warn && *k->warn && mon_threshold(k->kind, k->warn, &t) == 0 && v >= t)
        return MON_WARN;
    return MON_OK;
}

/* one item of an expect list: "200", "2xx", "200-299" */
static int expect_item(const char *s, size_t n, int status, int *bad)
{
    char b[16];
    int lo, hi;
    if (n == 0 || n >= sizeof b) {
        *bad = 1;
        return 0;
    }
    memcpy(b, s, n);
    b[n] = 0;
    if (n == 3 && isdigit((unsigned char)b[0]) && (b[1] == 'x' || b[1] == 'X') && (b[2] == 'x' || b[2] == 'X'))
        return status / 100 == b[0] - '0';
    if (sscanf(b, "%d-%d", &lo, &hi) == 2 && strspn(b, "0123456789-") == n)
        return status >= lo && status <= hi;
    if (strspn(b, "0123456789") == n)
        return status == atoi(b);
    *bad = 1;
    return 0;
}

static int expect_check(const char *expect, int status, int *bad)
{
    const char *p = expect;
    int hit = 0;
    *bad = 0;
    if (!expect || !*expect)
        return status > 0 && status < 400;
    while (*p) {
        size_t n;
        while (*p == ' ' || *p == ',')
            p++;
        n = strcspn(p, ", ");
        if (!n)
            break;
        if (expect_item(p, n, status, bad))
            hit = 1;
        p += n;
    }
    return hit;
}

int mon_expect_ok(const char *expect, int status)
{
    int bad;
    return expect_check(expect, status, &bad);
}

int mon_haproxy_parse(const char *target, char **backend, int *at_least)
{
    char be[256] = "", op[3] = "";
    int n = -1, used = 0;
    const char *p = target;
    *backend = NULL;
    while (*p == ' ')
        p++;
    if (strncmp(p, "down", 4) || isalnum((unsigned char)p[4]) || p[4] == '_' || p[4] == '-') {
        size_t l = strcspn(p, " ");
        if (!l || l >= sizeof be)
            return -1;
        memcpy(be, p, l);
        be[l] = 0;
        p += l;
        while (*p == ' ')
            p++;
    }
    if (sscanf(p, "down %2[<>=] %d%n", op, &n, &used) != 2 || p[used] || n < 0)
        return -1;
    if (!strcmp(op, ">"))
        *at_least = n + 1;
    else if (!strcmp(op, ">="))
        *at_least = n;
    else
        return -1;
    if (*be)
        *backend = xstrdup(be);
    return 0;
}

const char *mon_state_name(int s)
{
    return s == MON_OK ? "ok" : s == MON_WARN ? "warn" : s == MON_CRIT ? "crit" : "?";
}

int mon_state_parse(const char *s)
{
    for (int i = MON_OK; i <= MON_CRIT; i++)
        if (!strcmp(s, mon_state_name(i)))
            return i;
    return -1;
}

int mon_log_parse(const char *expr, int *level, char **re, int *at_least, int64_t *window_ms)
{
    const char *p = expr, *op;
    char word[32], win[32];
    int n = -1, used = 0, ge;
    *level = 0;
    *re = NULL;
    while (*p == ' ')
        p++;
    if (*p && *p != '/' && *p != '>') {
        size_t l = strcspn(p, " />");
        if (!l || l >= sizeof word)
            return -1;
        memcpy(word, p, l);
        word[l] = 0;
        if ((*level = log_level_parse(word)) <= 0)
            return -1;
        p += l;
        while (*p == ' ')
            p++;
    }
    if (*p == '/') {
        const char *e;
        regex_t rx;
        /* the last / before the comparison closes it: a pattern may hold / itself */
        op = strchr(p + 1, '>');
        while (op && strchr(op + 1, '>'))
            op = strchr(op + 1, '>');
        e = NULL;
        for (const char *q = p + 1; *q && (!op || q < op); q++)
            if (*q == '/')
                e = q;
        if (!e || e == p + 1)
            return -1;
        *re = xstrndup(p + 1, (size_t)(e - p - 1));
        if (regcomp(&rx, *re, REG_EXTENDED | REG_NOSUB) != 0) {
            free(*re);
            *re = NULL;
            return -1;
        }
        regfree(&rx);
        p = e + 1;
        while (*p == ' ')
            p++;
    }
    if (!*level && !*re)
        goto bad;
    ge = !strncmp(p, ">=", 2);
    if (*p != '>')
        goto bad;
    p += ge ? 2 : 1;
    if (sscanf(p, " %d / %31s%n", &n, win, &used) != 2 || p[used] || n < 0)
        goto bad;
    *at_least = ge ? n : n + 1;
    *window_ms = mon_dur_ms(win);
    if (*window_ms < 1000 || *window_ms > 86400000)
        goto bad;
    return 0;
bad:
    free(*re);
    *re = NULL;
    return -1;
}

/* ---- settings ---- */

typedef struct {
    char *name;
    strv_t f, v; /* field, value */
} raw_t;

static const char *raw_get(const raw_t *r, const char *f)
{
    int i = strv_find(&r->f, f);
    return i >= 0 ? r->v.v[i] : NULL;
}

static void bad_add(strv_t *bad, const char *name, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void bad_add(strv_t *bad, const char *name, const char *fmt, ...)
{
    char why[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, sizeof why, fmt, ap);
    va_end(ap);
    strv_push(bad, xasprintf("%s\t%s", name, why));
}

static int name_ok(const char *s)
{
    if (!*s || strlen(s) > 64)
        return 0;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && !strchr("-_.:@", *s))
            return 0;
    return 1;
}

/* checks the controller adds: a setting may not take their names */
static int reserved(const char *s)
{
    return !strcmp(s, "node-silent") || !strcmp(s, "skew");
}

static int one_check(const raw_t *r, moncheck_t *k, strv_t *bad, const kvlist_t *st)
{
    const char *kind = NULL, *v;
    double t;
    int64_t ms;
    memset(k, 0, sizeof *k);
    if (!name_ok(r->name) || reserved(r->name)) {
        bad_add(bad, r->name, reserved(r->name) ? "this name is the controller's own check"
                                                : "a check name is letters, digits and - _ . : @");
        return -1;
    }
    for (int i = 0; i < r->f.n; i++) {
        const char *f = r->f.v[i];
        if (is_kind(f)) {
            if (kind) {
                bad_add(bad, r->name, "both %s and %s: a check is one kind", kind, f);
                return -1;
            }
            kind = f;
        } else if (strcmp(f, "every") && strcmp(f, "timeout") && strcmp(f, "warn") && strcmp(f, "crit") &&
                   strcmp(f, "expect") && strcmp(f, "for") && strcmp(f, "source")) {
            bad_add(bad, r->name, "unknown field %s (a kind: disk mem load svc http tcp haproxy cmd log; every, "
                                  "timeout, warn, crit, expect, for, source)", f);
            return -1;
        }
    }
    if (!kind) {
        bad_add(bad, r->name, "no kind: set one of disk mem load svc http tcp haproxy cmd log");
        return -1;
    }
    v = raw_get(r, kind);
    if (!*v) {
        bad_add(bad, r->name, "%s has no target", kind);
        return -1;
    }
    if (!strcmp(kind, "disk") && v[0] != '/') {
        bad_add(bad, r->name, "disk takes a mount point, like /");
        return -1;
    }
    if (!strcmp(kind, "load") && strcmp(v, "1m") && strcmp(v, "5m") && strcmp(v, "15m")) {
        bad_add(bad, r->name, "load takes 1m, 5m or 15m");
        return -1;
    }
    if (!strcmp(kind, "http") && strncmp(v, "http://", 7) && strncmp(v, "https://", 8)) {
        bad_add(bad, r->name, "http takes a URL, http[s]://HOST[:PORT]/PATH");
        return -1;
    }
    if (!strcmp(kind, "tcp") && (!strrchr(v, ':') || !is_int(strrchr(v, ':') + 1))) {
        bad_add(bad, r->name, "tcp takes HOST:PORT");
        return -1;
    }
    if (!strcmp(kind, "haproxy")) {
        char *be;
        int n;
        if (mon_haproxy_parse(v, &be, &n) < 0) {
            bad_add(bad, r->name, "haproxy takes [BACKEND] down > N (or >= N)");
            return -1;
        }
        free(be);
    }
    if (raw_get(r, "source") && strcmp(kind, "log")) {
        bad_add(bad, r->name, "source is for log checks");
        return -1;
    }
    if (!strcmp(kind, "log")) {
        int lv, at;
        char *re;
        int64_t win;
        if (mon_log_parse(v, &lv, &re, &at, &win) < 0) {
            bad_add(bad, r->name, "log takes [LEVEL] [/PATTERN/] > N / WINDOW, like error > 20 / 5m");
            return -1;
        }
        if (raw_get(r, "crit")) {
            free(re);
            bad_add(bad, r->name, "a log check's crit is in its expression (> N / WINDOW)");
            return -1;
        }
        {
            logq_t q = {0};
            logsrc_t *all = NULL;
            int na = logsrc_list(st, &all);
            const char *want = raw_get(r, "source");
            tlv_t lt = {0};
            q.src = xcalloc((size_t)na + 1, sizeof(logsrc_t));
            for (int i = 0; i < na; i++) {
                int pick = !want;
                if (want) {
                    strv_t w = strv_split(want, ',');
                    for (int j = 0; j < w.n; j++)
                        if (!strcmp(trim(w.v[j]), all[i].name))
                            pick = 1;
                    strv_free(&w);
                }
                if (pick)
                    q.src[q.nsrc++] = all[i];
            }
            if (want) {
                strv_t w = strv_split(want, ',');
                for (int j = 0; j < w.n; j++) {
                    int found = 0;
                    for (int i = 0; i < q.nsrc; i++)
                        if (!strcmp(trim(w.v[j]), q.src[i].name))
                            found = 1;
                    if (!found) {
                        bad_add(bad, r->name, "this node has no log source %s (cnc analyse sources)", trim(w.v[j]));
                        strv_free(&w);
                        free(q.src);
                        logsrc_free(all, na);
                        free(re);
                        return -1;
                    }
                }
                strv_free(&w);
            }
            if (!q.nsrc) {
                bad_add(bad, r->name, "this node has no log sources (logs.source[NAME])");
                free(q.src);
                logsrc_free(all, na);
                free(re);
                return -1;
            }
            q.port = 1; /* LOGQ wants one; a log check sends nothing anywhere */
            q.min_level = lv;
            q.grep = re;
            q.follow = 1;
            q.since = win; /* the window, for the agent */
            logq_encode(&q, &lt);
            k->logq = lt.buf;
            k->logq_len = lt.len;
            free(q.src); /* the sources are all's */
            logsrc_free(all, na);
            free(re);
        }
    }
    k->name = xstrdup(r->name);
    k->kind = xstrdup(kind);
    k->target = xstrdup(v);
    k->every_ms = !strcmp(kind, "log") ? MON_LOG_EVERY_MS : MON_EVERY_MS;
    k->timeout_ms = MON_TIMEOUT_MS;
    k->for_ms = -1;
    if ((v = raw_get(r, "for"))) {
        k->for_ms = mon_dur_ms(v);
        if (k->for_ms < 0) {
            bad_add(bad, r->name, "for = %s: a time, like 0s, 2m or 1h", v);
            goto fail;
        }
    }
    if ((v = raw_get(r, "every"))) {
        ms = mon_dur_ms(v);
        if (ms < 1000) {
            bad_add(bad, r->name, "every = %s: a time of at least 1s, like 30s or 5m", v);
            goto fail;
        }
        k->every_ms = (int)ms;
    }
    if ((v = raw_get(r, "timeout"))) {
        ms = mon_dur_ms(v);
        if (ms < 100 || ms > 600000) {
            bad_add(bad, r->name, "timeout = %s: a time from 100ms to 10m", v);
            goto fail;
        }
        k->timeout_ms = (int)ms;
    }
    {
        const char *dw = !strcmp(kind, "disk") ? "80%" : !strcmp(kind, "mem") ? "90%" : !strcmp(kind, "load") ? "2.0" : "";
        const char *dc = !strcmp(kind, "disk") ? "90%" : !strcmp(kind, "mem") ? "95%" : !strcmp(kind, "load") ? "4.0" : "";
        char logc[24] = "";
        if (!strcmp(kind, "log")) {
            int lv, at;
            char *re;
            int64_t win;
            mon_log_parse(k->target, &lv, &re, &at, &win);
            free(re);
            snprintf(logc, sizeof logc, "%d", at);
            dc = logc;
        }
        const char *w = raw_get(r, "warn"), *c = raw_get(r, "crit");
        int takes = strcmp(kind, "svc") && strcmp(kind, "cmd") && strcmp(kind, "haproxy");
        if ((w || c) && !takes) {
            bad_add(bad, r->name, "%s takes no warn or crit: its state comes from the %s", kind,
                    !strcmp(kind, "cmd") ? "exit code" : !strcmp(kind, "svc") ? "unit" : "target");
            goto fail;
        }
        k->warn = xstrdup(w ? w : dw);
        k->crit = xstrdup(c ? c : dc);
        if ((*k->warn && mon_threshold(kind, k->warn, &t) < 0) || (*k->crit && mon_threshold(kind, k->crit, &t) < 0)) {
            bad_add(bad, r->name, "warn = %s, crit = %s: %s", k->warn, k->crit,
                    is_time_kind(kind)       ? "times, like 500ms or 2s"
                    : !strcmp(kind, "load") ? "numbers, like 2.0"
                    : !strcmp(kind, "log")  ? "a count of records, like 10"
                                            : "percentages, like 80%");
            goto fail;
        }
    }
    v = raw_get(r, "expect");
    if (v && strcmp(kind, "http")) {
        bad_add(bad, r->name, "expect is for http checks");
        goto fail;
    }
    if (v) {
        int b;
        expect_check(v, 200, &b);
        if (b || !*v) {
            bad_add(bad, r->name, "expect = %s: status codes, like 200, 2xx or 200-399", v);
            goto fail;
        }
    }
    k->expect = xstrdup(v ? v : "");
    return 0;
fail:
    mon_checks_free(k, 1);
    memset(k, 0, sizeof *k);
    return -1;
}

int mon_checks(const kvlist_t *st, moncheck_t **out, strv_t *bad)
{
    raw_t *r = NULL;
    int nr = 0, n = 0;
    *out = NULL;
    for (int i = 0; i < st->n; i++) {
        const char *p = st->v[i].path, *close;
        char *name;
        int j;
        if (strncmp(p, "mon.check[", 10) || !(close = strchr(p + 10, ']')))
            continue;
        name = xstrndup(p + 10, (size_t)(close - p - 10));
        if (close[1] != '.' || !close[2] || strchr(close + 2, '.') || strchr(close + 2, '[')) {
            if (nr == 0 || strcmp(r[nr - 1].name, name))
                bad_add(bad, name, "%s: a check field is mon.check[NAME].FIELD", p);
            free(name);
            continue;
        }
        for (j = 0; j < nr; j++)
            if (!strcmp(r[j].name, name))
                break;
        if (j == nr) {
            r = xrealloc(r, sizeof(raw_t) * (size_t)(nr + 1));
            memset(&r[nr], 0, sizeof(raw_t));
            r[nr++].name = name;
        } else {
            free(name);
        }
        strv_push(&r[j].f, xstrdup(close + 2));
        strv_push(&r[j].v, xstrdup(st->v[i].value ? st->v[i].value : ""));
    }
    if (nr)
        *out = xcalloc((size_t)nr, sizeof(moncheck_t));
    for (int j = 0; j < nr; j++) {
        if (one_check(&r[j], &(*out)[n], bad, st) == 0)
            n++;
        free(r[j].name);
        strv_free(&r[j].f);
        strv_free(&r[j].v);
    }
    free(r);
    return n;
}

void mon_checks_free(moncheck_t *v, int n)
{
    for (int i = 0; i < n; i++) {
        free(v[i].name);
        free(v[i].kind);
        free(v[i].target);
        free(v[i].warn);
        free(v[i].crit);
        free(v[i].expect);
        free(v[i].logq);
    }
}

void mon_checks_encode(const moncheck_t *v, int n, tlv_t *t)
{
    for (int i = 0; i < n; i++) {
        tlv_t c = {0};
        tlv_add_str(&c, 1, v[i].name);
        tlv_add_str(&c, 2, v[i].kind);
        tlv_add_str(&c, 3, v[i].target);
        tlv_add_u32(&c, 4, (uint32_t)v[i].every_ms);
        tlv_add_u32(&c, 5, (uint32_t)v[i].timeout_ms);
        tlv_add_str(&c, 6, v[i].warn ? v[i].warn : "");
        tlv_add_str(&c, 7, v[i].crit ? v[i].crit : "");
        tlv_add_str(&c, 8, v[i].expect ? v[i].expect : "");
        if (v[i].logq)
            tlv_add(&c, 9, v[i].logq, v[i].logq_len);
        tlv_add(t, 1, c.buf, c.len);
        tlv_free(&c);
    }
}

int mon_checks_decode(const uint8_t *b, size_t len, moncheck_t **out)
{
    const uint8_t *cv;
    size_t cl;
    int n = 0;
    *out = NULL;
    for (int i = 0; tlv_get(b, len, 1, i, &cv, &cl) == 0; i++) {
        moncheck_t k = {0};
        k.name = tlv_get_str(cv, cl, 1, 0);
        k.kind = tlv_get_str(cv, cl, 2, 0);
        k.target = tlv_get_str(cv, cl, 3, 0);
        k.every_ms = (int)tlv_get_u32(cv, cl, 4, 0);
        k.timeout_ms = (int)tlv_get_u32(cv, cl, 5, 0);
        k.warn = tlv_get_str(cv, cl, 6, 0);
        k.crit = tlv_get_str(cv, cl, 7, 0);
        k.expect = tlv_get_str(cv, cl, 8, 0);
        {
            const uint8_t *lq;
            size_t ll;
            if (tlv_get(cv, cl, 9, 0, &lq, &ll) == 0) {
                k.logq = xmalloc(ll + 1);
                memcpy(k.logq, lq, ll);
                k.logq_len = ll;
            }
        }
        if (!k.name || !k.kind || !k.target || !is_kind(k.kind)) {
            mon_checks_free(&k, 1);
            continue;
        }
        if (!k.warn)
            k.warn = xstrdup("");
        if (!k.crit)
            k.crit = xstrdup("");
        if (!k.expect)
            k.expect = xstrdup("");
        if (k.every_ms < 1000)
            k.every_ms = 1000;
        if (k.timeout_ms < 100)
            k.timeout_ms = MON_TIMEOUT_MS;
        k.for_ms = -1;
        *out = xrealloc(*out, sizeof(moncheck_t) * (size_t)(n + 1));
        (*out)[n++] = k;
    }
    return n;
}

static int str_eq(const char *a, const char *b)
{
    return !strcmp(a ? a : "", b ? b : "");
}

int mon_check_eq(const moncheck_t *a, const moncheck_t *b)
{
    return str_eq(a->name, b->name) && str_eq(a->kind, b->kind) && str_eq(a->target, b->target) &&
           str_eq(a->warn, b->warn) && str_eq(a->crit, b->crit) && str_eq(a->expect, b->expect) &&
           a->every_ms == b->every_ms && a->timeout_ms == b->timeout_ms && a->logq_len == b->logq_len &&
           (!a->logq_len || !memcmp(a->logq, b->logq, a->logq_len));
}

/* ---- the state file ---- */

char *mon_state_path(const char *store)
{
    return xasprintf("%s/alerts/state", store);
}

static char *clean(const char *s)
{
    char *c = xstrdup(s ? s : "");
    for (char *p = c; *p; p++)
        if (*p == '\t' || *p == '\n' || *p == '\r')
            *p = ' ';
    return c;
}

int mon_state_read(const char *path, monstate_t **out, int *n)
{
    char *text = read_file(path, NULL), *save = NULL;
    *out = NULL;
    *n = 0;
    if (!text)
        return errno == ENOENT ? 0 : -1;
    for (char *l = strtok_r(text, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        char *f[7];
        int k = 0, st, nt;
        f[k++] = l;
        for (char *p = l; *p && k < 7; p++)
            if (*p == '\t') {
                *p = 0;
                f[k++] = p + 1;
            }
        if (k < 6 || (st = mon_state_parse(f[2])) < 0)
            continue;
        nt = k == 7 ? mon_state_parse(f[6]) : -1;
        *out = xrealloc(*out, sizeof(monstate_t) * (size_t)(*n + 1));
        (*out)[*n] = (monstate_t){xstrdup(f[0]), xstrdup(f[1]), xstrdup(f[5]), st, strtoll(f[3], NULL, 10),
                                  strtoll(f[4], NULL, 10), MON_AGENT, nt >= 0 ? nt : st, {0}};
        (*n)++;
    }
    free(text);
    return 0;
}

int mon_state_write(const char *path, const monstate_t *v, int n)
{
    sb_t b = {0};
    int rc;
    for (int i = 0; i < n; i++) {
        char *nd = clean(v[i].node), *ck = clean(v[i].check), *val = clean(v[i].value);
        sb_addf(&b, "%s\t%s\t%s\t%lld\t%lld\t%s\t%s\n", nd, ck, mon_state_name(v[i].state), (long long)v[i].since,
                (long long)v[i].checked, val, mon_state_name(v[i].notified));
        free(nd);
        free(ck);
        free(val);
    }
    rc = write_file_atomic(path, b.s ? b.s : "", b.len, 0640);
    sb_free(&b);
    return rc;
}

void mon_state_free(monstate_t *v, int n)
{
    for (int i = 0; i < n; i++) {
        free(v[i].node);
        free(v[i].check);
        free(v[i].value);
        strv_free(&v[i].lines);
    }
    free(v);
}

/* ---- notifiers ---- */

int mon_secret_name_ok(const char *s)
{
    if (!*s || strlen(s) > 64 || *s == '.')
        return 0;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && !strchr("-_.", *s))
            return 0;
    return 1;
}

static int one_notify(const raw_t *r, monnotify_t *n, strv_t *bad)
{
    const char *v;
    memset(n, 0, sizeof *n);
    for (int i = 0; i < r->f.n; i++)
        if (strcmp(r->f.v[i], "webhook") && strcmp(r->f.v[i], "on") && strcmp(r->f.v[i], "secret") &&
            strcmp(r->f.v[i], "format")) {
            bad_add(bad, r->name, "unknown field %s (webhook, on, secret, format)", r->f.v[i]);
            return -1;
        }
    v = raw_get(r, "webhook");
    if (!v || (strncmp(v, "http://", 7) && strncmp(v, "https://", 8))) {
        bad_add(bad, r->name, "webhook takes a URL, http[s]://HOST[:PORT]/PATH");
        return -1;
    }
    n->url = xstrdup(v);
    n->on = MON_ON_WARN | MON_ON_CRIT | MON_ON_RECOVER;
    if ((v = raw_get(r, "on"))) {
        strv_t w = strv_split(v, ',');
        n->on = 0;
        for (int i = 0; i < w.n; i++) {
            char *t = trim(w.v[i]);
            if (!strcmp(t, "warn"))
                n->on |= MON_ON_WARN;
            else if (!strcmp(t, "crit"))
                n->on |= MON_ON_CRIT;
            else if (!strcmp(t, "recover"))
                n->on |= MON_ON_RECOVER;
            else if (*t) {
                bad_add(bad, r->name, "on = %s: a list of warn, crit, recover", v);
                strv_free(&w);
                goto fail;
            }
        }
        strv_free(&w);
        if (!n->on) {
            bad_add(bad, r->name, "on = %s: a list of warn, crit, recover", v);
            goto fail;
        }
    }
    v = raw_get(r, "secret");
    if (v && (strncmp(v, "@secret:", 8) || !mon_secret_name_ok(v + 8))) {
        /* a secret in a setting would be in the journal, in backups and in every plan */
        bad_add(bad, r->name, "secret takes @secret:NAME (set the value with cnc secret set NAME)");
        goto fail;
    }
    n->secret = xstrdup(v ? v + 8 : "");
    v = raw_get(r, "format");
    if (v && strcmp(v, "json")) {
        bad_add(bad, r->name, "format = %s: only json yet", v);
        goto fail;
    }
    n->format = xstrdup("json");
    n->name = xstrdup(r->name);
    return 0;
fail:
    mon_notifies_free(n, 1);
    memset(n, 0, sizeof *n);
    return -1;
}

int mon_notifies(const kvlist_t *st, monnotify_t **out, strv_t *bad)
{
    raw_t *r = NULL;
    int nr = 0, n = 0;
    *out = NULL;
    for (int i = 0; i < st->n; i++) {
        const char *p = st->v[i].path, *close;
        char *name;
        int j;
        if (strncmp(p, "mon.notify[", 11) || !(close = strchr(p + 11, ']')))
            continue;
        name = xstrndup(p + 11, (size_t)(close - p - 11));
        if (close[1] != '.' || !close[2] || strchr(close + 2, '.') || !name_ok(name)) {
            bad_add(bad, name, "%s: a notifier is mon.notify[NAME].FIELD, NAME letters, digits and - _ . : @", p);
            free(name);
            continue;
        }
        for (j = 0; j < nr; j++)
            if (!strcmp(r[j].name, name))
                break;
        if (j == nr) {
            r = xrealloc(r, sizeof(raw_t) * (size_t)(nr + 1));
            memset(&r[nr], 0, sizeof(raw_t));
            r[nr++].name = name;
        } else {
            free(name);
        }
        strv_push(&r[j].f, xstrdup(close + 2));
        strv_push(&r[j].v, xstrdup(st->v[i].value ? st->v[i].value : ""));
    }
    if (nr)
        *out = xcalloc((size_t)nr, sizeof(monnotify_t));
    for (int j = 0; j < nr; j++) {
        if (one_notify(&r[j], &(*out)[n], bad) == 0)
            n++;
        free(r[j].name);
        strv_free(&r[j].f);
        strv_free(&r[j].v);
    }
    free(r);
    return n;
}

void mon_notifies_free(monnotify_t *v, int n)
{
    for (int i = 0; i < n; i++) {
        free(v[i].name);
        free(v[i].url);
        free(v[i].secret);
        free(v[i].format);
    }
}

int64_t mon_for_default(const kvlist_t *st)
{
    for (int i = 0; i < st->n; i++)
        if (!strcmp(st->v[i].path, "mon.for")) {
            int64_t ms = mon_dur_ms(st->v[i].value);
            return ms >= 0 ? ms : MON_FOR_MS;
        }
    return MON_FOR_MS;
}

int mon_notify_wants(const monnotify_t *n, int from, int to)
{
    if (from == to)
        return 0;
    if (to == MON_OK)
        return (n->on & MON_ON_RECOVER) != 0;
    return (n->on & (to == MON_CRIT ? MON_ON_CRIT : MON_ON_WARN)) != 0;
}
