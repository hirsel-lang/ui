// Files in Library/{Application Support,Caches}/<bundle-id>/Hirsel.
// All app-supplied names are single components, always relative to a
// pinned directory descriptor. Never truncate an existing file in place.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <pthread.h>
#include <unistd.h>
#include "hdars_abi.h"
#include "darwin_paths.h"
#define PAYLOAD_LIMIT (1u << 20)
#include "darwin_wire.h"

HIRSEL_ABI_TEXT

#include "darwin_app_files.h"

// fdopendir takes ownership on success. Skip private temporary files,
// symlinks, directories and names outside the public file API.
static int64_t catalog(int dir, uint8_t *dst, uint64_t cap) {
    DIR *handle = fdopendir(dir);
    if (!handle) { close(dir); return UNAVAILABLE; }
    WireOut out = {.ok = 1};
    uint32_t count = 0;
    out_u32(&out, 0);
    int status = 0;
    while (out.ok) {
        errno = 0;
        struct dirent *entry = readdir(handle);
        if (!entry) {
            if (errno) status = UNAVAILABLE;
            break;
        }
        char name[256];
        if (!filename((const uint8_t *)entry->d_name, entry->d_namlen, name) || inspect(dir, name)) continue;
        if (++count > 65536) { status = TOO_LARGE; break; }
        out_cstr(&out, name);
    }
    closedir(handle);
    if (!out.ok) status = TOO_LARGE;
    if (!status && dst && cap >= out.len) {
        memcpy(out.p, &count, sizeof(count)); // little-endian Apple Silicon
        memcpy(dst, out.p, out.len);
    }
    free(out.p);
    return status ? status : (int64_t)out.len;
}

static int64_t contents(int fd, uint8_t *dst, uint64_t cap) {
    struct stat s;
    if (fstat(fd, &s) || !regular(&s) || s.st_size < 0) return UNAVAILABLE;
    if (s.st_size > FILE_LIMIT) return TOO_LARGE;
    if ((uint64_t)s.st_size > cap || !dst) return s.st_size;
    int64_t at = 0;
    while (at < s.st_size) {
        ssize_t n = read(fd, dst + at, (size_t)(s.st_size - at));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return CHANGED;
        at += n;
    }
    return !fstat(fd, &s) && s.st_size == at ? at : CHANGED;
}

static int64_t read_entry(int dir, const uint8_t *key, uint64_t len, uint8_t *dst, uint64_t cap) {
    char name[256];
    if (len && !filename(key, len, name)) {
        if (dir >= 0) close(dir);
        return INVALID;
    }
    int64_t status = dir;
    if (dir >= 0 && !len) status = catalog(dir, dst, cap);
    else if (dir >= 0) {
        status = inspect(dir, name);
        if (!status) {
            int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
            status = fd < 0 ? failure() : contents(fd, dst, cap);
            if (fd >= 0) close(fd);
        }
        close(dir);
    }
    return status;
}

int64_t hdars_read(uint32_t kind, const uint8_t *key, uint64_t len, uint8_t *dst, uint64_t cap) {
    void *pool = objc_autoreleasePoolPush();
    int64_t status = read_entry(storage_dir(kind, 0), key, len, dst, cap);
    objc_autoreleasePoolPop(pool);
    return status;
}

int64_t hdars_folder_read(uint32_t kind, const uint8_t *group, uint64_t n, const uint8_t *key,
                          uint64_t len, uint8_t *dst, uint64_t cap) {
    void *pool = objc_autoreleasePoolPush();
    int64_t status = read_entry(collection(kind, group, n, 0), key, len, dst, cap);
    objc_autoreleasePoolPop(pool);
    return status;
}

