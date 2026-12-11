/* agents.c - what the controller keeps about agents, next to the journal */
#include "agents.h"
#include "noise.h"
#include "../vendor/monocypher/monocypher.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int mkdir_p2(const char *store, const char *sub, char **err)
{
    char *d = xasprintf("%s/%s", store, sub);
    char *slash = strchr(d + strlen(store) + 1, '/');
    if (slash) {
        *slash = 0;
        if (mkdir(d, 0700) < 0 && errno != EEXIST)
            goto fail;
        *slash = '/';
    }
    if (mkdir(d, 0700) < 0 && errno != EEXIST)
        goto fail;
    free(d);
    return 0;
fail:
    *err = xasprintf("cannot create %s: %s", d, strerror(errno));
    free(d);
    return -1;
}

static int read_hex_file(const char *path, uint8_t *out, size_t n)
{
    char *s = read_file(path, NULL);
    int rc;
    if (!s)
        return -1;
    rc = strlen(s) >= 2 * n ? hex_decode(s, out, n) : -1;
    crypto_wipe(s, strlen(s));
    free(s);
    return rc;
}

static int write_hex_file(const char *path, const uint8_t *in, size_t n, int mode)
{
    char *s = xmalloc(2 * n + 2);
    int rc;
    hex_encode(in, n, s);
    strcat(s, "\n");
    rc = write_file_atomic(path, s, 2 * n + 1, mode);
    crypto_wipe(s, 2 * n + 2);
    free(s);
    return rc;
}

int controller_key(const char *store, uint8_t priv[32], uint8_t pub[32], int create, char **err)
{
    char *kp = xasprintf("%s/keys/controller.key", store);
    char *pp = xasprintf("%s/keys/controller.pub", store);
    int rc = -1;

    if (read_hex_file(kp, priv, 32) == 0) {
        noise_pubkey(priv, pub);
        rc = 0;
    } else if (access(kp, F_OK) == 0) {
        *err = xasprintf("%s: not a key (64 hex digits)", kp);
    } else if (!create) {
        *err = xasprintf("no controller key yet (%s); 'cnc enroll' or 'cnc serve' makes one", kp);
    } else if (mkdir_p2(store, "keys", err) == 0) {
        noise_keypair(priv, pub);
        if (write_hex_file(kp, priv, 32, 0600) < 0 || write_hex_file(pp, pub, 32, 0644) < 0)
            *err = xasprintf("cannot write %s: %s", kp, strerror(errno));
        else
            rc = 0;
    }
    free(kp);
    free(pp);
    return rc;
}

char *agent_file(const char *store, const char *group, int index, const char *ext)
{
    return xasprintf("%s/agents/%s.%d.%s", store, group, index, ext);
}

/* ---- enrollment tokens ---- */

void token_format(const uint8_t id[8], const uint8_t psk[32], char out[81])
{
    hex_encode(id, 8, out);
    hex_encode(psk, 32, out + 16);
}

int token_parse(const char *s, uint8_t id[8], uint8_t psk[32])
{
    char idh[17];
    if (strlen(s) != 80)
        return -1;
    memcpy(idh, s, 16);
    idh[16] = 0;
    return hex_decode(idh, id, 8) < 0 || hex_decode(s + 16, psk, 32) < 0 ? -1 : 0;
}

static char *token_path(const char *store, const uint8_t id[8])
{
    char h[17];
    hex_encode(id, 8, h);
    return xasprintf("%s/keys/tokens/%s", store, h);
}

/* expired tokens are of no use to anyone: remove them */
static void token_prune(const char *store)
{
    char *dir = xasprintf("%s/keys/tokens", store);
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        uint8_t id[8], psk[32];
        char *g = NULL;
        int idx;
        if (strlen(e->d_name) != 16 || hex_decode(e->d_name, id, 8) < 0)
            continue;
        if (token_lookup(store, id, psk, &g, &idx) < 0) {
            char *p = xasprintf("%s/%s", dir, e->d_name);
            unlink(p);
            free(p);
        }
        crypto_wipe(psk, sizeof psk);
        free(g);
    }
    if (d)
        closedir(d);
    free(dir);
}

int token_create(const char *store, const char *group, int index, int ttl, uint8_t id[8], uint8_t psk[32],
                 char **err)
{
    char *path, psk_hex[65], *body;
    int rc;

    if (mkdir_p2(store, "keys/tokens", err) < 0)
        return -1;
    token_prune(store);
    noise_random(id, 8);
    noise_random(psk, 32);
    hex_encode(psk, 32, psk_hex);
    path = token_path(store, id);
    body = xasprintf("psk %s\nnode %s %d\nexpires %ld\n", psk_hex, group, index, (long)time(NULL) + ttl);
    rc = write_file_atomic(path, body, strlen(body), 0600);
    if (rc < 0)
        *err = xasprintf("cannot write %s: %s", path, strerror(errno));
    crypto_wipe(body, strlen(body));
    crypto_wipe(psk_hex, sizeof psk_hex);
    free(body);
    free(path);
    return rc;
}

