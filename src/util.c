/* util.c - memory, strings and small helpers used everywhere in cnc */
#include "util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

const char *prog_name = "cnc";

int color_on;
static int color_err;

static int color_auto(int fd)
{
    const char *t = getenv("TERM");
    if (getenv("NO_COLOR") && *getenv("NO_COLOR"))
        return 0;
    return isatty(fd) && !(t && !strcmp(t, "dumb"));
}

void color_init(const char *when)
{
    if (when && !strcmp(when, "always"))
        color_on = color_err = 1;
    else if (when && !strcmp(when, "never"))
        color_on = color_err = 0;
    else if (!when || !strcmp(when, "auto")) {
        color_on = color_auto(1);
        color_err = color_auto(2);
    } else
        die("--color=%s: always, never or auto", when);
}

const char *col(int c)
{
    static const char *esc[C_NCOLORS] = {
        [C_RESET] = "\033[0m", [C_DIM] = "\033[2m",   [C_BOLD] = "\033[1m",   [C_ADDR] = "\033[34m",
        [C_OLD] = "\033[31m",  [C_NEW] = "\033[32m",  [C_ID] = "\033[33m",    [C_USER] = "\033[36m",
        [C_KIND] = "\033[35m", [C_OK] = "\033[32m",   [C_WARN] = "\033[33m",  [C_FAIL] = "\033[1;31m",
    };
    return color_on && c >= 0 && c < C_NCOLORS ? esc[c] : "";
}

void die(const char *fmt, ...)
{
    va_list ap;
    fprintf(stderr, "%s%s:%s ", color_err ? "\033[1;31m" : "", prog_name, color_err ? "\033[0m" : "");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(2);
}

void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p)
        die("out of memory");
    return p;
}

void *xcalloc(size_t n, size_t m)
{
    void *p = calloc(n ? n : 1, m ? m : 1);
    if (!p)
        die("out of memory");
    return p;
}

void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p)
        die("out of memory");
    return p;
}

char *xstrdup(const char *s)
{
    return xstrndup(s, strlen(s));
}

char *xstrndup(const char *s, size_t n)
{
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

char *xasprintf(const char *fmt, ...)
{
    va_list ap;
    sb_t b = {0};
    char tmp[256];
    int n;

    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0)
        die("format error");
    if ((size_t)n < sizeof tmp)
        return xstrdup(tmp);
    b.cap = (size_t)n + 1;
    b.s = xmalloc(b.cap);
    va_start(ap, fmt);
    vsnprintf(b.s, b.cap, fmt, ap);
    va_end(ap);
    return b.s;
}

static void sb_grow(sb_t *b, size_t extra)
{
    if (b->len + extra + 1 <= b->cap)
        return;
    while (b->len + extra + 1 > b->cap)
        b->cap = b->cap ? b->cap * 2 : 64;
    b->s = xrealloc(b->s, b->cap);
}

void sb_addn(sb_t *b, const char *s, size_t n)
{
    sb_grow(b, n);
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = 0;
}

void sb_add(sb_t *b, const char *s)
{
    sb_addn(b, s, strlen(s));
}

void sb_addc(sb_t *b, char c)
{
    sb_addn(b, &c, 1);
}

void sb_addf(sb_t *b, const char *fmt, ...)
{
    va_list ap;
    char probe[1];
    int n;

    va_start(ap, fmt);
    n = vsnprintf(probe, sizeof probe, fmt, ap);
    va_end(ap);
    if (n < 0)
        die("format error");
    sb_grow(b, (size_t)n);
    va_start(ap, fmt);
    vsnprintf(b->s + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}

char *sb_take(sb_t *b)
{
    char *s = b->s ? b->s : xstrdup("");
    b->s = NULL;
    b->len = b->cap = 0;
    return s;
}

void sb_free(sb_t *b)
{
    free(b->s);
    b->s = NULL;
    b->len = b->cap = 0;
}

void strv_push(strv_t *a, char *s)
{
    if (a->n == a->cap) {
        a->cap = a->cap ? a->cap * 2 : 8;
        a->v = xrealloc(a->v, sizeof(char *) * (size_t)a->cap);
    }
    a->v[a->n++] = s;
}

int strv_find(const strv_t *a, const char *s)
{
    for (int i = 0; i < a->n; i++)
        if (strcmp(a->v[i], s) == 0)
            return i;
    return -1;
}

void strv_free(strv_t *a)
{
    for (int i = 0; i < a->n; i++)
        free(a->v[i]);
    free(a->v);
    a->v = NULL;
    a->n = a->cap = 0;
}

strv_t strv_split(const char *s, char sep)
{
    strv_t a = {0};
    const char *p = s;

    while (s && *p) {
        const char *q = strchr(p, sep);
        size_t n = q ? (size_t)(q - p) : strlen(p);
        if (n)
            strv_push(&a, xstrndup(p, n));
        if (!q)
            break;
        p = q + 1;
    }
    return a;
}

char *strv_join(const strv_t *a, const char *sep)
{
    sb_t b = {0};
    for (int i = 0; i < a->n; i++) {
        if (i)
            sb_add(&b, sep);
        sb_add(&b, a->v[i]);
    }
    return sb_take(&b);
}

char *field_escape(const char *s)
{
    sb_t b = {0};
    if (!s)
        return xstrdup("\\-");
    for (; *s; s++) {
        switch (*s) {
        case '\\': sb_add(&b, "\\\\"); break;
        case '\t': sb_add(&b, "\\t"); break;
        case '\n': sb_add(&b, "\\n"); break;
        default: sb_addc(&b, *s);
        }
    }
    return sb_take(&b);
}

char *field_unescape(const char *s)
{
    sb_t b = {0};
    if (strcmp(s, "\\-") == 0)
        return NULL;
    for (; *s; s++) {
        if (*s == '\\' && s[1]) {
            s++;
            switch (*s) {
            case 't': sb_addc(&b, '\t'); break;
            case 'n': sb_addc(&b, '\n'); break;
            default: sb_addc(&b, *s);
            }
        } else {
            sb_addc(&b, *s);
        }
    }
    return sb_take(&b);
}

int is_int(const char *s)
{
    if (*s == '-')
        s++;
    if (!*s)
        return 0;
    for (; *s; s++)
        if (!isdigit((unsigned char)*s))
            return 0;
    return 1;
}

char *trim(char *s)
{
    char *e;
    while (isspace((unsigned char)*s))
        s++;
    e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1]))
        *--e = 0;
    return s;
}

