/* backup.c - a cluster's store as one file, and back */
#include "backup.h"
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

/* what goes in: single files, and directories taken whole */
static const char *const FILES[] = {"journal", "keys/controller.key", "keys/controller.pub", "events.1", "events"};
static const char *const DIRS[] = {"agents", "nodes", "blobs", "secrets"};

static int add_file(sb_t *b, const char *dir, const char *rel, int *nfiles, char **err)
{
    char *full = xasprintf("%s/%s", dir, rel), *data, sum[65];
    struct stat st;
    size_t len;

    if (stat(full, &st) < 0 || !S_ISREG(st.st_mode)) {
        free(full);
        return 0; /* not there: nothing to keep */
    }
    data = read_file(full, &len);
    if (!data) {
        *err = xasprintf("cannot read %s: %s", full, strerror(errno));
        free(full);
        return -1;
    }
    sha256_hex(data, len, sum);
    sb_addf(b, "file\t%s\t%o\t%zu\t%s\n", rel, (unsigned)(st.st_mode & 0777), len, sum);
    sb_addn(b, data, len);
    sb_addc(b, '\n');
    (*nfiles)++;
    free(data);
    free(full);
    return 0;
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int add_dir(sb_t *b, const char *dir, const char *rel, int *nfiles, char **err)
{
    char *full = xasprintf("%s/%s", dir, rel);
    DIR *d = opendir(full);
    struct dirent *e;
    strv_t names = {0};
    int rc = 0;

    free(full);
    if (!d)
        return 0;
    while ((e = readdir(d)))
        if (e->d_name[0] != '.')
            strv_push(&names, xstrdup(e->d_name));
    closedir(d);
    if (names.n)
        qsort(names.v, (size_t)names.n, sizeof(char *), cmp_str);
    for (int i = 0; i < names.n && rc == 0; i++) {
        char *r = xasprintf("%s/%s", rel, names.v[i]), *f = xasprintf("%s/%s", dir, r);
        struct stat st;
        if (stat(f, &st) == 0 && S_ISDIR(st.st_mode))
            rc = add_dir(b, dir, r, nfiles, err);
        else
            rc = add_file(b, dir, r, nfiles, err);
        free(r);
        free(f);
    }
    strv_free(&names);
    return rc;
}

char *backup_make(const char *dir, const journal_t *j, const char *cluster, const char *snapshot, size_t *len,
                  int *nfiles, char **err)
{
    sb_t b = {0};
    char sum[65], when[32];
    time_t now = time(NULL);
    struct tm tm;

    *nfiles = 0;
    gmtime_r(&now, &tm);
    strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &tm);
    sb_addf(&b, "cnc-backup 1\t%s\t%d\t%s\t%s\n", cluster, j->n, j->n ? j->r[j->n - 1].hash : "-", when);
    for (size_t i = 0; i < sizeof FILES / sizeof *FILES; i++)
        if (add_file(&b, dir, FILES[i], nfiles, err) < 0)
            goto fail;
    for (size_t i = 0; i < sizeof DIRS / sizeof *DIRS; i++)
        if (add_dir(&b, dir, DIRS[i], nfiles, err) < 0)
            goto fail;
    if (snapshot) {
        sha256_hex(snapshot, strlen(snapshot), sum);
        sb_addf(&b, "file\tsnapshots/%d\t640\t%zu\t%s\n", j->n, strlen(snapshot), sum);
        sb_add(&b, snapshot);
        sb_addc(&b, '\n');
        (*nfiles)++;
    }
    sha256_hex(b.s, b.len, sum);
    sb_addf(&b, "end %s\n", sum);
    *len = b.len;
    return sb_take(&b);
fail:
    sb_free(&b);
    return NULL;
}

/* a path cnc keeps in a store: one of FILES, or plain names under DIRS or snapshots/ */
static int path_ok(const char *p)
{
    const char *const tops[] = {"agents/", "nodes/", "blobs/", "secrets/", "snapshots/"};
    int under = 0;
    for (size_t i = 0; i < sizeof FILES / sizeof *FILES; i++)
        if (!strcmp(p, FILES[i]))
            return 1;
    for (size_t i = 0; i < sizeof tops / sizeof *tops; i++)
        if (!strncmp(p, tops[i], strlen(tops[i])))
            under = 1;
    if (!under || strstr(p, "//") || p[strlen(p) - 1] == '/')
        return 0;
    for (const char *s = p; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') ||
              strchr("._-/[]@:+", *s)))
            return 0;
    /* no component that is . or .. */
    for (const char *s = p; s; s = strchr(s, '/') ? strchr(s, '/') + 1 : NULL)
        if (!strncmp(s, "./", 2) || !strncmp(s, "../", 3) || !strcmp(s, ".") || !strcmp(s, ".."))
            return 0;
    return 1;
}

