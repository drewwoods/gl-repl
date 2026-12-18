/*
 * Stage new files and save the old files in a private journal. Publishing
 * the journal as .glr-save-undo makes rollback mandatory before touching the
 * workspace. Renaming it to .glr-save-done commits the new workspace. Readers
 * and writers share a lock so they only observe a fully recovered workspace.
 */
#include "repl/workspace_transaction.h"
#include "repl/state_views.h"   /* REPL_WORKSPACE_DIR_MAX */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { TXN_PATH_MAX = REPL_WORKSPACE_DIR_MAX + WORKSPACE_IO_FILE_MAX + 48 };

static int transaction_error(char *err, size_t size, const char *message) {
    if (err && size)
        snprintf(err, size, "%s", message);
    return 0;
}

static int txn_path(const char *dir, const char *phase, const char *group,
                    const char *leaf, char *path, size_t size) {
    char folder[TXN_PATH_MAX];
    int n = snprintf(folder, sizeof(folder), "%s/%s/%s", dir, phase, group);
    return n >= 0 && (size_t)n < sizeof(folder) &&
           workspace_io_path_join(folder, leaf, path, size);
}

static int path_absent(const char *path) {
    struct stat st;
    return lstat(path, &st) != 0 && errno == ENOENT;
}

int workspace_transaction_lock(const char *dir, int writing, int *fd,
                               char *err, size_t err_sz) {
    char path[TXN_PATH_MAX];
    *fd = -1;
    if (!workspace_io_path_join(dir, WORKSPACE_LOCK_FILE, path, sizeof(path)))
        return transaction_error(err, err_sz, "Invalid workspace lock path");

    int flags = writing ? O_RDWR | O_CREAT : O_RDONLY;
    int lock = open(path, flags | O_NOFOLLOW | O_NONBLOCK, 0666);
    if (lock < 0) {
        if (!writing && errno == ENOENT)
            return 1;
        return transaction_error(err, err_sz, "Could not open workspace lock file");
    }
    struct stat info;
    if (fstat(lock, &info) != 0 || !S_ISREG(info.st_mode)) {
        close(lock);
        return transaction_error(err, err_sz, "Invalid workspace lock file");
    }
#ifndef __EMSCRIPTEN__
    /* A regular file and POSIX record lock also work on network mounts
     * that support byte-range locks. Keep contention out of the UI loop. */
    struct flock request = { .l_type = writing ? F_WRLCK : F_RDLCK,
                             .l_whence = SEEK_SET };
    int rc;
    do {
        rc = fcntl(lock, F_SETLK, &request);
    } while (rc < 0 && errno == EINTR);
    if (rc < 0) {
        int error = errno;
        /* A filesystem without byte-range locks gets the unlocked behavior
         * workspaces had before locking. The journal still keeps a single
         * writer's save atomic. Only concurrent instances lose protection. */
        if (error == ENOLCK || error == ENOTSUP || error == EOPNOTSUPP ||
            error == EINVAL) {
            *fd = lock;
            return 1;
        }
        close(lock);
        return transaction_error(err, err_sz,
            error == EACCES || error == EAGAIN
                ? "Workspace is busy, try again"
                : "Filesystem could not lock the workspace");
    }
#endif
    *fd = lock;
    return 1;
}

int workspace_transaction_finish_read(const char *dir, int fd) {
    if (fd >= 0) {
        close(fd);
        return 1;
    }
    char path[TXN_PATH_MAX];
    return workspace_io_path_join(dir, WORKSPACE_LOCK_FILE, path, sizeof(path)) &&
           path_absent(path);
}

int workspace_transaction_needs_recovery(const char *dir) {
    char path[TXN_PATH_MAX];
    return workspace_io_path_join(dir, WORKSPACE_SAVE_UNDO, path, sizeof(path)) &&
           !path_absent(path);
}

static int sync_path(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    int ok = fsync(fd) == 0;
    close(fd);
    return ok;
}

static int remove_file(const char *path) {
    return unlink(path) == 0 || errno == ENOENT;
}

static int journal_leaf(const char *leaf) {
    return strcmp(leaf, WORKSPACE_IO_MANIFEST_FILE) == 0 ||
           (leaf[0] != '.' && !strchr(leaf, '\\') &&
            strlen(leaf) < WORKSPACE_IO_FILE_MAX && workspace_io_has_c_ext(leaf));
}

