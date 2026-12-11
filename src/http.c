/* http.c - a small HTTP/1.1 client, with TLS through a dlopen'd libssl (see http.h) */
#define _GNU_SOURCE
#include "http.h"
#include "io.h"
#include "util.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dlfcn.h>
#include <pthread.h>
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

typedef struct {
    int fd;
    void *ctx, *ssl; /* SSL_CTX, SSL: with TLS */
} hconn_t;

/* ---- TLS: OpenSSL's libssl, opened with dlopen when an https:// URL needs it ----
 *
 * The node and the controller need no TLS library to build or run; without
 * libssl an https:// URL fails with a clear error. Certificates are checked
 * against the system's store (or CNC_CA_FILE), and the name or address in the
 * URL against the certificate.
 */
typedef struct ssl_st SSL;
typedef struct ssl_ctx_st SSL_CTX;

static struct {
    int tried, ok;
    char err[256];
    const void *(*TLS_client_method)(void);
    SSL_CTX *(*SSL_CTX_new)(const void *);
    void (*SSL_CTX_free)(SSL_CTX *);
    int (*SSL_CTX_set_default_verify_paths)(SSL_CTX *);
    int (*SSL_CTX_load_verify_locations)(SSL_CTX *, const char *, const char *);
    void (*SSL_CTX_set_verify)(SSL_CTX *, int, void *);
    long (*SSL_CTX_ctrl)(SSL_CTX *, int, long, void *);
    SSL *(*SSL_new)(SSL_CTX *);
    void (*SSL_free)(SSL *);
    int (*SSL_set_fd)(SSL *, int);
    long (*SSL_ctrl)(SSL *, int, long, void *);
    int (*SSL_set1_host)(SSL *, const char *);
    void *(*SSL_get0_param)(SSL *);
    int (*X509_VERIFY_PARAM_set1_ip_asc)(void *, const char *);
    int (*SSL_connect)(SSL *);
    int (*SSL_read)(SSL *, void *, int);
    int (*SSL_write)(SSL *, const void *, int);
    int (*SSL_get_error)(const SSL *, int);
    int (*SSL_shutdown)(SSL *);
    long (*SSL_get_verify_result)(const SSL *);
    const char *(*X509_verify_cert_error_string)(long);
    unsigned long (*ERR_get_error)(void);
    void (*ERR_error_string_n)(unsigned long, char *, size_t);
} ossl;

static pthread_mutex_t ossl_lock = PTHREAD_MUTEX_INITIALIZER;

#define SSL_ERROR_WANT_READ 2
#define SSL_ERROR_WANT_WRITE 3
#define SSL_ERROR_SYSCALL 5
#define SSL_ERROR_ZERO_RETURN 6
#define SSL_VERIFY_PEER 1
#define SSL_CTRL_SET_TLSEXT_HOSTNAME 55
#define SSL_CTRL_SET_MIN_PROTO_VERSION 123
#define TLS1_2_VERSION 0x0303

