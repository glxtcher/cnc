/* daemon.c - running in the background (see daemon.h) */
#include "daemon.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

/* a stream to the journal, as sd_journal_stream_fd() opens it, or -1 */
static int journal_stream(const char *ident)
{
    const char *path = getenv("CNC_JOURNAL_SOCKET");
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    char *hdr;
    int fd, ok;
    if (!path)
        path = "/run/systemd/journal/stdout";
    if (!*path || strlen(path) >= sizeof a.sun_path)
        return -1;
    strcpy(a.sun_path, path);
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        close(fd);
        return -1;
    }
    shutdown(fd, SHUT_RD);
    /* identifier, unit (none), priority info, "<N>" level prefixes on, then
     * no copies to syslog, kmsg or the console */
    hdr = xasprintf("%s\n\n6\n1\n0\n0\n0\n", ident);
    ok = write(fd, hdr, strlen(hdr)) == (ssize_t)strlen(hdr);
    free(hdr);
    if (!ok) {
        close(fd);
        return -1;
    }
    return fd;
}

int daemonize(const char *ident, const char *default_log)
{
    const char *file = getenv("CNC_LOG_FILE");
    int fd = journal_stream(ident), journal = fd >= 0, null;
    char *where;
    pid_t pid;
    if (journal) {
        where = xasprintf("the systemd journal (journalctl -t %s)", ident);
    } else {
        if (!file || !*file)
            file = default_log;
        fd = open(file, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0640);
        if (fd < 0)
            die("cannot log to %s: %s", file, strerror(errno));
        where = xstrdup(file);
    }
    null = open("/dev/null", O_RDWR);
    if (null < 0)
        die("/dev/null: %s", strerror(errno));
    fflush(stdout);
    fflush(stderr);
    pid = fork();
    if (pid < 0)
        die("cannot fork: %s", strerror(errno));
    if (pid > 0) {
        printf("%s: in the background, pid %ld, logging to %s\n", prog_name, (long)pid, where);
        fflush(stdout);
        _exit(0);
    }
    free(where);
    setsid();
    umask(022);
    if (chdir("/") < 0) {
        /* every path in use is absolute: staying put only pins a mount */
    }
    dup2(null, 0);
    dup2(fd, 1);
    dup2(fd, 2);
    if (null > 2)
        close(null);
    if (fd > 2)
        close(fd);
    setvbuf(stdout, NULL, _IOLBF, 0);
    color_init("never"); /* for stdout and stderr both */
    return journal;
}