int backup_parse(const char *data, size_t len, backup_t *b, char **err)
{
    const char *p = data, *end = data + len, *nl, *last;
    char sum[65];
    strv_t h;

    memset(b, 0, sizeof *b);
    /* the end line: the checksum of everything before it */
    if (len < 70 || data[len - 1] != '\n') {
        *err = xstrdup("not a cnc backup, or cut short");
        return -1;
    }
    for (last = end - 2; last > data && *last != '\n'; last--)
        ;
    last++;
    if (end - last != 69 || strncmp(last, "end ", 4)) {
        *err = xstrdup("not a cnc backup, or cut short (no end line)");
        return -1;
    }
    sha256_hex(data, (size_t)(last - data), sum);
    if (strncmp(last + 4, sum, 64)) {
        *err = xstrdup("its checksum does not match: the file was changed or damaged");
        return -1;
    }
    nl = memchr(p, '\n', (size_t)(last - p));
    if (!nl || strncmp(p, "cnc-backup 1\t", 13)) {
        *err = xstrdup("not a cnc backup (version 1)");
        return -1;
    }
    {
        char *line = xstrndup(p, (size_t)(nl - p));
        h = strv_split(line, '\t');
        free(line);
    }
    if (h.n != 5 || !is_int(h.v[2])) {
        strv_free(&h);
        *err = xstrdup("bad header line");
        return -1;
    }
    b->cluster = xstrdup(h.v[1]);
    b->records = atoi(h.v[2]);
    b->last = xstrdup(h.v[3]);
    b->time = xstrdup(h.v[4]);
    strv_free(&h);
    p = nl + 1;
    while (p < last) {
        char path[512], hash[80];
        unsigned mode;
        size_t sz;
        char *line;
        nl = memchr(p, '\n', (size_t)(last - p));
        if (!nl) {
            *err = xstrdup("cut short");
            goto fail;
        }
        line = xstrndup(p, (size_t)(nl - p));
        if (sscanf(line, "file\t%511[^\t]\t%o\t%zu\t%79s", path, &mode, &sz, hash) != 4) {
            *err = xasprintf("bad file line: %.80s", line);
            free(line);
            goto fail;
        }
        free(line);
        p = nl + 1;
        if (!path_ok(path)) {
            *err = xasprintf("%s is not a file cnc keeps; refusing it", path);
            goto fail;
        }
        if ((size_t)(last - p) < sz + 1 || p[sz] != '\n') {
            *err = xasprintf("%s: cut short", path);
            goto fail;
        }
        sha256_hex(p, sz, sum);
        if (strcmp(sum, hash)) {
            *err = xasprintf("%s: its checksum does not match", path);
            goto fail;
        }
        for (int i = 0; i < b->n; i++)
            if (!strcmp(b->f[i].path, path)) {
                *err = xasprintf("%s is in it twice", path);
                goto fail;
            }
        b->f = xrealloc(b->f, sizeof(bfile_t) * (size_t)(b->n + 1));
        b->f[b->n].path = xstrdup(path);
        b->f[b->n].mode = (int)(mode & 0777);
        b->f[b->n].data = p;
        b->f[b->n].len = sz;
        b->n++;
        p += sz + 1;
    }
    return 0;
fail:
    backup_free(b);
    return -1;
}

void backup_free(backup_t *b)
{
    for (int i = 0; i < b->n; i++)
        free(b->f[i].path);
    free(b->f);
    free(b->cluster);
    free(b->last);
    free(b->time);
    memset(b, 0, sizeof *b);
}

int backup_unpack(const backup_t *b, const char *dir, char **err)
{
    if (mkdir(dir, 0750) < 0) {
        *err = xasprintf("cannot create %s: %s", dir, strerror(errno));
        return -1;
    }
    for (int i = 0; i < b->n; i++) {
        char *full = xasprintf("%s/%s", dir, b->f[i].path);
        int fd;
        /* the directories on the way, under dir */
        for (char *s = full + strlen(dir) + 1; (s = strchr(s, '/')); s++) {
            *s = 0;
            mkdir(full, 0750);
            *s = '/';
        }
        fd = open(full, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, b->f[i].mode);
        if (fd < 0 || write(fd, b->f[i].data, b->f[i].len) != (ssize_t)b->f[i].len || fsync(fd) < 0) {
            *err = xasprintf("cannot write %s: %s", full, strerror(errno));
            if (fd >= 0)
                close(fd);
            free(full);
            return -1;
        }
        fchmod(fd, (mode_t)b->f[i].mode);
        close(fd);
        free(full);
    }
    return 0;
}