int parse_quantity(const char *s, double *out)
{
    char *end;
    double v;
    const char *units = "KMGTP";
    const char *u;

    while (isspace((unsigned char)*s))
        s++;
    if (!*s)
        return 0;
    v = strtod(s, &end);
    if (end == s)
        return 0;
    if (*end) {
        u = strchr(units, toupper((unsigned char)*end));
        if (!u)
            return 0;
        for (int i = 0; i <= u - units; i++)
            v *= 1024;
        end++;
        /* accept B, iB */
        if (*end == 'i' || *end == 'I')
            end++;
        if (*end == 'b' || *end == 'B')
            end++;
        while (isspace((unsigned char)*end))
            end++;
        if (*end)
            return 0;
    }
    *out = v;
    return 1;
}

int split_path(const char *s, segs_t *out)
{
    int depth = 0, quote = 0;
    int cap = 8;
    int start = 0;
    int i;

    out->n = 0;
    out->start = xmalloc(sizeof(int) * (size_t)cap);
    out->end = xmalloc(sizeof(int) * (size_t)cap);
    for (i = 0;; i++) {
        char c = s[i];
        if (c && quote) {
            if (c == '\\' && s[i + 1])
                i++;
            else if (c == '"')
                quote = 0;
            continue;
        }
        if (c == '"' && depth) {
            quote = 1;
            continue;
        }
        if (c == '[')
            depth++;
        else if (c == ']') {
            if (--depth < 0)
                return -1;
        } else if (c == '\\' && s[i + 1] == '.') {
            i++;
        } else if ((c == '.' && depth == 0) || c == 0) {
            if (out->n == cap) {
                cap *= 2;
                out->start = xrealloc(out->start, sizeof(int) * (size_t)cap);
                out->end = xrealloc(out->end, sizeof(int) * (size_t)cap);
            }
            out->start[out->n] = start;
            out->end[out->n] = i;
            out->n++;
            start = i + 1;
            if (!c)
                break;
        }
    }
    if (depth || quote)
        return -1;
    return 0;
}

void segs_free(segs_t *s)
{
    free(s->start);
    free(s->end);
    s->start = s->end = NULL;
    s->n = 0;
}

/* ---- hex, files ---- */

void hex_encode(const uint8_t *in, size_t n, char *out)
{
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = d[in[i] >> 4];
        out[2 * i + 1] = d[in[i] & 15];
    }
    out[2 * n] = 0;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c = tolower(c);
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

int hex_decode(const char *in, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        int hi = hexval((unsigned char)in[2 * i]), lo;
        if (hi < 0)
            return -1;
        lo = hexval((unsigned char)in[2 * i + 1]);
        if (lo < 0)
            return -1;
        out[i] = (uint8_t)(hi << 4 | lo);
    }
    return in[2 * n] && !isspace((unsigned char)in[2 * n]) ? -1 : 0;
}

char *read_file(const char *path, size_t *len)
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
    if (len)
        *len = b.len;
    return sb_take(&b);
}

int write_file_atomic(const char *path, const void *data, size_t len, int mode)
{
    char *tmp = xasprintf("%s.tmp%ld", path, (long)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode), e;
    const char *p = data;

    if (fd < 0) {
        free(tmp);
        return -1;
    }
    while (len) {
        ssize_t w = write(fd, p, len);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            goto fail;
        }
        p += w;
        len -= (size_t)w;
    }
    if (fsync(fd) < 0 || close(fd) < 0) {
        fd = -1;
        goto fail;
    }
    if (rename(tmp, path) < 0)
        goto fail2;
    free(tmp);
    return 0;
fail:
    if (fd >= 0)
        close(fd);
fail2:
    e = errno;
    unlink(tmp);
    free(tmp);
    errno = e;
    return -1;
}

void json_str(sb_t *b, const char *s)
{
    if (!s) {
        sb_add(b, "null");
        return;
    }
    sb_addc(b, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"' || *p == '\\') {
            sb_addc(b, '\\');
            sb_addc(b, (char)*p);
        } else if (*p == '\n')
            sb_add(b, "\\n");
        else if (*p == '\t')
            sb_add(b, "\\t");
        else if (*p == '\r')
            sb_add(b, "\\r");
        else if (*p < 0x20)
            sb_addf(b, "\\u%04x", *p);
        else
            sb_addc(b, (char)*p);
    }
    sb_addc(b, '"');
}
