/* notify.h - alerts to webhooks: the queue, the body, signing, secrets
 *
 * cnc serve turns a change of state that held for "for" into one alert per
 * notifier that wants it, and appends it to $store/alerts/queue/ (a file per
 * post). A task posts what is due: alerts within 30 s of each other go out as
 * one post, a failed post is tried again after 10 s, 20 s, ... up to 1 h, and
 * one still failing after a day is given up (and logged). So nothing is lost
 * when a hook or the controller is down.
 *
 * The POST body (Content-Type: application/json):
 *
 *   {"cluster": "prod", "time": MS, "text": "prod: web[0] root ok -> crit (93% used)",
 *    "alerts": [{"node": "prod.web[0]", "host": "web-1", "check": "root", "from": "ok",
 *                "to": "crit", "value": "93% used", "since": MS, "time": MS}]}
 *
 * With a secret, X-Cnc-Timestamp carries the time of the post in ms and
 * X-Cnc-Signature "sha256=" and the hex HMAC-SHA256 of TIMESTAMP "." BODY with
 * the secret as key, so the receiver can check it came from cnc and is fresh.
 */
#ifndef CNC_NOTIFY_H
#define CNC_NOTIFY_H

#include "mon.h"
#include "util.h"

#include <stdint.h>

#define NOTIFY_TIMEOUT_MS 10000

typedef struct {
    char *file;
    char *notify, *url, *secret, *cluster, *error;
    int attempts;
    int64_t created, next; /* epoch ms */
    strv_t alerts;         /* "TEXT\tJSON" each */
} alertq_t;

/* one alert as "TEXT\tJSON" */
char *alert_line(const char *cluster, const char *node, const char *host, const char *check, int from, int to,
                 const char *value, const strv_t *lines, int64_t since, int64_t now);
int alertq_add(const char *store, const char *cluster, const monnotify_t *n, const char *line, int64_t now,
               char **err);
int alertq_list(const char *store, alertq_t **out, int *n); /* oldest first */
int alertq_save(const alertq_t *q);
void alertq_free(alertq_t *v, int n);

char *notify_body(const char *cluster, const strv_t *lines, int64_t now);
/* posts the body, signed when secret (a name) is given; 0 on a 2xx answer, else -1 with *err */
int notify_post(const char *store, const char *url, const char *secret, const char *body, int64_t now, int *status,
                char **err);
/* "https://hooks.example.com": a URL without its path, which may hold a token */
char *url_site(const char *url);

char *secret_path(const char *store, const char *name);
int secret_read(const char *store, const char *name, char **value, char **err);
int secret_write(const char *store, const char *name, const char *value, char **err);

/* $store/alerts/log: TIME TAB NOTIFY TAB posted|failed|gave-up TAB DETAIL, moved to log.1 past 1 MiB */
void alerts_log(const char *store, const char *notify, const char *status, const char *detail);

#endif
