/* io.h - waiting for sockets, in plain threads and in libtp tasks
 *
 * In a plain thread io_wait is poll(). Once io_reactor_start has run, a libtp
 * task that waits is suspended instead, and its worker runs other tasks: one
 * reactor thread watches every waiting socket with epoll and resumes the task
 * when its socket is ready or its deadline passes. So "cnc serve" holds many
 * agent connections on a few workers, with plain blocking-style code per
 * connection.
 */
#ifndef CNC_IO_H
#define CNC_IO_H

#include <poll.h>

/* events: POLLIN or POLLOUT. timeout_ms < 0: no deadline.
 * 0 ready, -1 deadline passed (errno ETIMEDOUT) or failed */
int io_wait(int fd, short events, int timeout_ms);

int io_reactor_start(void); /* -1 with errno set */

int io_nonblock(int fd);

#endif
