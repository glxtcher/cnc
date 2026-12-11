/* logparse.c - log lines to records: a timestamp in UTC epoch milliseconds, a level, the text */
#include "logparse.h"
#include "util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *const MONTHS[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                       "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

static const char *const FMT_NAMES[LF_COUNT] = {"auto", "iso", "syslog", "clf", "dmy", "epoch", "regex"};

const char *logfmt_name(logfmt_t f)
{
    return f >= 0 && f < LF_COUNT ? FMT_NAMES[f] : "?";
}

/* ---- small readers: each returns the position after what it read, or NULL ---- */

static const char *num(const char *s, const char *end, int n, int *out)
{
    int v = 0;
    if (end - s < n)
        return NULL;
    for (int i = 0; i < n; i++) {
        if (!isdigit((unsigned char)s[i]))
            return NULL;
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return s + n;
}

static const char *month(const char *s, const char *end, int *out)
{
    if (end - s < 3)
        return NULL;
    for (int i = 0; i < 12; i++)
        if (!strncasecmp(s, MONTHS[i], 3)) {
            *out = i + 1;
            return s + 3;
        }
    return NULL;
}

/* .123, ,123456: milliseconds from any number of fraction digits */
static const char *frac(const char *s, const char *end, int *ms)
{
    int v = 0, n = 0;
    *ms = 0;
    if (s >= end || (*s != '.' && *s != ',') || s + 1 >= end || !isdigit((unsigned char)s[1]))
        return s;
    for (s++; s < end && isdigit((unsigned char)*s); s++, n++)
        if (n < 3)
            v = v * 10 + (*s - '0');
    while (n < 3) {
        v *= 10;
        n++;
    }
    *ms = v;
    return s;
}

/* Z, +01:00, +0100, +01, -05:30; *has 0 when there is none */
static const char *zone(const char *s, const char *end, int *has, long *off)
{
    int h, m = 0;
    const char *p;
    *has = 0;
    *off = 0;
    if (s < end && *s == ' ' && s + 1 < end && (s[1] == '+' || s[1] == '-'))
        s++; /* CLF: "04:20:27 +0100" */
    if (s < end && *s == 'Z') {
        *has = 1;
        return s + 1;
    }
    if (s >= end || (*s != '+' && *s != '-'))
        return s;
    if (!(p = num(s + 1, end, 2, &h)))
        return s;
    if (p < end && *p == ':')
        p++;
    if (num(p, end, 2, &m))
        p += 2;
    *has = 1;
    *off = (h * 3600L + m * 60L) * (*s == '-' ? -1 : 1);
    return p;
}

/* ---- local time to UTC ---- */

static long fixed_offset(const char *tz, int *ok)
{
    int has;
    long off;
    *ok = 1;
    if (!strcasecmp(tz, "UTC") || !strcmp(tz, "Z") || !strcasecmp(tz, "GMT"))
        return 0;
    if (zone(tz, tz + strlen(tz), &has, &off) == tz + strlen(tz) && has)
        return off;
    *ok = 0;
    return 0;
}

/* seconds to add to a local wall time to get UTC; looked up once per hour */
static long local_offset(logparser_t *p, struct tm *tm)
{
    struct tm t = *tm;
    time_t wall;
    long key;
    int ok;

    t.tm_min = t.tm_sec = 0;
    wall = timegm(&t);
    key = (long)(wall / 3600);
    if (key == p->cache_key && p->cache_key)
        return p->cache_off;
    if (p->tz && (p->cache_off = -fixed_offset(p->tz, &ok), ok)) {
        p->cache_key = key;
        return p->cache_off;
    }
    {
        char *old = getenv("TZ") ? xstrdup(getenv("TZ")) : NULL;
        time_t utc;
        if (p->tz) {
            setenv("TZ", p->tz, 1);
            tzset();
        }
        t.tm_isdst = -1;
        utc = mktime(&t);
        if (p->tz) {
            if (old)
                setenv("TZ", old, 1);
            else
                unsetenv("TZ");
            tzset();
        }
        free(old);
        p->cache_off = (long)(utc - wall);
    }
    p->cache_key = key;
    return p->cache_off;
}

static int64_t to_ms(logparser_t *p, int y, int mo, int d, int h, int mi, int s, int ms, int has_zone, long off)
{
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = s;
    if (has_zone)
        return ((int64_t)timegm(&tm) - off) * 1000 + ms;
    return ((int64_t)timegm(&tm) + local_offset(p, &tm)) * 1000 + ms;
}

static int valid(int mo, int d, int h, int mi, int s)
{
    return mo >= 1 && mo <= 12 && d >= 1 && d <= 31 && h <= 23 && mi <= 59 && s <= 60;
}

/* ---- the formats: each tries one position ---- */

/* 2026-12-11T03:20:27.123+01:00, 2026-12-11 03:20:27,123, 2026/12/11 04:20:27 */
static int at_iso(logparser_t *p, const char *s, const char *end, int64_t *out)
{
    int y, mo, d, h, mi, sec, ms, has;
    long off;
    const char *q;
    char sep;
    if (!(q = num(s, end, 4, &y)) || q >= end || (*q != '-' && *q != '/'))
        return 0;
    sep = *q;
    if (!(q = num(q + 1, end, 2, &mo)) || q >= end || *q != sep || !(q = num(q + 1, end, 2, &d)))
        return 0;
    if (q >= end || (*q != 'T' && *q != ' '))
        return 0;
    if (!(q = num(q + 1, end, 2, &h)) || q >= end || *q != ':' || !(q = num(q + 1, end, 2, &mi)) || q >= end ||
        *q != ':' || !(q = num(q + 1, end, 2, &sec)))
        return 0;
    if (!valid(mo, d, h, mi, sec) || y < 1970)
        return 0;
    q = frac(q, end, &ms);
    zone(q, end, &has, &off);
    *out = to_ms(p, y, mo, d, h, mi, sec, ms, has, off);
    return 1;
}

/* Dec 11 04:20:27, Dec  1 04:20:27: the year from the file (no record is after its mtime) */
static int at_syslog(logparser_t *p, const char *s, const char *end, int64_t *out)
{
    int mo, d, h, mi, sec, ms, y;
    const char *q;
    struct tm now;
    time_t ref = p->year_ref ? p->year_ref : time(NULL);
    if (!(q = month(s, end, &mo)) || q >= end || *q++ != ' ')
        return 0;
    if (q < end && *q == ' ')
        q++;
    if (num(q, end, 2, &d))
        q += 2;
    else if (num(q, end, 1, &d))
        q += 1;
    else
        return 0;
    if (q >= end || *q != ' ' || !(q = num(q + 1, end, 2, &h)) || q >= end || *q != ':' ||
        !(q = num(q + 1, end, 2, &mi)) || q >= end || *q != ':' || !(q = num(q + 1, end, 2, &sec)))
        return 0;
    if (!valid(mo, d, h, mi, sec))
        return 0;
    frac(q, end, &ms);
    gmtime_r(&ref, &now);
    y = now.tm_year + 1900;
    *out = to_ms(p, y, mo, d, h, mi, sec, ms, 0, 0);
    if (*out > ((int64_t)ref + 2 * 86400) * 1000) /* a December line read in January */
        *out = to_ms(p, y - 1, mo, d, h, mi, sec, ms, 0, 0);
    return 1;
}

/* [11/Dec/2026:04:20:27 +0100], [11/Dec/2026:04:20:27.123] */
static int at_clf(logparser_t *p, const char *s, const char *end, int64_t *out)
{
    int y, mo, d, h, mi, sec, ms, has;
    long off;
    const char *q;
    if (s >= end || *s != '[')
        return 0;
    if (!(q = num(s + 1, end, 2, &d)) || q >= end || *q != '/' || !(q = month(q + 1, end, &mo)) || q >= end ||
        *q != '/' || !(q = num(q + 1, end, 4, &y)) || q >= end || *q != ':')
        return 0;
    if (!(q = num(q + 1, end, 2, &h)) || q >= end || *q != ':' || !(q = num(q + 1, end, 2, &mi)) || q >= end ||
        *q != ':' || !(q = num(q + 1, end, 2, &sec)))
        return 0;
    if (!valid(mo, d, h, mi, sec))
        return 0;
    q = frac(q, end, &ms);
    zone(q, end, &has, &off);
    *out = to_ms(p, y, mo, d, h, mi, sec, ms, has, off);
    return 1;
}

/* 11 Dec 2026 04:20:27.123 */
static int at_dmy(logparser_t *p, const char *s, const char *end, int64_t *out)
{
    int y, mo, d, h, mi, sec, ms;
    const char *q;
    if (!(q = num(s, end, 2, &d)) || q >= end || *q != ' ' || !(q = month(q + 1, end, &mo)) || q >= end ||
        *q != ' ' || !(q = num(q + 1, end, 4, &y)) || q >= end || *q != ' ')
        return 0;
    if (!(q = num(q + 1, end, 2, &h)) || q >= end || *q != ':' || !(q = num(q + 1, end, 2, &mi)) || q >= end ||
        *q != ':' || !(q = num(q + 1, end, 2, &sec)))
        return 0;
    if (!valid(mo, d, h, mi, sec))
        return 0;
    frac(q, end, &ms);
    *out = to_ms(p, y, mo, d, h, mi, sec, ms, 0, 0);
    return 1;
}

/* 1765423227, 1765423227.123, 1765423227123 at the very start */
static int at_epoch(const char *s, const char *end, int64_t *out)
{
    int n = 0, ms;
    int64_t v = 0;
    const char *q = s;
    while (q < end && isdigit((unsigned char)*q) && n < 14) {
        v = v * 10 + (*q++ - '0');
        n++;
    }
    if (q < end && isdigit((unsigned char)*q))
        return 0;
    if (n == 13 && v >= 1000000000000LL && v < 4000000000000LL) {
        if (q < end && *q != ' ' && *q != '\t')
            return 0;
        *out = v;
        return 1;
    }
    if (n != 10 || v < 1000000000LL || v >= 4000000000LL)
        return 0;
    q = frac(q, end, &ms);
    if (q < end && *q != ' ' && *q != '\t')
        return 0;
    *out = v * 1000 + ms;
    return 1;
}

/* where each format may start: ISO and DMY within the first 48 bytes at a number,
 * syslog within 32 at a word, CLF at a bracket within 200, epoch only at 0 */
static int find_fmt(logparser_t *p, logfmt_t f, const char *line, size_t len, int64_t *ms)
{
    const char *end = line + len;
    size_t lim;
    switch (f) {
    case LF_EPOCH:
        return at_epoch(line, end, ms);
    case LF_ISO:
    case LF_DMY:
        lim = len < 48 ? len : 48;
        for (size_t i = 0; i < lim; i++) {
            if (!isdigit((unsigned char)line[i]) || (i && isdigit((unsigned char)line[i - 1])))
                continue;
            if (f == LF_ISO ? at_iso(p, line + i, end, ms) : at_dmy(p, line + i, end, ms))
                return 1;
        }
        return 0;
    case LF_SYSLOG:
        lim = len < 32 ? len : 32;
        for (size_t i = 0; i < lim; i++) {
            if (!isupper((unsigned char)line[i]) || (i && isalpha((unsigned char)line[i - 1])))
                continue;
            if (at_syslog(p, line + i, end, ms))
                return 1;
        }
        return 0;
    case LF_CLF:
        lim = len < 200 ? len : 200;
        for (size_t i = 0; i < lim; i++)
            if (line[i] == '[' && at_clf(p, line + i, end, ms))
                return 1;
        return 0;
    default:
        return 0;
    }
}

/* tried in this order when nothing says otherwise: CLF has milliseconds where a
 * syslog header in the same line (HAProxy) has none */
static const logfmt_t PREFER[] = {LF_CLF, LF_ISO, LF_DMY, LF_SYSLOG, LF_EPOCH};
#define NPREFER ((int)(sizeof PREFER / sizeof *PREFER))

int log_time(logparser_t *p, const char *line, size_t len, int64_t *ms)
{
    if (p->fmt == LF_REGEX) {
        regmatch_t m[2];
        char *copy = xstrndup(line, len);
        int ok = 0;
        if (regexec(&p->re, copy, 2, m, 0) == 0 && m[1].rm_so >= 0) {
            const char *s = copy + m[1].rm_so;
            size_t n = (size_t)(m[1].rm_eo - m[1].rm_so);
            for (int i = 0; i < NPREFER && !ok; i++)
                ok = find_fmt(p, PREFER[i], s, n, ms);
        }
        free(copy);
        return ok;
    }
    if (p->fmt == LF_AUTO) {
        for (int i = 0; i < NPREFER; i++)
            if (find_fmt(p, PREFER[i], line, len, ms))
                return 1;
        return 0;
    }
    return find_fmt(p, p->fmt, line, len, ms);
}

logfmt_t logfmt_detect(const char *const *lines, int n)
{
    logparser_t p;
    int counts[LF_COUNT] = {0}, best = LF_ISO;
    char *err = NULL;
    int64_t ms;

    logparser_init(&p, "auto", "UTC", &err);
    for (int i = 0; i < n; i++)
        for (int k = 0; k < NPREFER; k++)
            if (find_fmt(&p, PREFER[k], lines[i], strlen(lines[i]), &ms))
                counts[PREFER[k]]++;
    for (int k = NPREFER - 1; k >= 0; k--)
        if (counts[PREFER[k]] >= counts[best])
            best = PREFER[k];
    if (!counts[best])
        best = LF_ISO;
    logparser_free(&p);
    return (logfmt_t)best;
}

/* ---- the parser ---- */

int logparser_init(logparser_t *p, const char *format, const char *tz, char **err)
{
    static const struct {
        const char *name;
        logfmt_t fmt;
        int http;
    } names[] = {
        {"auto", LF_AUTO, 0},     {"iso", LF_ISO, 0},        {"syslog", LF_SYSLOG, 0},   {"clf", LF_CLF, 0},
        {"dmy", LF_DMY, 0},       {"epoch", LF_EPOCH, 0},    {"nginx", LF_CLF, 1},       {"apache", LF_CLF, 1},
        {"haproxy", LF_CLF, 0},   {"nginx-error", LF_ISO, 0}, {"mysql", LF_ISO, 0},      {"opensearch", LF_ISO, 0},
        {"elasticsearch", LF_ISO, 0}, {"redis", LF_DMY, 0},  {"journal", LF_AUTO, 0},
    };
    memset(p, 0, sizeof *p);
    p->tz = tz && *tz ? xstrdup(tz) : NULL;
    if (!format || !*format)
        format = "auto";
    if (!strncmp(format, "regex:", 6)) {
        int rc = regcomp(&p->re, format + 6, REG_EXTENDED);
        if (rc) {
            char buf[128];
            regerror(rc, &p->re, buf, sizeof buf);
            *err = xasprintf("format %s: %s", format, buf);
            free(p->tz);
            return -1;
        }
        if (p->re.re_nsub < 1) {
            regfree(&p->re);
            free(p->tz);
            *err = xasprintf("format %s: the timestamp needs a group ( )", format);
            return -1;
        }
        p->has_re = 1;
        p->fmt = LF_REGEX;
        return 0;
    }
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(format, names[i].name)) {
            p->fmt = names[i].fmt;
            p->http_level = names[i].http;
            return 0;
        }
    free(p->tz);
    *err = xasprintf("unknown log format '%s' (iso, syslog, clf, dmy, epoch, nginx, apache, haproxy, "
                     "mysql, opensearch, redis, regex:PATTERN)",
                     format);
    return -1;
}

