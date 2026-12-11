/* ctl.c - the command line talks to "cnc serve" over a unix socket */
#include "ctl.h"
#include "io.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

char *ctl_path(const char *store)
{
    return xasprintf("%s/serve.sock", store);
}

static int io_all(int fd, uint8_t *p, size_t n, int writing)
{
    while (n) {
        ssize_t r = writing ? write(fd, p, n) : read(fd, p, n);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            if ((errno == EAGAIN || errno == EWOULDBLOCK) && io_wait(fd, writing ? POLLOUT : POLLIN, -1) == 0)
                continue;
            return -1;
        }
        if (r == 0)
            return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

int ctl_write(int fd, const uint8_t *buf, size_t len)
{
    uint8_t l[4] = {(uint8_t)(len >> 24), (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len};
    if (len > CTL_MAXFRAME || io_all(fd, l, 4, 1) < 0)
        return -1;
    return io_all(fd, (uint8_t *)buf, len, 1);
}

int ctl_read(int fd, uint8_t **buf, size_t *len)
{
    uint8_t l[4];
    size_t n;
    *buf = NULL;
    if (io_all(fd, l, 4, 0) < 0)
        return -1;
    n = (size_t)l[0] << 24 | (size_t)l[1] << 16 | (size_t)l[2] << 8 | l[3];
    if (n > CTL_MAXFRAME)
        return -1;
    *buf = xmalloc(n + 1);
    if (io_all(fd, *buf, n, 0) < 0) {
        free(*buf);
        *buf = NULL;
        return -1;
    }
    (*buf)[n] = 0;
    *len = n;
    return 0;
}

static int ctl_connect(const char *store, char **err)
{
    struct sockaddr_un a;
    char *p = ctl_path(store);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    if (strlen(p) >= sizeof a.sun_path) {
        *err = xasprintf("%s: path too long for a unix socket", p);
        goto fail;
    }
    strcpy(a.sun_path, p);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        *err = xasprintf("cnc serve is not running (%s: %s)", p, strerror(errno));
        goto fail;
    }
    free(p);
    return fd;
fail:
    if (fd >= 0)
        close(fd);
    free(p);
    return -1;
}

static int roundtrip(const char *store, const tlv_t *req, uint8_t **ans, size_t *alen, char **err)
{
    int fd = ctl_connect(store, err);
    if (fd < 0)
        return -1;
    if (ctl_write(fd, req->buf, req->len) < 0 || ctl_read(fd, ans, alen) < 0) {
        *err = xstrdup("cnc serve hung up");
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

int ctl_call(const char *store, const char *group, int index, uint8_t type, const tlv_t *body, msg_t *reply,
             char **err)
{
    tlv_t t = {0};
    uint8_t *ans = NULL;
    size_t alen = 0;
    char *st;
    int rc = -1;

    memset(reply, 0, sizeof *reply);
    tlv_add_str(&t, 1, "call");
    tlv_add_str(&t, 2, group);
    tlv_add_u32(&t, 3, (uint32_t)index);
    tlv_add_u32(&t, 4, type);
    tlv_add(&t, 5, body ? body->buf : NULL, body ? body->len : 0);
    if (roundtrip(store, &t, &ans, &alen, err) == 0) {
        st = tlv_get_str(ans, alen, 1, 0);
        if (st && !strcmp(st, "ok")) {
            const uint8_t *v;
            size_t vl;
            reply->type = (uint8_t)tlv_get_u32(ans, alen, 2, 0);
            if (tlv_get(ans, alen, 3, 0, &v, &vl) == 0) {
                reply->body = xmalloc(vl + 1);
                memcpy(reply->body, v, vl);
                reply->body[vl] = 0;
                reply->len = vl;
            }
            rc = 0;
        } else {
            char *e = tlv_get_str(ans, alen, 3, 0);
            *err = e ? e : xstrdup("cnc serve: error");
        }
        free(st);
    }
    free(ans);
    tlv_free(&t);
    return rc;
}

int ctl_online(const char *store, strv_t *nodes)
{
    tlv_t t = {0};
    uint8_t *ans = NULL;
    size_t alen = 0;
    char *err = NULL;
    int rc = -1;

    tlv_add_str(&t, 1, "online");
    if (roundtrip(store, &t, &ans, &alen, &err) == 0) {
        for (int i = 0;; i++) {
            char *n = tlv_get_str(ans, alen, 4, i);
            if (!n)
                break;
            strv_push(nodes, n);
        }
        rc = 0;
    }
    free(err);
    free(ans);
    tlv_free(&t);
    return rc;
}
