/* notify.c - alerts to webhooks (see notify.h) */
#define _GNU_SOURCE
#include "notify.h"
#include "http.h"
#include "sha256.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static char *one_line(const char *s)
{
    char *c = xstrdup(s ? s : "");
    for (char *p = c; *p; p++)
        if (*p == '\n' || *p == '\r' || *p == '\t')
            *p = ' ';
    return c;
}

char *alert_line(const char *cluster, const char *node, const char *host, const char *check, int from, int to,
                 const char *value, const strv_t *lines, int64_t since, int64_t now)
{
    sb_t j = {0};
    char *full = xasprintf("%s.%s", cluster, node), *text, *v = one_line(value), *line;
    sb_add(&j, "{\"node\": ");
    json_str(&j, full);
    sb_add(&j, ", \"host\": ");
    json_str(&j, host);
    sb_add(&j, ", \"check\": ");
    json_str(&j, check);
    sb_addf(&j, ", \"from\": \"%s\", \"to\": \"%s\", \"value\": ", mon_state_name(from), mon_state_name(to));
    json_str(&j, v);
    sb_addf(&j, ", \"since\": %lld, \"time\": %lld", (long long)since, (long long)now);
    if (lines && lines->n) {
        sb_add(&j, ", \"lines\": [");
        for (int i = 0; i < lines->n; i++) {
            if (i)
                sb_add(&j, ", ");
            json_str(&j, lines->v[i]);
        }
        sb_addc(&j, ']');
    }
    sb_addc(&j, '}');
    text = xasprintf("%s %s %s -> %s (%s)", node, check, mon_state_name(from), mon_state_name(to), v);
    line = xasprintf("%s\t%s", text, j.s);
    free(text);
    free(full);
    free(v);
    sb_free(&j);
    return line;
}

static char *queue_dir(const char *store)
{
    return xasprintf("%s/alerts/queue", store);
}

int alertq_save(const alertq_t *q)
{
    sb_t b = {0};
    char *e = one_line(q->error);
    int rc;
    sb_addf(&b, "cnc-alert 1\nnotify %s\nurl %s\nsecret %s\ncluster %s\nattempts %d\nnext %lld\ncreated %lld\nerror %s\n",
            q->notify, q->url, q->secret ? q->secret : "", q->cluster, q->attempts, (long long)q->next,
            (long long)q->created, e);
    for (int i = 0; i < q->alerts.n; i++) {
        char *l = xstrdup(q->alerts.v[i]);
        for (char *p = l; *p; p++)
            if (*p == '\n' || *p == '\r')
                *p = ' ';
        sb_addf(&b, "alert %s\n", l);
        free(l);
    }
    free(e);
    rc = write_file_atomic(q->file, b.s, b.len, 0600);
    sb_free(&b);
    return rc;
}

int alertq_add(const char *store, const char *cluster, const monnotify_t *n, const char *line, int64_t now,
               char **err)
{
    static unsigned seq;
    char *dir = queue_dir(store);
    alertq_t q = {0};
    int rc;
    mkdir(dir, 0750);
    q.file = xasprintf("%s/%lld-%d-%u", dir, (long long)now, (int)getpid(), __atomic_add_fetch(&seq, 1, __ATOMIC_RELAXED));
    q.notify = n->name;
    q.url = n->url;
    q.secret = n->secret;
    q.cluster = (char *)cluster;
    q.created = q.next = now;
    q.error = "";
    strv_push(&q.alerts, xstrdup(line));
    rc = alertq_save(&q);
    if (rc < 0)
        *err = xasprintf("cannot write %s: %s", q.file, strerror(errno));
    strv_free(&q.alerts);
    free(q.file);
    free(dir);
    return rc;
}

static int cmp_name(const void *a, const void *b)
{
    /* created-pid-seq: by created, as numbers */
    long long x = atoll(*(char *const *)a), y = atoll(*(char *const *)b);
    return x < y ? -1 : x > y ? 1 : strcmp(*(char *const *)a, *(char *const *)b);
}

