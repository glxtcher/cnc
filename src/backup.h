/* backup.h - a cluster's store as one file, and back
 *
 *   cnc-backup 1 <TAB> cluster <TAB> records <TAB> hash of the last <TAB> time
 *   file <TAB> path <TAB> mode (octal) <TAB> size <TAB> sha256     then size bytes and a newline
 *   ...
 *   end <sha256 of everything before this line>
 *
 * The files are the journal, a snapshot at its last record, the controller's
 * keys, the enrolled agents, what each node had applied with its file versions
 * and their contents, and the event log. Paths are checked on the way back in.
 */
#ifndef CNC_BACKUP_H
#define CNC_BACKUP_H

#include "journal.h"

typedef struct {
    char *path;
    int mode;
    const char *data; /* into the backup's text */
    size_t len;
} bfile_t;

typedef struct {
    char *cluster, *last, *time;
    int records;
    bfile_t *f;
    int n;
} backup_t;

/* the archive of a store; snapshot is the text of one at the journal's last record */
char *backup_make(const char *dir, const journal_t *j, const char *cluster, const char *snapshot, size_t *len,
                  int *nfiles, char **err);

/* reads and checks an archive: its checksum, each file's, and that each path is one cnc keeps */
int backup_parse(const char *data, size_t len, backup_t *b, char **err);
void backup_free(backup_t *b);

/* the files under dir, which is created and must not exist */
int backup_unpack(const backup_t *b, const char *dir, char **err);

#endif
