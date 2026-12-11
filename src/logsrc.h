/* logsrc.h - a node's log sources: logs.source[NAME] settings, and the usual ones of its layers
 *
 *   logs.source[NAME].path     a file (its rotated siblings come with it) or a pattern
 *   logs.source[NAME].journal  a systemd unit, instead of a path
 *   logs.source[NAME].format   iso, syslog, clf, dmy, epoch, nginx, ..., regex:PATTERN (default: found)
 *   logs.source[NAME].service  the name records carry (default: NAME up to the first -)
 *   logs.source[NAME].tz       zone for times written without one (default: the node's)
 *   logs.source[NAME].redact   a pattern blanked out before the record leaves the node
 *   logs.source[NAME].off      yes: drop a source a layer would bring
 */
#ifndef CNC_LOGSRC_H
#define CNC_LOGSRC_H

#include "resolve.h"

typedef struct {
    char *name, *path, *journal, *format, *service, *tz, *redact;
    int from_layer; /* brought by a layer, not set */
} logsrc_t;

/* the sources a node's state gives, sorted by name */
int logsrc_list(const kvlist_t *state, logsrc_t **out);
void logsrc_free(logsrc_t *s, int n);

/* "path" or "journal:UNIT", what log_scan reads */
char *logsrc_target(const logsrc_t *s);

#endif