static int clean_group(const char *group) {
    struct stat st;
    if (lstat(group, &st) != 0)
        return errno == ENOENT;
    if (!S_ISDIR(st.st_mode))
        return 0;
    DIR *directory = opendir(group);
    if (!directory)
        return 0;
    int ok = 1;
    struct dirent *entry;
    while ((entry = readdir(directory))) {
        const char *leaf = entry->d_name;
        if (!strcmp(leaf, ".") || !strcmp(leaf, ".."))
            continue;
        char path[TXN_PATH_MAX];
        if ((!journal_leaf(leaf)) ||
            !workspace_io_path_join(group, leaf, path, sizeof(path)) ||
            !remove_file(path)) {
            ok = 0;
            break;
        }
    }
    closedir(directory);
    return ok && rmdir(group) == 0;
}

static const char *const g_groups[] = {"new", "old", "added"};

static int clean_phase(const char *dir, const char *phase) {
    char path[TXN_PATH_MAX], folder[TXN_PATH_MAX];
    if (!workspace_io_path_join(dir, phase, path, sizeof(path)))
        return 0;
    struct stat st;
    if (lstat(path, &st) != 0)
        return errno == ENOENT;
    if (!S_ISDIR(st.st_mode))
        return 0;
    for (size_t i = 0; i < sizeof(g_groups) / sizeof(g_groups[0]); i++) {
        if (!workspace_io_path_join(path, g_groups[i], folder, sizeof(folder)) ||
            !clean_group(folder))
            return 0;
    }
    return rmdir(path) == 0;
}

static int move_phase(const char *dir, const char *from, const char *to) {
    char previous[TXN_PATH_MAX], next[TXN_PATH_MAX];
    return workspace_io_path_join(dir, from, previous, sizeof(previous)) &&
           workspace_io_path_join(dir, to, next, sizeof(next)) &&
           rename(previous, next) == 0;
}

/* Undo is restartable. A consumed backup has already been restored.
 * Additions were absent when the journal was prepared. */
static int rollback_group(const char *dir, const char *group, int added) {
    char folder[TXN_PATH_MAX], undo[TXN_PATH_MAX];
    struct stat st;
    if (!workspace_io_path_join(dir, WORKSPACE_SAVE_UNDO, undo, sizeof(undo)) ||
        lstat(undo, &st) != 0 || !S_ISDIR(st.st_mode) ||
        !workspace_io_path_join(undo, group, folder, sizeof(folder)) ||
        lstat(folder, &st) != 0 || !S_ISDIR(st.st_mode))
        return 0;
    DIR *directory = opendir(folder);
    if (!directory)
        return 0;
    int ok = 1;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(directory);
        if (!entry) {
            ok = errno == 0;
            break;
        }
        const char *leaf = entry->d_name;
        if (!strcmp(leaf, ".") || !strcmp(leaf, ".."))
            continue;
        char saved[TXN_PATH_MAX], live[TXN_PATH_MAX];
        if (!journal_leaf(leaf) ||
            !workspace_io_path_join(folder, leaf, saved, sizeof(saved)) ||
            !workspace_io_path_join(dir, leaf, live, sizeof(live)) ||
            lstat(saved, &st) != 0 ||
            !(S_ISREG(st.st_mode) || (!added && S_ISLNK(st.st_mode)))) {
            ok = 0;
            break;
        }
        ok = added ? remove_file(live) : rename(saved, live) == 0;
        if (!ok)
            break;
    }
    closedir(directory);
    return ok;
}

int workspace_transaction_recover(const char *dir, char *err, size_t err_sz) {
    if (!clean_phase(dir, WORKSPACE_SAVE_DONE) ||
        !clean_phase(dir, WORKSPACE_SAVE_STAGE))
        return transaction_error(err, err_sz, "Could not clean the workspace journal");
    if (workspace_transaction_needs_recovery(dir) &&
        (!rollback_group(dir, "old", 0) || !rollback_group(dir, "added", 1) ||
         !sync_path(dir) || !move_phase(dir, WORKSPACE_SAVE_UNDO, WORKSPACE_SAVE_DONE) ||
         !sync_path(dir) || !clean_phase(dir, WORKSPACE_SAVE_DONE)))
        return transaction_error(err, err_sz, "Could not recover the interrupted workspace save");
    return 1;
}

