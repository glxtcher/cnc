/* daemon.h - running in the background: cnc serve -d, cncd run -d */
#ifndef CNC_DAEMON_H
#define CNC_DAEMON_H

/* Forks: the parent prints "PROG: in the background, pid N, logging to ..."
 * and exits 0; the child gets its own session, "/" as its directory, stdin on
 * /dev/null, and stdout and stderr on the systemd journal (as IDENT) when its
 * stream socket takes a connection, else appended to default_log. Colors go
 * off. Returns 1 in the child when stderr is the journal, which reads a "<N>"
 * syslog priority at the start of a line, else 0. Call it before any thread
 * starts, with every path in use absolute. CNC_JOURNAL_SOCKET and
 * CNC_LOG_FILE change the two paths (tests; CNC_JOURNAL_SOCKET= for none). */
int daemonize(const char *ident, const char *default_log);

#endif
