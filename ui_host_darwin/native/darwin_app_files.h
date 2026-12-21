// Resolve app-owned support folders to held directory descriptors.
#pragma once
#include <errno.h>
#include <limits.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include "darwin_paths.h"

enum { UNAVAILABLE = -1, INVALID = -2, TOO_LARGE = -3, CHANGED = -4, MISSING = -5 };
#define FILE_LIMIT (64u << 20)

static int failure(void) { return errno == ENOENT ? MISSING : UNAVAILABLE; }

static int filename(const uint8_t *src, uint64_t len, char dst[256]) {
    if (!src || !len || len > 255 || src[0] == '.' || memchr(src, '/', len) ||
        memchr(src, ':', len) || memchr(src, '\0', len)) return 0;
    id text = make_nsstring(src, len);
    if (!text) return 0;
    SEND0(void, text, "release");
    memcpy(dst, src, len);
    dst[len] = '\0';
    return 1;
}

// Do not allow the bundle directory or the storage directory to redirect
// into an unrelated location. All created directories are user-private.
static int child_dir(int parent, const char *name, BOOL create) {
    if (parent < 0) return parent;
    int fd = UNAVAILABLE;
    if (!create || !mkdirat(parent, name, 0700) || errno == EEXIST) {
        fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) fd = failure();
        else {
            struct stat s;
            if (fstat(fd, &s) || s.st_uid != geteuid() || (s.st_mode & 0022)) {
                close(fd);
                fd = UNAVAILABLE;
            }
        }
    }
    close(parent);
    return fd;
}

static int storage_dir(uint32_t kind, BOOL create) {
    if (kind != 13 && kind != 14) return UNAVAILABLE;
    const char *name = SEND0(const char *, storage_identifier(), "UTF8String");
    if (!name) return UNAVAILABLE;
    const char *path = SEND0(const char *, search_directory(kind, create), "fileSystemRepresentation");
    if (!path) return UNAVAILABLE;
    int base = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW_ANY | O_CLOEXEC);
    if (base < 0) return failure();
    return child_dir(child_dir(base, name, create), "Hirsel", create);
}

static int regular(const struct stat *info) {
    return S_ISREG(info->st_mode) && info->st_nlink == 1 && info->st_uid == geteuid();
}

static int inspect(int dir, const char *name) {
    struct stat s;
    if (fstatat(dir, name, &s, AT_SYMLINK_NOFOLLOW)) return failure();
    return regular(&s) ? 0 : UNAVAILABLE;
}

static int collection(uint32_t kind, const uint8_t *group, uint64_t n, BOOL create) {
    char folder[256];
    if (!filename(group, n, folder)) return INVALID;
    return child_dir(storage_dir(kind, create), folder, create);
}
