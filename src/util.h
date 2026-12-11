/* util.h - memory, strings and small helpers used everywhere in cnc */
#ifndef CNC_UTIL_H
#define CNC_UTIL_H

#include <stddef.h>
#include <stdarg.h>
#include <stdint.h>

void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t m);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *xasprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
extern const char *prog_name; /* "cnc" or "cncd", for messages */
void die(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));

/* colors: on when the stream is a terminal, unless NO_COLOR is set or TERM is dumb;
 * --color=always|never|auto overrides (color_init) */
enum { C_RESET, C_DIM, C_BOLD, C_ADDR, C_OLD, C_NEW, C_ID, C_USER, C_KIND, C_OK, C_WARN, C_FAIL, C_NCOLORS };
extern int color_on;
void color_init(const char *when); /* NULL or "auto": look at stdout */
const char *col(int c);            /* the escape for c, or "" with colors off */

/* growable string */
typedef struct {
    char *s;
    size_t len, cap;
} sb_t;

void sb_addn(sb_t *b, const char *s, size_t n);
void sb_add(sb_t *b, const char *s);
void sb_addc(sb_t *b, char c);
void sb_addf(sb_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
char *sb_take(sb_t *b); /* returns the string (never NULL) and resets b */
void json_str(sb_t *b, const char *s); /* a JSON string, quoted and escaped; NULL gives null */
void sb_free(sb_t *b);

/* growable array of strings */
typedef struct {
    char **v;
    int n, cap;
} strv_t;

void strv_push(strv_t *a, char *s); /* takes ownership */
int strv_find(const strv_t *a, const char *s);
void strv_free(strv_t *a);
strv_t strv_split(const char *s, char sep); /* empty fields dropped */
char *strv_join(const strv_t *a, const char *sep);

/* journal field escaping: \\ \t \n; NULL is written as "\-" */
char *field_escape(const char *s);
char *field_unescape(const char *s); /* "\-" gives NULL */

int is_int(const char *s);
char *trim(char *s); /* in place */

/* "64G" -> bytes; returns 0 if s is not a number with an optional K/M/G/T/P suffix */
int parse_quantity(const char *s, double *out);

/* split at '.' outside [...] and "...": offsets of segment starts and ends */
typedef struct {
    int n;
    int *start, *end;
} segs_t;

int split_path(const char *s, segs_t *out); /* -1 on unbalanced brackets */
void segs_free(segs_t *s);

/* lowercase hex; out has room for 2n+1 */
void hex_encode(const uint8_t *in, size_t n, char *out);
int hex_decode(const char *in, uint8_t *out, size_t n); /* exactly 2n hex digits, then end or space */

char *read_file(const char *path, size_t *len); /* NUL-terminated; NULL with errno set */
/* write to a temporary file, fsync, rename over path; -1 with errno set */
int write_file_atomic(const char *path, const void *data, size_t len, int mode);

#endif