void logparser_free(logparser_t *p)
{
    if (p->has_re)
        regfree(&p->re);
    free(p->tz);
    memset(p, 0, sizeof *p);
}

/* ---- levels ---- */

static const char *const LEVEL_NAMES[] = {"-", "trace", "debug", "info", "notice", "warn", "error", "crit"};

const char *log_level_name(int lv)
{
    return lv >= 0 && lv <= LL_CRIT ? LEVEL_NAMES[lv] : "-";
}

int log_level_parse(const char *s)
{
    static const struct {
        const char *w;
        int lv;
    } words[] = {{"emerg", LL_CRIT},     {"emergency", LL_CRIT}, {"alert", LL_CRIT},  {"crit", LL_CRIT},
                 {"critical", LL_CRIT},  {"fatal", LL_CRIT},     {"panic", LL_CRIT},  {"error", LL_ERROR},
                 {"err", LL_ERROR},      {"severe", LL_ERROR},   {"warn", LL_WARN},   {"warning", LL_WARN},
                 {"notice", LL_NOTICE},  {"info", LL_INFO},      {"debug", LL_DEBUG}, {"trace", LL_TRACE}};
    for (size_t i = 0; i < sizeof words / sizeof *words; i++)
        if (!strcasecmp(s, words[i].w))
            return words[i].lv;
    return -1;
}

