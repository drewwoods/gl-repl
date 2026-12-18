/* On-disk transaction for the managed workspace manifest and scene files. */
#ifndef REPL_WORKSPACE_TRANSACTION_H
#define REPL_WORKSPACE_TRANSACTION_H

#include "repl/workspace_io.h"

#define WORKSPACE_LOCK_FILE ".glr-workspace.lock"
#define WORKSPACE_SAVE_STAGE ".glr-save-stage"
#define WORKSPACE_SAVE_UNDO ".glr-save-undo"
#define WORKSPACE_SAVE_DONE ".glr-save-done"

/* Lock one workspace without waiting. Readers can open a legacy workspace
 * without a lock file. Before publishing the read they verify that no writer
 * created the lock file while the read was in flight. On a filesystem that
 * cannot lock at all, the call succeeds without a lock rather than making
 * the workspace unusable. */
int workspace_transaction_lock(const char *dir, int writing, int *fd,
                               char *err, size_t err_sz);
int workspace_transaction_finish_read(const char *dir, int fd);
int workspace_transaction_needs_recovery(const char *dir);

/* Recovery and writing require an exclusive lock. A successful commit may
 * leave a cleanup message in err if only post-commit housekeeping failed. */
int workspace_transaction_recover(const char *dir, char *err, size_t err_sz);
int workspace_transaction_begin(const char *dir, char *err, size_t err_sz);
int workspace_transaction_stage_path(const char *dir, const char *leaf,
                                     char *path, size_t size);
int workspace_transaction_commit(const char *dir,
                                 const WorkspaceManifest *previous,
                                 const WorkspaceManifest *next,
                                 char *err, size_t err_sz);

#endif