static int ossl_load(char **err)
{
    pthread_mutex_lock(&ossl_lock);
    if (!ossl.tried) {
        const char *names[] = {"libssl.so.3", "libssl.so", NULL};
        void *h = NULL;
        ossl.tried = 1;
        for (int i = 0; names[i] && !h; i++)
            h = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            snprintf(ossl.err, sizeof ossl.err, "https needs OpenSSL's libssl (libssl.so.3), which is not installed");
        } else {
#define SYM(n)                                                                                                   \
    if (!(*(void **)&ossl.n = dlsym(h, #n))) {                                                                   \
        snprintf(ossl.err, sizeof ossl.err, "libssl has no %s: https needs OpenSSL 1.1 or later", #n);          \
        goto done;                                                                                               \
    }
            SYM(TLS_client_method)
            SYM(SSL_CTX_new)
            SYM(SSL_CTX_free)
            SYM(SSL_CTX_set_default_verify_paths)
            SYM(SSL_CTX_load_verify_locations)
            SYM(SSL_CTX_set_verify)
            SYM(SSL_CTX_ctrl)
            SYM(SSL_new)
            SYM(SSL_free)
            SYM(SSL_set_fd)
            SYM(SSL_ctrl)
            SYM(SSL_set1_host)
            SYM(SSL_get0_param)
            SYM(X509_VERIFY_PARAM_set1_ip_asc)
            SYM(SSL_connect)
            SYM(SSL_read)
            SYM(SSL_write)
            SYM(SSL_get_error)
            SYM(SSL_shutdown)
            SYM(SSL_get_verify_result)
            SYM(X509_verify_cert_error_string)
            SYM(ERR_get_error)
            SYM(ERR_error_string_n)
#undef SYM
            ossl.ok = 1;
        }
    }
done:
    pthread_mutex_unlock(&ossl_lock);
    if (!ossl.ok)
        *err = xstrdup(ossl.err);
    return ossl.ok ? 0 : -1;
}

static char *ossl_why(SSL *ssl, const char *what)
{
    long v = ossl.SSL_get_verify_result(ssl);
    unsigned long e = ossl.ERR_get_error();
    char buf[256];
    if (v != 0)
        return xasprintf("%s: certificate verify failed: %s", what, ossl.X509_verify_cert_error_string(v));
    if (e) {
        ossl.ERR_error_string_n(e, buf, sizeof buf);
        return xasprintf("%s: %s", what, buf);
    }
    return xasprintf("%s: %s", what, errno ? strerror(errno) : "the connection closed");
}

/* one wait for whatever OpenSSL needs; 0 to try again, -1 timed out */
static int ossl_wait(hconn_t *c, int r, long long deadline)
{
    int e = ossl.SSL_get_error(c->ssl, r);
    if (e == SSL_ERROR_WANT_READ)
        return io_wait(c->fd, POLLIN, left(deadline));
    if (e == SSL_ERROR_WANT_WRITE)
        return io_wait(c->fd, POLLOUT, left(deadline));
    return -2;
}

static int is_ip(const char *h)
{
    struct in6_addr a6;
    struct in_addr a4;
    return inet_pton(AF_INET, h, &a4) == 1 || inet_pton(AF_INET6, h, &a6) == 1;
}

static int tls_start(hconn_t *c, const char *host, long long deadline, char **err)
{
    const char *ca = getenv("CNC_CA_FILE");
    int r;
    if (ossl_load(err) < 0)
        return -1;
    c->ctx = ossl.SSL_CTX_new(ossl.TLS_client_method());
    if (!c->ctx) {
        *err = xstrdup("cannot start TLS");
        return -1;
    }
    ossl.SSL_CTX_ctrl(c->ctx, SSL_CTRL_SET_MIN_PROTO_VERSION, TLS1_2_VERSION, NULL);
    ossl.SSL_CTX_set_verify(c->ctx, SSL_VERIFY_PEER, NULL);
    if (ca && *ca ? ossl.SSL_CTX_load_verify_locations(c->ctx, ca, NULL) != 1
                  : ossl.SSL_CTX_set_default_verify_paths(c->ctx) != 1) {
        *err = xasprintf("cannot load the certificates to check against%s%s", ca && *ca ? " from " : "",
                         ca && *ca ? ca : "");
        return -1;
    }
    c->ssl = ossl.SSL_new(c->ctx);
    if (!c->ssl || ossl.SSL_set_fd(c->ssl, c->fd) != 1) {
        *err = xstrdup("cannot start TLS");
        return -1;
    }
    if (is_ip(host)) {
        ossl.X509_VERIFY_PARAM_set1_ip_asc(ossl.SSL_get0_param(c->ssl), host);
    } else {
        ossl.SSL_ctrl(c->ssl, SSL_CTRL_SET_TLSEXT_HOSTNAME, 0, (void *)host);
        ossl.SSL_set1_host(c->ssl, host);
    }
    for (;;) {
        errno = 0;
        r = ossl.SSL_connect(c->ssl);
        if (r == 1)
            return 0;
        r = ossl_wait(c, r, deadline);
        if (r == -1) {
            *err = xasprintf("TLS with %s: timed out", host);
            return -1;
        }
        if (r < 0) {
            char *w = xasprintf("TLS with %s", host);
            *err = ossl_why(c->ssl, w);
            free(w);
            return -1;
        }
    }
}

int http_parse_url(const char *url, int *tls, char **host, char **port, char **path, char **err)
{
    const char *p, *hs, *he, *slash;
    *host = *port = *path = NULL;
    if (!strncasecmp(url, "http://", 7)) {
        *tls = 0;
        p = url + 7;
    } else if (!strncasecmp(url, "https://", 8)) {
        *tls = 1;
        p = url + 8;
    } else {
        *err = xasprintf("%s: only http:// and https:// URLs", url);
        return -1;
    }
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
        *port = xstrdup(*tls ? "443" : "80");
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

static int hc_send(hconn_t *c, const char *p, size_t n, long long deadline)
{
    while (n) {
        if (c->ssl) {
            int w = ossl.SSL_write(c->ssl, p, n > 1 << 30 ? 1 << 30 : (int)n), r;
            if (w > 0) {
                p += w;
                n -= (size_t)w;
                continue;
            }
            r = ossl_wait(c, w, deadline);
            if (r == -2)
                errno = EPIPE;
            if (r < 0)
                return -1;
            continue;
        }
        ssize_t w = send(c->fd, p, n, MSG_NOSIGNAL);
        if (w > 0) {
            p += w;
            n -= (size_t)w;
        } else if (w < 0 && errno == EINTR) {
            continue;
        } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (io_wait(c->fd, POLLOUT, left(deadline)) < 0)
                return -1;
        } else {
            return -1;
        }
    }
    return 0;
}

/* like recv: >0 bytes, 0 the end, -1 with errno (EAGAIN: wait first, as *want says) */
static ssize_t hc_recv(hconn_t *c, char *buf, size_t n, short *want)
{
    *want = POLLIN;
    if (c->ssl) {
        int r = ossl.SSL_read(c->ssl, buf, (int)n), e;
        if (r > 0)
            return r;
        e = ossl.SSL_get_error(c->ssl, r);
        if (e == SSL_ERROR_ZERO_RETURN || (e == SSL_ERROR_SYSCALL && r == 0))
            return 0; /* a server that closes without close_notify: HTTP's lengths tell a cut */
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
            *want = e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT;
            errno = EAGAIN;
            return -1;
        }
        errno = EPROTO;
        return -1;
    }
    return recv(c->fd, buf, n, 0);
}

static void hc_close(hconn_t *c)
{
    if (c->ssl) {
        ossl.SSL_shutdown(c->ssl);
        ossl.SSL_free(c->ssl);
    }
    if (c->ctx)
        ossl.SSL_CTX_free(c->ctx);
    if (c->fd >= 0)
        close(c->fd);
    memset(c, 0, sizeof *c);
    c->fd = -1;
}

int http_request(const char *method, const char *url, const char *headers, const void *body, size_t blen,
                 int timeout_ms, http_resp_t *r, char **err)
{
    char *host = NULL, *port = NULL, *path = NULL, buf[16384];
    long long deadline = mono_ms() + timeout_ms;
    sb_t req = {0}, in = {0};
    hconn_t c = {-1, NULL, NULL};
    int rc = -1, tls;
    const char *defport;

    memset(r, 0, sizeof *r);
    if (http_parse_url(url, &tls, &host, &port, &path, err) < 0)
        return -1;
    defport = tls ? "443" : "80";
    c.fd = dial(host, port, deadline, err);
    if (c.fd < 0)
        goto out;
    if (tls && tls_start(&c, host, deadline, err) < 0)
        goto out;
    sb_addf(&req, "%s %s HTTP/1.1\r\nHost: %s%s%s%s%s\r\nUser-Agent: cnc\r\nConnection: close\r\n", method, path,
            strchr(host, ':') ? "[" : "", host, strchr(host, ':') ? "]" : "", strcmp(port, defport) ? ":" : "",
            strcmp(port, defport) ? port : "");
    if (body || strcmp(method, "GET"))
        sb_addf(&req, "Content-Length: %zu\r\n", blen);
    if (headers)
        sb_add(&req, headers);
    sb_add(&req, "\r\n");
    if (hc_send(&c, req.s, req.len, deadline) < 0 || (blen && hc_send(&c, body, blen, deadline) < 0)) {
        *err = xasprintf("%s: %s", url, errno == ETIMEDOUT ? "timed out" : strerror(errno));
        goto out;
    }
    for (;;) {
        short want;
        ssize_t n = hc_recv(&c, buf, sizeof buf, &want);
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
            if (io_wait(c.fd, want, left(deadline)) < 0) {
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
    hc_close(&c);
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