int log_level(const logparser_t *p, const char *line, size_t len)
{
    size_t lim = len < 200 ? len : 200;
    if (p->http_level) {
        /* the status after the request: "GET / HTTP/1.1" 502 */
        for (size_t i = 0; i + 5 < len; i++)
            if (line[i] == '"' && line[i + 1] == ' ' && isdigit((unsigned char)line[i + 2]) &&
                isdigit((unsigned char)line[i + 3]) && isdigit((unsigned char)line[i + 4]) &&
                (i + 5 == len || line[i + 5] == ' ')) {
                return line[i + 2] == '5' ? LL_ERROR : line[i + 2] == '4' ? LL_WARN : LL_INFO;
            }
    }
    for (size_t i = 0; i < lim; i++) {
        size_t n = 0;
        char w[12];
        int lv;
        if (!isalpha((unsigned char)line[i]) || (i && isalnum((unsigned char)line[i - 1])))
            continue;
        while (i + n < len && isalpha((unsigned char)line[i + n]) && n < sizeof w - 1) {
            w[n] = line[i + n];
            n++;
        }
        w[n] = 0;
        if (i + n < len && isalnum((unsigned char)line[i + n]))
            continue;
        if ((lv = log_level_parse(w)) > 0)
            return lv;
        i += n;
    }
    return LL_NONE;
}

