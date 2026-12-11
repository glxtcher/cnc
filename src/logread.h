/* logread.h - a log source's files in rotation order, read as records
 *
 * A path names the live file; its rotated siblings (access.log.1,
 * access.log.2.gz, access.log-20261210.gz) come before it, oldest first. A
 * path with * ? or [ is a set of files ordered by mtime. Gzip files are known
 * by their magic, not their name. "journal:UNIT" reads the systemd journal
 * through libsystemd, loaded at run time.
 */
#ifndef CNC_LOGREAD_H
#define CNC_LOGREAD_H

#include "logparse.h"

#include <sys/types.h>

typedef struct {
    char *path;
    int gz;
    off_t size;
    time_t mtime;
    dev_t dev;
    ino_t ino;
    int64_t first_ms; /* the first timestamp in it, 0 if none was found */
} logfile_t;

/* oldest first, the live file last; 0 files is not an error */
int logfiles_find(const char *pattern, logfile_t **out, char **err);
void logfiles_free(logfile_t *f, int n);

typedef struct {
    int64_t ms;
    int level;
    const char *text; /* the record's lines, joined by \n; not NUL-terminated */
    size_t len;
    int file;          /* index into the files, -1 for the journal */
    uint64_t offset;   /* where the record starts: in the file, or in a gzip file's content */
    uint64_t seq;      /* its place in the source, from 0 */
    const char *cursor; /* journal only */
} logrec_t;

typedef int (*logrec_fn)(void *ctx, const logrec_t *r); /* non-zero stops */

typedef struct {
    const char *format; /* NULL or "auto": found from the newest file */
    const char *tz;
    int64_t since, until; /* epoch ms, 0 = open */
    int min_level;        /* 0 = all; else records at this level or worse */
    const char *grep;     /* extended regex on the record's text */
} logquery_t;

#define LOG_RECORD_MAX 65536 /* a record's text is cut here */

/* records of a source (a path, a pattern, or journal:UNIT) in order; returns
 * the number passed to fn, or -1 with *err. *fmt_out gets the format used */
long log_scan(const char *source, const logquery_t *q, logrec_fn fn, void *ctx, logfmt_t *fmt_out, char **err);

/* the files of a source with each one's first timestamp, and the format found */
int log_files(const char *source, const char *format, const char *tz, logfile_t **out, logfmt_t *fmt_out,
              char **err);

/* following: the source read as log_scan reads it (until is ignored), then
 * kept open at its end. logtail_read passes on what was written since: the
 * live file through rotation (renamed away: the rest of it, then the new one
 * from its start) and copytruncate (shorter than read: from its start again);
 * for a pattern, the newest file; for the journal, the entries since. A record
 * at the end is held until its file has been quiet for two reads, since the
 * lines after it may belong to it. */
typedef struct logtail logtail_t;
logtail_t *logtail_open(const char *source, const logquery_t *q, logrec_fn fn, void *ctx, logfmt_t *fmt_out,
                        long *passed, char **err);
int logtail_fd(const logtail_t *t); /* to wait on for a change (inotify), or -1 */
long logtail_read(logtail_t *t, char **err); /* records passed on */
void logtail_close(logtail_t *t);

#endif