int alertq_list(const char *store, alertq_t **out, int *n)
{
    char *dir = queue_dir(store);
    DIR *d = opendir(dir);
    struct dirent *e;
    strv_t names = {0};
    *out = NULL;
    *n = 0;
    if (!d) {
        free(dir);
        return errno == ENOENT ? 0 : -1;
    }
    while ((e = readdir(d)))
        if (e->d_name[0] >= '0' && e->d_name[0] <= '9' && !strchr(e->d_name, '.'))
            strv_push(&names, xstrdup(e->d_name));
    closedir(d);
    if (names.n)
        qsort(names.v, (size_t)names.n, sizeof(char *), cmp_name);
    for (int i = 0; i < names.n; i++) {
        char *path = xasprintf("%s/%s", dir, names.v[i]), *text = read_file(path, NULL), *save = NULL;
        alertq_t q = {0};
        int good = 0;
        if (!text) {
            free(path);
            continue;
        }
        for (char *l = strtok_r(text, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
            char *sp = strchr(l, ' '), *v = sp ? sp + 1 : (char *)"";
            if (sp)
                *sp = 0;
            if (!strcmp(l, "cnc-alert"))
                good = 1;
            else if (!strcmp(l, "notify"))
                q.notify = xstrdup(v);
            else if (!strcmp(l, "url"))
                q.url = xstrdup(v);
            else if (!strcmp(l, "secret"))
                q.secret = xstrdup(v);
            else if (!strcmp(l, "cluster"))
                q.cluster = xstrdup(v);
            else if (!strcmp(l, "error"))
                q.error = xstrdup(v);
            else if (!strcmp(l, "attempts"))
                q.attempts = atoi(v);
            else if (!strcmp(l, "next"))
                q.next = strtoll(v, NULL, 10);
            else if (!strcmp(l, "created"))
                q.created = strtoll(v, NULL, 10);
            else if (!strcmp(l, "alert"))
                strv_push(&q.alerts, xstrdup(v));
        }
        free(text);
        if (!good || !q.notify || !q.url || !q.cluster || !q.alerts.n) {
            /* not one of ours, or cut short: leave it for a person to look at */
            alertq_t tmp = q;
            tmp.file = path;
            alertq_free(&tmp, 1);
            continue;
        }
        if (!q.secret)
            q.secret = xstrdup("");
        if (!q.error)
            q.error = xstrdup("");
        q.file = path;
        *out = xrealloc(*out, sizeof(alertq_t) * (size_t)(*n + 1));
        (*out)[(*n)++] = q;
    }
    strv_free(&names);
    free(dir);
    return 0;
}

void alertq_free(alertq_t *v, int n)
{
    for (int i = 0; i < n; i++) {
        free(v[i].file);
        free(v[i].notify);
        free(v[i].url);
        free(v[i].secret);
        free(v[i].cluster);
        free(v[i].error);
        strv_free(&v[i].alerts);
    }
}

char *notify_body(const char *cluster, const strv_t *lines, int64_t now)
{
    sb_t b = {0}, text = {0};
    sb_addf(&text, "%s: ", cluster);
    for (int i = 0; i < lines->n; i++) {
        const char *tab = strchr(lines->v[i], '\t');
        if (i)
            sb_add(&text, "; ");
        sb_addn(&text, lines->v[i], tab ? (size_t)(tab - lines->v[i]) : strlen(lines->v[i]));
    }
    sb_add(&b, "{\"cluster\": ");
    json_str(&b, cluster);
    sb_addf(&b, ", \"time\": %lld, \"text\": ", (long long)now);
    json_str(&b, text.s);
    sb_add(&b, ", \"alerts\": [");
    for (int i = 0; i < lines->n; i++) {
        const char *tab = strchr(lines->v[i], '\t');
        if (i)
            sb_add(&b, ", ");
        sb_add(&b, tab ? tab + 1 : "{}");
    }
    sb_add(&b, "]}\n");
    sb_free(&text);
    return sb_take(&b);
}

char *url_site(const char *url)
{
    const char *p = strstr(url, "://");
    size_t n;
    if (!p)
        return xstrdup("?");
    p += 3;
    n = strcspn(p, "/?#");
    return xstrndup(url, (size_t)(p - url) + n);
}

int notify_post(const char *store, const char *url, const char *secret, const char *body, int64_t now, int *status,
                char **err)
{
    sb_t h = {0};
    http_resp_t r;
    int rc;
    *status = 0;
    sb_add(&h, "Content-Type: application/json\r\n");
    if (secret && *secret) {
        char *key = NULL, ts[24], hex[65];
        unsigned char mac[32];
        sb_t msg = {0};
        if (secret_read(store, secret, &key, err) < 0) {
            sb_free(&h);
            return -1;
        }
        snprintf(ts, sizeof ts, "%lld", (long long)now);
        sb_addf(&msg, "%s.", ts);
        sb_add(&msg, body);
        hmac_sha256(key, strlen(key), msg.s, msg.len, mac);
        for (int i = 0; i < 32; i++)
            snprintf(hex + 2 * i, 3, "%02x", mac[i]);
        sb_addf(&h, "X-Cnc-Timestamp: %s\r\nX-Cnc-Signature: sha256=%s\r\n", ts, hex);
        memset(key, 0, strlen(key));
        free(key);
        sb_free(&msg);
    }
    rc = http_request("POST", url, h.s, body, strlen(body), NOTIFY_TIMEOUT_MS, &r, err);
    sb_free(&h);
    if (rc < 0) {
        /* the URL may hold a token: name only its site */
        char *site = url_site(url), *e = *err;
        if (!strncmp(e, url, strlen(url))) {
            *err = xasprintf("%s%s", site, e + strlen(url));
            free(e);
        }
        free(site);
        return -1;
    }
    *status = r.status;
    if (r.status < 200 || r.status > 299) {
        char *b = one_line(r.body);
        if (strlen(b) > 120)
            strcpy(b + 117, "...");
        *err = xasprintf("HTTP %d%s%s", r.status, *b ? ": " : "", b);
        free(b);
        http_resp_free(&r);
        return -1;
    }
    http_resp_free(&r);
    return 0;
}

char *secret_path(const char *store, const char *name)
{
    return xasprintf("%s/secrets/%s", store, name);
}

int secret_read(const char *store, const char *name, char **value, char **err)
{
    char *p;
    size_t n;
    if (!mon_secret_name_ok(name)) {
        *err = xasprintf("bad secret name %s", name);
        return -1;
    }
    p = secret_path(store, name);
    *value = read_file(p, &n);
    if (!*value) {
        *err = errno == ENOENT ? xasprintf("no secret %s: set it with cnc secret set %s", name, name)
                               : xasprintf("cannot read %s: %s", p, strerror(errno));
        free(p);
        return -1;
    }
    free(p);
    while (n && ((*value)[n - 1] == '\n' || (*value)[n - 1] == '\r'))
        (*value)[--n] = 0;
    return 0;
}

int secret_write(const char *store, const char *name, const char *value, char **err)
{
    char *dir = xasprintf("%s/secrets", store), *p;
    int rc;
    if (!mon_secret_name_ok(name)) {
        *err = xasprintf("bad secret name %s: letters, digits and - _ .", name);
        free(dir);
        return -1;
    }
    mkdir(dir, 0700);
    p = secret_path(store, name);
    rc = write_file_atomic(p, value, strlen(value), 0600);
    if (rc < 0)
        *err = xasprintf("cannot write %s: %s", p, strerror(errno));
    free(p);
    free(dir);
    return rc;
}

void alerts_log(const char *store, const char *notify, const char *status, const char *detail)
{
    char *p = xasprintf("%s/alerts/log", store), iso[32], *d = one_line(detail), *rec;
    time_t now = time(NULL);
    struct tm tm;
    struct stat st;
    int fd;
    gmtime_r(&now, &tm);
    strftime(iso, sizeof iso, "%Y-%m-%dT%H:%M:%SZ", &tm);
    if (stat(p, &st) == 0 && st.st_size >= 1 << 20) {
        char *old = xasprintf("%s.1", p);
        rename(p, old);
        free(old);
    }
    fd = open(p, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0640);
    if (fd >= 0) {
        rec = xasprintf("%s\t%s\t%s\t%s\n", iso, notify, status, d);
        if (write(fd, rec, strlen(rec)) < 0) {
            /* it is in the event log as well */
        }
        free(rec);
        close(fd);
    }
    free(d);
    free(p);
}