/* ---- times typed on the command line, and times shown ---- */

int log_when(const char *s, int64_t *ms)
{
    char *end;
    long v = strtol(s, &end, 10);
    size_t len = strlen(s);
    if (end != s && v >= 0 && (*end == 's' || *end == 'm' || *end == 'h' || *end == 'd') && !end[1]) {
        long mult = *end == 's' ? 1 : *end == 'm' ? 60 : *end == 'h' ? 3600 : 86400;
        *ms = ((int64_t)time(NULL) - v * mult) * 1000;
        return 0;
    }
    if (len == 10 || len == 13) { /* epoch seconds or milliseconds */
        int64_t e = 0;
        size_t i = 0;
        for (; i < len && isdigit((unsigned char)s[i]); i++)
            e = e * 10 + (s[i] - '0');
        if (i == len) {
            *ms = len == 10 ? e * 1000 : e;
            return 0;
        }
    }
    {
        logparser_t p;
        char *err = NULL, *full = len == 10 ? xasprintf("%s 00:00:00", s)
                                 : len == 16 ? xasprintf("%s:00", s)
                                             : xstrdup(s);
        int ok;
        logparser_init(&p, "iso", NULL, &err);
        ok = log_time(&p, full, strlen(full), ms);
        logparser_free(&p);
        free(full);
        return ok ? 0 : -1;
    }
}

char *log_fmt_time(int64_t ms, char out[32])
{
    time_t t = (time_t)(ms >= 0 ? ms / 1000 : (ms - 999) / 1000);
    struct tm tm;
    char buf[24];
    localtime_r(&t, &tm);
    strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", &tm);
    snprintf(out, 32, "%s.%03d", buf, (int)(ms - (int64_t)t * 1000));
    return out;
}