int token_lookup(const char *store, const uint8_t id[8], uint8_t psk[32], char **group, int *index)
{
    char *path = token_path(store, id), *s = read_file(path, NULL), *line, *save = NULL;
    int have_psk = 0, rc = -1;
    long expires = 0;

    free(path);
    *group = NULL;
    if (!s)
        return -1;
    for (line = strtok_r(s, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (!strncmp(line, "psk ", 4))
            have_psk = hex_decode(line + 4, psk, 32) == 0;
        else if (!strncmp(line, "expires ", 8))
            expires = strtol(line + 8, NULL, 10);
        else if (!strncmp(line, "node ", 5)) {
            char *sp = strrchr(line + 5, ' ');
            if (sp && is_int(sp + 1)) {
                free(*group);
                *group = xstrndup(line + 5, (size_t)(sp - line - 5));
                *index = atoi(sp + 1);
            }
        }
    }
    if (have_psk && *group && time(NULL) < expires)
        rc = 0;
    crypto_wipe(s, strlen(s));
    free(s);
    if (rc < 0) {
        free(*group);
        *group = NULL;
        crypto_wipe(psk, 32);
    }
    return rc;
}

int token_claim(const char *store, const uint8_t id[8])
{
    char *path = token_path(store, id);
    char *used = xasprintf("%s.used", path);
    int rc = rename(path, used); /* atomic: of two agents with one token, one wins */
    if (rc == 0)
        unlink(used);
    free(path);
    free(used);
    return rc;
}

/* ---- agent keys ---- */

int agent_key_save(const char *store, const char *group, int index, const uint8_t pub[32], char **err)
{
    char *path;
    if (mkdir_p2(store, "agents", err) < 0)
        return -1;
    path = agent_file(store, group, index, "pub");
    if (write_hex_file(path, pub, 32, 0644) < 0) {
        *err = xasprintf("cannot write %s: %s", path, strerror(errno));
        free(path);
        return -1;
    }
    free(path);
    return 0;
}

int agent_key(const char *store, const char *group, int index, uint8_t pub[32])
{
    char *path = agent_file(store, group, index, "pub");
    int rc = read_hex_file(path, pub, 32);
    free(path);
    return rc;
}

int agent_find(const char *store, const uint8_t pub[32], char **group, int *index)
{
    char *dir = xasprintf("%s/agents", store);
    DIR *d = opendir(dir);
    struct dirent *e;
    int rc = -1;

    free(dir);
    if (!d)
        return -1;
    while (rc < 0 && (e = readdir(d))) {
        size_t l = strlen(e->d_name);
        char *name, *dot;
        uint8_t k[32];
        if (l < 7 || strcmp(e->d_name + l - 4, ".pub"))
            continue;
        name = xstrndup(e->d_name, l - 4);
        dot = strrchr(name, '.');
        if (dot && is_int(dot + 1)) {
            *dot = 0;
            if (agent_key(store, name, atoi(dot + 1), k) == 0 && crypto_verify32(k, pub) == 0) {
                *group = xstrdup(name);
                *index = atoi(dot + 1);
                rc = 0;
            }
        }
        free(name);
    }
    closedir(d);
    return rc;
}

/* ---- facts ---- */

int fact_ok(const char *path, const char *value)
{
    if (!*path || strlen(path) > 200 || strlen(value) > 4096)
        return 0;
    for (const char *p = path; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || strchr("._-", *p)))
            return 0;
    if (path[0] == '.' || path[strlen(path) - 1] == '.' || strstr(path, ".."))
        return 0;
    /* a value is used as is: nothing that reads as a reference or a template */
    if (strchr(value, '\n') || value[0] == '@' || strstr(value, "{{"))
        return 0;
    return 1;
}

int facts_read(const char *path, strv_t *paths, strv_t *values)
{
    char *s = read_file(path, NULL), *line, *save = NULL;
    if (!s)
        return -1;
    for (line = strtok_r(s, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *eq = strstr(line, " = ");
        if (!eq || line[0] == '#')
            continue;
        *eq = 0;
        strv_push(paths, xstrdup(trim(line)));
        strv_push(values, xstrdup(eq + 3));
    }
    free(s);
    return 0;
}

char *facts_format(const strv_t *paths, const strv_t *values)
{
    sb_t b = {0};
    for (int i = 0; i < paths->n; i++)
        sb_addf(&b, "%s = %s\n", paths->v[i], values->v[i]);
    return sb_take(&b);
}

void facts_attach(cluster_t *c, const char *store)
{
    for (int i = 0; i < c->nnodes; i++) {
        node_t *n = &c->nodes[i];
        char *path = agent_file(store, n->group, n->index, "facts");
        strv_free(&n->fact_paths);
        strv_free(&n->fact_values);
        facts_read(path, &n->fact_paths, &n->fact_values);
        free(path);
    }
}