static int clean_legacy_temps(const char *dir) {
    static const char prefix[] = ".glr-scene-";
    static const char suffix_chars[] =
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    DIR *directory = opendir(dir);
    if (!directory)
        return 0;
    int ok = 1;
    struct dirent *entry;
    while ((entry = readdir(directory))) {
        const char *leaf = entry->d_name;
        size_t prefix_len = sizeof(prefix) - 1;
        if (strncmp(leaf, prefix, prefix_len) ||
            strlen(leaf + prefix_len) != 6 ||
            strspn(leaf + prefix_len, suffix_chars) != 6)
            continue;
        char path[TXN_PATH_MAX];
        struct stat st;
        if (workspace_io_path_join(dir, leaf, path, sizeof(path)) &&
            lstat(path, &st) == 0 && S_ISREG(st.st_mode) && !remove_file(path))
            ok = 0;
    }
    closedir(directory);
    return ok;
}

int workspace_transaction_begin(const char *dir, char *err, size_t err_sz) {
    char stage[TXN_PATH_MAX], path[TXN_PATH_MAX];
    if (!workspace_transaction_recover(dir, err, err_sz))
        return 0;
    if (!clean_legacy_temps(dir) ||
        !workspace_io_path_join(dir, WORKSPACE_SAVE_STAGE, stage, sizeof(stage)) ||
        mkdir(stage, 0700) != 0)
        return transaction_error(err, err_sz, "Could not stage workspace files");
    for (size_t i = 0; i < sizeof(g_groups) / sizeof(g_groups[0]); i++) {
        if (!workspace_io_path_join(stage, g_groups[i], path, sizeof(path)) ||
            mkdir(path, 0700) != 0) {
            clean_phase(dir, WORKSPACE_SAVE_STAGE);
            return transaction_error(err, err_sz, "Could not stage workspace files");
        }
    }
    return 1;
}

int workspace_transaction_stage_path(const char *dir, const char *leaf,
                                     char *path, size_t size) {
    return journal_leaf(leaf) &&
           txn_path(dir, WORKSPACE_SAVE_STAGE, "new", leaf, path, size);
}

static int files_match(const char *a, const char *b) {
    FILE *left = fopen(a, "rb");
    FILE *right = fopen(b, "rb");
    int same = 0;
    if (left && right) {
        char first[8192], second[8192];
        size_t count;
        do {
            count = fread(first, 1, sizeof(first), left);
            same = count == fread(second, 1, sizeof(second), right) &&
                   !ferror(left) && !ferror(right) &&
                   memcmp(first, second, count) == 0;
        } while (same && count == sizeof(first));
    }
    if (left)
        fclose(left);
    if (right)
        fclose(right);
    return same;
}

static int backup_file(const char *live, const char *saved, const struct stat *st) {
    if (S_ISLNK(st->st_mode)) {
        char target[TXN_PATH_MAX];
        ssize_t size = readlink(live, target, sizeof(target) - 1);
        if (size < 0 || (size_t)size >= sizeof(target) - 1)
            return 0;
        target[size] = '\0';
        return symlink(target, saved) == 0;
    }
    if (!S_ISREG(st->st_mode))
        return 0;

    FILE *source = fopen(live, "rb");
    if (!source)
        return 0;
    FILE *backup = fopen(saved, "wb");
    if (!backup) {
        fclose(source);
        return 0;
    }

    char buffer[8192];
    size_t count;
    int ok = 1;
    while ((count = fread(buffer, 1, sizeof(buffer), source)) != 0) {
        if (fwrite(buffer, 1, count, backup) != count) {
            ok = 0;
            break;
        }
    }
    int fd = fileno(backup);
    ok = ok && !ferror(source) && fflush(backup) == 0 &&
         fchmod(fd, st->st_mode & 0777) == 0 && fsync(fd) == 0;
    fclose(source);
    return fclose(backup) == 0 && ok;
}