static int publish(int dir, const char *name, const uint8_t *src, uint64_t len, BOOL sync, BOOL exclusive) {
    int status = inspect(dir, name);
    if (status && status != MISSING) return status;
    if (!status && exclusive) return CHANGED;
    id uuid = SEND0(id, objc_getClass("NSUUID"), "UUID");
    const char *s = SEND0(const char *, SEND0(id, uuid, "UUIDString"), "UTF8String");
    if (!s || strlen(s) != 36) return UNAVAILABLE;
    char tmp[38] = {'.'};
    memcpy(tmp + 1, s, 36);
    int fd = openat(dir, tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return UNAVAILABLE;
    uint64_t at = 0;
    while (at < len) {
        ssize_t n = write(fd, src + at, len - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        at += (uint64_t)n;
    }
    int ok = at == len && (!sync || !fcntl(fd, F_FULLFSYNC));
    if (!close(fd) && ok) {
        const int renamed = exclusive ? renameatx_np(dir, tmp, dir, name, RENAME_EXCL)
                                      : renameat(dir, tmp, dir, name);
        if (renamed) {
            int error = exclusive && errno == EEXIST ? CHANGED : UNAVAILABLE;
            unlinkat(dir, tmp, 0);
            return error;
        }
        // The commit is visible now. A failed directory fence cannot
        // safely be reported as a failed rename to the caller.
        if (sync && fcntl(dir, F_FULLFSYNC)) return CHANGED;
        return 0;
    }
    unlinkat(dir, tmp, 0);
    return UNAVAILABLE;
}

static int64_t store_file(uint32_t kind, const uint8_t *key, uint64_t len, const uint8_t *src, uint64_t n, BOOL sync) {
    if (n > FILE_LIMIT || (n && !src)) return TOO_LARGE;
    void *pool = objc_autoreleasePoolPush();
    char name[256];
    int dir = filename(key, len, name) ? storage_dir(kind, 1) : INVALID;
    int status = dir;
    if (dir >= 0) {
        status = publish(dir, name, src, n, sync, 0);
        close(dir);
    }
    objc_autoreleasePoolPop(pool);
    return status;
}

int64_t hdars_write(uint32_t kind, const uint8_t *key, uint64_t len, const uint8_t *src, uint64_t n) {
    return store_file(kind, key, len, src, n, 0);
}

int64_t hdars_commit(uint32_t kind, const uint8_t *key, uint64_t len, const uint8_t *src, uint64_t n) {
    return store_file(kind, key, len, src, n, 1);
}

// A lease must survive replacement of the data file. Use a hidden sibling
// that no public storage operation can enumerate, replace or unlink. The
// kernel releases the lock even when the owner exits without cleanup.
// Use identifiers instead of exposing descriptors to foreign callers.
typedef struct StorageLease {
    int fd;
    int64_t number;
    struct StorageLease *next;
} StorageLease;

static pthread_mutex_t lease_mutex = PTHREAD_MUTEX_INITIALIZER;
static StorageLease *leases;
static int64_t last_lease;

static int64_t claim(int dir, const char *name) {
    char path[256];
    if (snprintf(path, sizeof(path), ".lock-%s", name) >= (int)sizeof(path)) return INVALID;
    int state = inspect(dir, path);
    if (state && state != MISSING) return state;
    int fd = openat(dir, path, O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (fd < 0) return UNAVAILABLE;
    int64_t number = UNAVAILABLE;
    struct stat s;
    if (!fstat(fd, &s) && regular(&s)) {
        if (flock(fd, LOCK_EX | LOCK_NB)) {
            if (errno == EWOULDBLOCK) number = 0;
        } else {
            StorageLease *lease = malloc(sizeof(*lease));
            if (lease) {
                pthread_mutex_lock(&lease_mutex);
                if (last_lease < INT64_MAX) {
                    number = ++last_lease;
                    *lease = (StorageLease){fd, number, leases};
                    leases = lease;
                } else free(lease);
                pthread_mutex_unlock(&lease_mutex);
            }
        }
    }
    if (number <= 0) close(fd);
    return number;
}

int64_t hdars_acquire(uint32_t kind, const uint8_t *key, uint64_t len) {
    void *pool = objc_autoreleasePoolPush();
    char name[256];
    int dir = filename(key, len, name) ? storage_dir(kind, 1) : INVALID;
    int64_t status = dir;
    if (dir >= 0) {
        status = claim(dir, name);
        close(dir);
    }
    objc_autoreleasePoolPop(pool);
    return status;
}

void hdars_release(int64_t number) {
    pthread_mutex_lock(&lease_mutex);
    StorageLease **link = &leases;
    while (*link && (*link)->number != number) link = &(*link)->next;
    if (*link) {
        StorageLease *lease = *link;
        *link = lease->next;
        close(lease->fd);
        free(lease);
    }
    pthread_mutex_unlock(&lease_mutex);
}

int64_t hdars_remove(uint32_t kind, const uint8_t *key, uint64_t len) {
    void *pool = objc_autoreleasePoolPush();
    char name[256];
    int dir = filename(key, len, name) ? storage_dir(kind, 0) : INVALID;
    int status = dir;
    if (dir >= 0) {
        status = inspect(dir, name);
        if (!status && unlinkat(dir, name, 0)) status = failure();
        close(dir);
    }
    objc_autoreleasePoolPop(pool);
    return status;
}

int64_t hdars_folder_create(uint32_t kind, const uint8_t *group, uint64_t n, const uint8_t *key,
                            uint64_t len, const uint8_t *src, uint64_t size) {
    if (size > FILE_LIMIT || (size && !src)) return TOO_LARGE;
    void *pool = objc_autoreleasePoolPush();
    char name[256];
    int dir = ((!len && !size) || filename(key, len, name)) ? collection(kind, group, n, 1) : INVALID;
    int status = dir;
    if (dir >= 0) {
        status = len ? publish(dir, name, src, size, 0, 1) : 0;
        close(dir);
    }
    objc_autoreleasePoolPop(pool);
    return status;
}

// An inexpensive invalidation hint for collection UIs. Directory mtime
// covers additions and renames. Inode and file timestamps cover writes
// made in place. Never use a matching stamp to grant filesystem access.
static uint64_t stamp(uint64_t a, const struct stat *s) {
    a = (a ^ (uint64_t)s->st_ino) * UINT64_C(1099511628211);
    a = (a ^ (uint64_t)s->st_size) * UINT64_C(1099511628211);
    a = (a ^ (uint64_t)s->st_mtimespec.tv_sec) * UINT64_C(1099511628211);
    a = (a ^ (uint64_t)s->st_mtimespec.tv_nsec) * UINT64_C(1099511628211);
    a = (a ^ (uint64_t)s->st_ctimespec.tv_sec) * UINT64_C(1099511628211);
    return (a ^ (uint64_t)s->st_ctimespec.tv_nsec) * UINT64_C(1099511628211);
}

int64_t hdars_folder_revision(uint32_t kind, const uint8_t *group, uint64_t n) {
    void *pool = objc_autoreleasePoolPush();
    int dir = collection(kind, group, n, 0);
    objc_autoreleasePoolPop(pool);
    if (dir < 0) return dir;
    struct stat s;
    if (fstat(dir, &s)) { close(dir); return UNAVAILABLE; }
    uint64_t revision = stamp(1, &s);
    DIR *handle = fdopendir(dir);
    if (!handle) { close(dir); return UNAVAILABLE; }
    int status = 0;
    uint32_t count = 0;
    for (;;) {
        errno = 0;
        const struct dirent *entry = readdir(handle);
        if (!entry) {
            if (errno) status = UNAVAILABLE;
            break;
        }
        if (entry->d_name[0] == '.') continue;
        if (++count > 65536) { status = TOO_LARGE; break; }
        if (!fstatat(dir, entry->d_name, &s, AT_SYMLINK_NOFOLLOW) && regular(&s))
            revision = stamp(revision, &s);
    }
    closedir(handle);
    return status ? status : (int64_t)((revision & INT64_MAX) | 1);
}
