/* ctl.h - the command line talks to "cnc serve" over a unix socket
 *
 * $CNC_HOME/<cluster>/serve.sock (0600). "cnc apply" sends a request for an
 * agent through it, and "cnc serve" passes it on over the agent's connection.
 * Frames are u32 length (big-endian) + a TLV body:
 *
 *   request   1 op ("call", "online"), 2 group, 3 index, 4 message type, 5 body
 *   answer    1 "ok" or "error", 2 message type, 3 body or the error, 4 node (online, repeated)
 */
#ifndef CTL_H
#define CTL_H

#include "conn.h"
#include "util.h"

#include <stddef.h>
#include <stdint.h>

#define CTL_MAXFRAME (80u * 1024 * 1024)

char *ctl_path(const char *store);
int ctl_write(int fd, const uint8_t *buf, size_t len);
int ctl_read(int fd, uint8_t **buf, size_t *len); /* -1: closed or broken */

/* sends a message to a node's agent through "cnc serve" and waits for the answer */
int ctl_call(const char *store, const char *group, int index, uint8_t type, const tlv_t *body, msg_t *reply,
             char **err);
/* the nodes whose agents are connected now, as "group[index]"; -1 if cnc serve is not running */
int ctl_online(const char *store, strv_t *nodes);

#endif