static int prepare_file(const char *dir, const char *leaf, int replacing) {
    char live[TXN_PATH_MAX], pending[TXN_PATH_MAX], record[TXN_PATH_MAX];
    struct stat st;
    if (!workspace_io_path_join(dir, leaf, live, sizeof(live)) ||
        !workspace_transaction_stage_path(dir, leaf, pending, sizeof(pending)))
        return 0;
    if (lstat(live, &st) != 0) {
        if (errno != ENOENT)
            return 0;
        if (!replacing)
            return 1;
        if (!txn_path(dir, WORKSPACE_SAVE_STAGE, "added", leaf, record, sizeof(record)))
            return 0;
        int fd = open(record, O_WRONLY | O_CREAT | O_EXCL, 0600);
        return fd >= 0 && close(fd) == 0 && sync_path(pending);
    }
    if (replacing && S_ISREG(st.st_mode) && files_match(live, pending))
        return remove_file(pending);
    if (!txn_path(dir, WORKSPACE_SAVE_STAGE, "old", leaf, record, sizeof(record)) ||
        !backup_file(live, record, &st))
        return 0;

    if (!replacing)
        return 1;
    if (S_ISLNK(st.st_mode) && stat(live, &st) != 0)
        return 0;
    int fd = open(pending, O_RDONLY);
    if (fd < 0)
        return 0;
    int ok = fchmod(fd, st.st_mode & 0777) == 0 && fsync(fd) == 0;
    close(fd);
    return ok;
}

static int publish_file(const char *dir, const char *leaf, int replacing) {
    char live[TXN_PATH_MAX], pending[TXN_PATH_MAX];
    if (!workspace_io_path_join(dir, leaf, live, sizeof(live)))
        return 0;
    if (!replacing)
        return remove_file(live);
    return txn_path(dir, WORKSPACE_SAVE_UNDO, "new", leaf, pending, sizeof(pending)) &&
           (path_absent(pending) || rename(pending, live) == 0);
}

static int listed(const WorkspaceManifest *manifest, const char *leaf) {
    for (int i = 0; i < manifest->scene_count; i++)
        if (!strcmp(manifest->scene_files[i], leaf))
            return 1;
    return 0;
}

int workspace_transaction_commit(const char *dir,
                                 const WorkspaceManifest *previous,
                                 const WorkspaceManifest *next,
                                 char *err, size_t err_sz) {
    char stage[TXN_PATH_MAX], path[TXN_PATH_MAX];
    if (!workspace_transaction_stage_path(dir, WORKSPACE_IO_MANIFEST_FILE,
                                          path, sizeof(path)) ||
        !workspace_io_manifest_write_file(path, next, err, err_sz))
        return 0;

    for (int i = 0; i < next->scene_count; i++)
        if (!prepare_file(dir, next->scene_files[i], 1))
            return transaction_error(err, err_sz, "Could not prepare the workspace journal");
    for (int i = 0; i < previous->scene_count; i++)
        if (!listed(next, previous->scene_files[i]) &&
            !prepare_file(dir, previous->scene_files[i], 0))
            return transaction_error(err, err_sz, "Could not prepare a removed scene");
    if (!prepare_file(dir, WORKSPACE_IO_MANIFEST_FILE, 1) ||
        !workspace_io_path_join(dir, WORKSPACE_SAVE_STAGE, stage, sizeof(stage)))
        return transaction_error(err, err_sz, "Could not prepare the workspace manifest");

    for (size_t i = 0; i < sizeof(g_groups) / sizeof(g_groups[0]); i++)
        if (!workspace_io_path_join(stage, g_groups[i], path, sizeof(path)) ||
            !sync_path(path))
            return transaction_error(err, err_sz, "Could not sync the workspace journal");
    if (!sync_path(stage) || !move_phase(dir, WORKSPACE_SAVE_STAGE, WORKSPACE_SAVE_UNDO) ||
        !sync_path(dir))
        return transaction_error(err, err_sz, "Could not publish the workspace journal");

    for (int i = 0; i < next->scene_count; i++)
        if (!publish_file(dir, next->scene_files[i], 1))
            return transaction_error(err, err_sz, "Could not publish a workspace scene");
    for (int i = 0; i < previous->scene_count; i++)
        if (!listed(next, previous->scene_files[i]) &&
            !publish_file(dir, previous->scene_files[i], 0))
            return transaction_error(err, err_sz, "Could not remove a workspace scene");
    if (!publish_file(dir, WORKSPACE_IO_MANIFEST_FILE, 1) || !sync_path(dir) ||
        !move_phase(dir, WORKSPACE_SAVE_UNDO, WORKSPACE_SAVE_DONE))
        return transaction_error(err, err_sz, "Could not commit the workspace");
    if (!sync_path(dir) || !clean_phase(dir, WORKSPACE_SAVE_DONE))
        transaction_error(err, err_sz, "Workspace saved. Journal cleanup is pending");
    return 1;
}
