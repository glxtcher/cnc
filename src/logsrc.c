/* logsrc.c - a node's log sources: logs.source[NAME] settings, and the usual ones of its layers */
#include "logsrc.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

/* what a layer usually writes, on Debian-like systems; a setting overrides any field */
static const struct {
    const char *layer, *name, *path, *journal, *format;
} DEFAULTS[] = {
    {"nginx", "nginx-access", "/var/log/nginx/access.log", NULL, "nginx"},
    {"nginx", "nginx-error", "/var/log/nginx/error.log", NULL, "iso"},
    {"haproxy", "haproxy", "/var/log/haproxy.log", NULL, "haproxy"},
    {"front", "haproxy", "/var/log/haproxy.log", NULL, "haproxy"},
    {"varnish", "varnish", NULL, "varnish.service", NULL},
    {"redis", "redis", "/var/log/redis/redis-server.log", NULL, "redis"},
    {"mysql", "mysql", "/var/log/mysql/error.log", NULL, "mysql"},
    {"opensearch", "opensearch", "/var/log/opensearch/*.log", NULL, "opensearch"},
    {"elasticsearch", "elasticsearch", "/var/log/elasticsearch/*.log", NULL, "elasticsearch"},
    {"php", "php-fpm", NULL, "php-fpm.service", NULL},
    {"sshd", "sshd", NULL, "ssh.service", NULL},
    {"docker", "docker", NULL, "docker.service", NULL},
};

static logsrc_t *get(logsrc_t **v, int *n, const char *name)
{
    for (int i = 0; i < *n; i++)
        if (!strcmp((*v)[i].name, name))
            return &(*v)[i];
    *v = xrealloc(*v, sizeof(logsrc_t) * (size_t)(*n + 1));
    memset(&(*v)[*n], 0, sizeof(logsrc_t));
    (*v)[*n].name = xstrdup(name);
    return &(*v)[(*n)++];
}

static void set(char **field, const char *value)
{
    free(*field);
    *field = value ? xstrdup(value) : NULL;
}

static int cmp(const void *a, const void *b)
{
    return strcmp(((const logsrc_t *)a)->name, ((const logsrc_t *)b)->name);
}

static void drop(logsrc_t *s)
{
    free(s->name);
    free(s->path);
    free(s->journal);
    free(s->format);
    free(s->service);
    free(s->tz);
    free(s->redact);
}

int logsrc_list(const kvlist_t *state, logsrc_t **out)
{
    logsrc_t *v = NULL;
    int n = 0;
    strv_t off = {0};

    /* the layers this node has */
    for (size_t d = 0; d < sizeof DEFAULTS / sizeof *DEFAULTS; d++) {
        size_t ll = strlen(DEFAULTS[d].layer);
        int has = 0;
        for (int i = 0; i < state->n && !has; i++) {
            const char *p = state->v[i].path;
            has = !strncmp(p, DEFAULTS[d].layer, ll) && (p[ll] == '.' || p[ll] == '[');
        }
        if (has) {
            logsrc_t *s = get(&v, &n, DEFAULTS[d].name);
            set(&s->path, DEFAULTS[d].path);
            set(&s->journal, DEFAULTS[d].journal);
            set(&s->format, DEFAULTS[d].format);
            s->from_layer = 1;
        }
    }
    /* logs.source[NAME].FIELD */
    for (int i = 0; i < state->n; i++) {
        const char *p = state->v[i].path, *val = state->v[i].value, *close, *field;
        char *name;
        logsrc_t *s;
        if (strncmp(p, "logs.source[", 12) || !(close = strchr(p + 12, ']')) || close[1] != '.')
            continue;
        name = xstrndup(p + 12, (size_t)(close - p - 12));
        field = close + 2;
        s = get(&v, &n, name);
        if (!strcmp(field, "path")) {
            set(&s->path, val);
            set(&s->journal, NULL);
        } else if (!strcmp(field, "journal")) {
            set(&s->journal, val);
            set(&s->path, NULL);
        } else if (!strcmp(field, "format")) {
            set(&s->format, val);
        } else if (!strcmp(field, "service")) {
            set(&s->service, val);
        } else if (!strcmp(field, "tz")) {
            set(&s->tz, val);
        } else if (!strcmp(field, "redact")) {
            set(&s->redact, val);
        } else if (!strcmp(field, "off") && (!strcmp(val, "yes") || !strcmp(val, "true") || !strcmp(val, "on"))) {
            strv_push(&off, xstrdup(name));
        }
        s->from_layer = 0;
        free(name);
    }
    /* turned off, or naming nothing to read */
    for (int i = 0; i < n;) {
        if (strv_find(&off, v[i].name) >= 0 || (!v[i].path && !v[i].journal)) {
            drop(&v[i]);
            v[i] = v[--n];
        } else {
            if (!v[i].service) {
                size_t dash = strcspn(v[i].name, "-");
                v[i].service = xstrndup(v[i].name, dash);
            }
            i++;
        }
    }
    strv_free(&off);
    if (n)
        qsort(v, (size_t)n, sizeof *v, cmp);
    *out = v;
    return n;
}

void logsrc_free(logsrc_t *s, int n)
{
    for (int i = 0; i < n; i++)
        drop(&s[i]);
    free(s);
}

char *logsrc_target(const logsrc_t *s)
{
    return s->journal ? xasprintf("journal:%s", s->journal) : xstrdup(s->path);
}
