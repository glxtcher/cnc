/* http.h - a small HTTP/1.1 client: one request per connection, http:// only
 *
 * Used by http checks on the node and by the webhook notifier. The socket is
 * non-blocking and waits in io_wait, so it works in a plain thread and in a
 * libtp task alike. The whole exchange must finish within timeout_ms.
 */
#ifndef CNC_HTTP_H
#define CNC_HTTP_H

#include <stddef.h>

typedef struct {
    int status;
    char *body; /* NUL-terminated; chunked transfer decoded */
    size_t len;
} http_resp_t;

/* headers: extra "Name: value\r\n" lines, or NULL. 0 with *r filled, -1 with *err */
int http_request(const char *method, const char *url, const char *headers, const void *body, size_t blen,
                 int timeout_ms, http_resp_t *r, char **err);
void http_resp_free(http_resp_t *r);

/* http://HOST[:PORT][/PATH]; [V6] hosts too. 0 ok, -1 with *err */
int http_parse_url(const char *url, char **host, char **port, char **path, char **err);
/* a whole response as read up to EOF; 0 ok, -1 with *err */
int http_parse_response(const char *raw, size_t n, http_resp_t *r, char **err);

#endif
