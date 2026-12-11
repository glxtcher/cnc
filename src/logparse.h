/* logparse.h - log lines to records: a timestamp in UTC epoch milliseconds, a level, the text
 *
 * A source's format is named (iso, syslog, clf, dmy, epoch, or a service
 * alias such as nginx) or found from its first lines. Lines without a
 * timestamp belong to the record before them (stack traces).
 */
#ifndef CNC_LOGPARSE_H
#define CNC_LOGPARSE_H

#include <regex.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

typedef enum {
    LF_AUTO,
    LF_ISO,    /* 2026-12-11T03:20:27.123+01:00, 2026/12/11 04:20:27, [2026-12-11T04:20:27,123] */
    LF_SYSLOG, /* Dec 11 04:20:27 (RFC 3164, no year) */
    LF_CLF,    /* [11/Dec/2026:04:20:27 +0100], HAProxy's [11/Dec/2026:04:20:27.123] */
    LF_DMY,    /* 11 Dec 2026 04:20:27.123 (Redis) */
    LF_EPOCH,  /* 1765423227.123 or 1765423227123 at the start of the line */
    LF_REGEX,  /* the first group of a pattern holds the timestamp, in any of the above */
    LF_COUNT
} logfmt_t;

enum { LL_NONE, LL_TRACE, LL_DEBUG, LL_INFO, LL_NOTICE, LL_WARN, LL_ERROR, LL_CRIT };

typedef struct {
    logfmt_t fmt;
    int http_level;      /* access logs: the level from the status code (5xx error, 4xx warn) */
    char *tz;            /* zone for times without one: NULL = the node's, "UTC", "+01:00", or a name */
    time_t year_ref;     /* syslog: no record is after this (the file's mtime) */
    regex_t re;
    int has_re;
    /* local time to UTC: the offset of the last hour looked up */
    long cache_key, cache_off;
} logparser_t;

/* "nginx", "syslog", "regex:..." and so on; -1 with *err for an unknown name */
int logparser_init(logparser_t *p, const char *format, const char *tz, char **err);
void logparser_free(logparser_t *p);
const char *logfmt_name(logfmt_t f);

/* the format most of these lines match (LF_ISO when none do) */
logfmt_t logfmt_detect(const char *const *lines, int n);

/* the timestamp in a line: 1 and *ms when there is one, else 0 */
int log_time(logparser_t *p, const char *line, size_t len, int64_t *ms);

/* the level a line states (error, [warn], WARNING, a 5xx status in an access log), or LL_NONE */
int log_level(const logparser_t *p, const char *line, size_t len);
const char *log_level_name(int lv);
int log_level_parse(const char *s); /* "warn" -> LL_WARN, -1 if unknown */

/* --since/--until: "2h", "90s", "3d" ago, "2026-12-11 04:20[:27]" local, epoch s or ms; -1 if none fits */
int log_when(const char *s, int64_t *ms);

/* local time to the millisecond: "2026-12-11 04:20:27.123" */
char *log_fmt_time(int64_t ms, char out[32]);

#endif
