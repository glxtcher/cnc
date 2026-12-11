/* http.c - a small HTTP/1.1 client (see http.h) */
#define _GNU_SOURCE
#include "http.h"
#include "io.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define HTTP_MAX (16u << 20) /* a bigger answer is cut */

static long long mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int left(long long deadline)
{
    long long l = deadline - mono_ms();
    return l > 0 ? (int)l : 0;
}

int http_parse_url(const char *url, char **host, char **port, char **path, char **err)
{
    const char *p, *hs, *he, *slash;
    *host = *port = *path = NULL;
    if (strncasecmp(url, "http://", 7)) {
        *err = xasprintf("%s: only http:// URLs", url);
        return -1;
    }
    p = url + 7;
    slash = p + strcspn(p, "/?#");
    if (memchr(p, '@', (size_t)(slash - p))) {
        *err = xasprintf("%s: no user or password in the URL", url);
        return -1;
    }
    if (*p == '[') {
        hs = p + 1;
        he = memchr(hs, ']', (size_t)(slash - hs));
        if (!he) {
            *err = xasprintf("%s: unclosed [", url);
            return -1;
        }
        p = he + 1;
    } else {
        hs = p;
        he = memchr(p, ':', (size_t)(slash - p));
        if (!he)
            he = slash;
        p = he;
    }
    if (he == hs) {
        *err = xasprintf("%s: no host", url);
        return -1;
    }
    if (*p == ':') {
        const char *ps = p + 1;
        if (ps == slash || strspn(ps, "0123456789") != (size_t)(slash - ps) || slash - ps > 5) {
            *err = xasprintf("%s: bad port", url);
            return -1;
        }
        *port = xstrndup(ps, (size_t)(slash - ps));
    } else if (p != slash) {
        *err = xasprintf("%s: bad host", url);
        return -1;
    } else {
        *port = xstrdup("80");
    }
    *host = xstrndup(hs, (size_t)(he - hs));
    if (*slash == '/')
        *path = xstrndup(slash, strcspn(slash, "#"));
    else if (*slash == '?')
        *path = xasprintf("/%.*s", (int)strcspn(slash, "#"), slash);
    else
        *path = xstrdup("/");
    for (char *c = *path; *c; c++)
        if ((unsigned char)*c <= ' ') {
            *err = xasprintf("%s: spaces or control characters in the path", url);
            free(*host);
            free(*port);
            free(*path);
            *host = *port = *path = NULL;
            return -1;
        }
    return 0;
}

static const char *find_crlf2(const char *s, size_t n)
{
    for (size_t i = 0; i + 3 < n; i++)
        if (s[i] == '\r' && s[i + 1] == '\n' && s[i + 2] == '\r' && s[i + 3] == '\n')
            return s + i;
    return NULL;
}

/* the value of a header in the head (lines after the status line), or NULL */
static char *header(const char *head, size_t n, const char *name)
{
    size_t nl = strlen(name);
    const char *p = memchr(head, '\n', n), *end = head + n;
    while (p && p < end) {
        const char *line = p + 1, *eol = memchr(line, '\n', (size_t)(end - line));
        if (!eol)
            eol = end;
        if ((size_t)(eol - line) > nl && !strncasecmp(line, name, nl) && line[nl] == ':') {
            const char *v = line + nl + 1;
            const char *ve = eol;
            while (v < ve && (*v == ' ' || *v == '\t'))
                v++;
            while (ve > v && (ve[-1] == '\r' || ve[-1] == ' '))
                ve--;
            return xstrndup(v, (size_t)(ve - v));
        }
        p = eol;
    }
    return NULL;
}

static int dechunk(const char *s, size_t n, sb_t *out)
{
    size_t i = 0;
    for (;;) {
        char *end;
        unsigned long sz;
        const char *eol = memchr(s + i, '\n', n - i);
        if (!eol)
            return -1;
        errno = 0;
        sz = strtoul(s + i, &end, 16);
        if (errno || end == s + i)
            return -1;
        i = (size_t)(eol - s) + 1;
        if (sz == 0)
            return 0;
        if (sz > n - i)
            return -1;
        sb_addn(out, s + i, sz);
        i += sz;
        if (i + 2 <= n && s[i] == '\r' && s[i + 1] == '\n')
            i += 2;
        else if (i + 1 <= n && s[i] == '\n')
            i += 1;
        else
            return -1;
    }
}

int http_parse_response(const char *raw, size_t n, http_resp_t *r, char **err)
{
    const char *hend = find_crlf2(raw, n), *body;
    char *te, *cl;
    size_t blen;
    int major, minor, status;
    memset(r, 0, sizeof *r);
    if (!hend) {
        *err = xstrdup(n ? "the answer has no end of headers" : "no answer");
        return -1;
    }
    if (sscanf(raw, "HTTP/%d.%d %d", &major, &minor, &status) != 3 || status < 100 || status > 999) {
        *err = xstrdup("the answer is not HTTP");
        return -1;
    }
    body = hend + 4;
    blen = n - (size_t)(body - raw);
    te = header(raw, (size_t)(hend - raw), "Transfer-Encoding");
    cl = header(raw, (size_t)(hend - raw), "Content-Length");
    if (te && strcasestr(te, "chunked")) {
        sb_t b = {0};
        if (dechunk(body, blen, &b) < 0) {
            sb_free(&b);
            free(te);
            free(cl);
            *err = xstrdup("the answer's chunks are cut short");
            return -1;
        }
        r->len = b.len;
        r->body = sb_take(&b);
    } else {
        if (cl) {
            size_t want = (size_t)strtoull(cl, NULL, 10);
            if (want > blen) {
                free(te);
                free(cl);
                *err = xasprintf("the answer is cut short (%zu of %zu bytes)", blen, want);
                return -1;
            }
            blen = want;
        }
        r->body = xstrndup(body, blen);
        r->len = blen;
    }
    r->status = status;
    free(te);
    free(cl);
    return 0;
}

static int dial(const char *host, const char *port, long long deadline, char **err)
{
    struct addrinfo hints = {0}, *res = NULL, *ai;
    int fd = -1, r, one = 1;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    r = getaddrinfo(host, port, &hints, &res);
    if (r != 0) {
        *err = xasprintf("%s: %s", host, gai_strerror(r));
        return -1;
    }
    *err = NULL;
    for (ai = res; ai; ai = ai->ai_next) {
        int e = 0;
        socklen_t el = sizeof e;
        fd = socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0)
            continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0 ||
            (errno == EINPROGRESS && io_wait(fd, POLLOUT, left(deadline)) == 0 &&
             getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) == 0 && e == 0))
            break;
        free(*err);
        *err = xasprintf("cannot connect to %s port %s: %s", host, port,
                         e ? strerror(e) : errno == ETIMEDOUT ? "timed out" : strerror(errno));
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd >= 0) {
        free(*err);
        *err = NULL;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    } else if (!*err) {
        *err = xasprintf("cannot connect to %s port %s", host, port);
    }
    return fd;
}

static int send_all(int fd, const char *p, size_t n, long long deadline)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w > 0) {
            p += w;
            n -= (size_t)w;
        } else if (w < 0 && errno == EINTR) {
            continue;
        } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (io_wait(fd, POLLOUT, left(deadline)) < 0)
                return -1;
        } else {
            return -1;
        }
    }
    return 0;
}

int http_request(const char *method, const char *url, const char *headers, const void *body, size_t blen,
                 int timeout_ms, http_resp_t *r, char **err)
{
    char *host = NULL, *port = NULL, *path = NULL, buf[16384];
    long long deadline = mono_ms() + timeout_ms;
    sb_t req = {0}, in = {0};
    int fd, rc = -1;

    memset(r, 0, sizeof *r);
    if (http_parse_url(url, &host, &port, &path, err) < 0)
        return -1;
    fd = dial(host, port, deadline, err);
    if (fd < 0)
        goto out;
    sb_addf(&req, "%s %s HTTP/1.1\r\nHost: %s%s%s%s%s\r\nUser-Agent: cnc\r\nConnection: close\r\n", method, path,
            strchr(host, ':') ? "[" : "", host, strchr(host, ':') ? "]" : "", strcmp(port, "80") ? ":" : "",
            strcmp(port, "80") ? port : "");
    if (body || strcmp(method, "GET"))
        sb_addf(&req, "Content-Length: %zu\r\n", blen);
    if (headers)
        sb_add(&req, headers);
    sb_add(&req, "\r\n");
    if (send_all(fd, req.s, req.len, deadline) < 0 || (blen && send_all(fd, body, blen, deadline) < 0)) {
        *err = xasprintf("%s: %s", url, errno == ETIMEDOUT ? "timed out" : strerror(errno));
        goto out;
    }
    for (;;) {
        ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n > 0) {
            if (in.len < HTTP_MAX)
                sb_addn(&in, buf, (size_t)n);
            /* a complete answer with a length ends here, even if the server keeps the socket */
            {
                const char *he = in.len ? find_crlf2(in.s, in.len) : NULL;
                if (he) {
                    char *cl = header(in.s, (size_t)(he - in.s), "Content-Length");
                    char *te = header(in.s, (size_t)(he - in.s), "Transfer-Encoding");
                    int done = cl && !te && in.len - (size_t)(he + 4 - in.s) >= (size_t)strtoull(cl, NULL, 10);
                    if (te && strcasestr(te, "chunked") && in.len >= 5 && !memcmp(in.s + in.len - 5, "0\r\n\r\n", 5))
                        done = 1;
                    if (!strncmp(method, "HEAD", 4) || (in.len >= 12 && (!strncmp(in.s + 9, "204", 3) ||
                                                                         !strncmp(in.s + 9, "304", 3))))
                        done = 1;
                    free(cl);
                    free(te);
                    if (done)
                        break;
                }
            }
        } else if (n == 0) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (io_wait(fd, POLLIN, left(deadline)) < 0) {
                *err = xasprintf("%s: no answer within %d ms", url, timeout_ms);
                goto out;
            }
        } else {
            *err = xasprintf("%s: %s", url, strerror(errno));
            goto out;
        }
    }
    if (!strncmp(method, "HEAD", 4)) {
        int major, minor;
        if (sscanf(in.s ? in.s : "", "HTTP/%d.%d %d", &major, &minor, &r->status) != 3) {
            *err = xasprintf("%s: the answer is not HTTP", url);
            goto out;
        }
        r->body = xstrdup("");
        rc = 0;
        goto out;
    }
    if (http_parse_response(in.s ? in.s : "", in.len, r, err) < 0) {
        char *e = *err;
        *err = xasprintf("%s: %s", url, e);
        free(e);
        goto out;
    }
    rc = 0;
out:
    if (fd >= 0)
        close(fd);
    sb_free(&req);
    sb_free(&in);
    free(host);
    free(port);
    free(path);
    return rc;
}

void http_resp_free(http_resp_t *r)
{
    free(r->body);
    memset(r, 0, sizeof *r);
}
