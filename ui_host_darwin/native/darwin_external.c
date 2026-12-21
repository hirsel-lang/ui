#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include "hdare_abi.h"
#include "darwin_objc.h"

HIRSEL_ABI_TEXT
#define COPY_LIMIT (64u * 1024u * 1024u)

// Launch Services handoff for a small set of document types. Do not
// resolve an input path or reuse a caller-controlled parent directory.
#include <errno.h>

static int document_type(const char *name) {
    const char *suffix = strrchr(name, '.');
    if (!suffix || suffix == name || !suffix[1]) return 0;
    static const char *const types[] = {
        "pdf", "txt", "md", "log", "json", "ics", "vcf",
        "jpg", "jpeg", "png", "gif", "webp", "heic", "heif", "avif", "bmp", "tiff", "tif",
        "mp3", "m4a", "aac", "wav", "flac", "mp4", "mov", "m4v",
        "docx", "xlsx", "pptx", "odt", "ods", "odp", "pages", "numbers", "key",
    };
    char ext[9];
    size_t n = strlen(++suffix);
    if (n >= sizeof(ext)) return 0;
    for (size_t i = 0; i < n; ++i) {
        char c = suffix[i];
        ext[i] = c >= 'A' && c <= 'Z' ? c + 32 : c;
    }
    ext[n] = 0;
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i)
        if (!strcmp(ext, types[i])) return 1;
    return 0;
}

static int write_document(int dir, const char *name, const uint8_t *data, size_t size) {
    int fd = openat(dir, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0400);
    if (fd < 0) return 0;
    int good = 1;
    while (good && size) {
        ssize_t written = write(fd, data, size);
        if (written == -1 && errno == EINTR) continue;
        if (written <= 0) { good = 0; break; }
        data += written;
        size -= (size_t)written;
    }
    if (close(fd)) good = 0;
    if (!good) unlinkat(dir, name, 0);
    return good;
}

uint32_t hdare_open_copy(const uint8_t *bytes, uint64_t len, const uint8_t *data, uint64_t size) {
    if (!bytes || !len || len > 232 || bytes[0] == '.' || bytes[0] == ' ' ||
        !data || !size || size > COPY_LIMIT) return 0;
    char name[233];
    for (uint64_t i = 0; i < len; ++i) {
        uint8_t c = bytes[i];
        if (c < 32 || c == 127 || c == '/' || c == '\\' || c == ':') return 0;
        name[i] = (char)c;
    }
    name[len] = '\0';
    if (!document_type(name)) return 0;
    void *pool = objc_autoreleasePoolPush();
    id component = auto_nsstring(bytes, len);
    id fm = SEND0(id, objc_getClass("NSFileManager"), "defaultManager");
    id base = SEND0(id, fm, "temporaryDirectory");
    id token = SEND0(id, SEND0(id, objc_getClass("NSUUID"), "UUID"), "UUIDString");
    id dir = SEND2(id, base, "URLByAppendingPathComponent:isDirectory:", id, token, BOOL, 1);
    id target = SEND2(id, dir, "URLByAppendingPathComponent:isDirectory:", id, component, BOOL, 0);
    const char *path = SEND0(const char *, dir, "fileSystemRepresentation");
    uint32_t opened = 0;
    id mode = SEND1(id, objc_getClass("NSNumber"), "numberWithInt:", int, 0700);
    id permissions = SEND2(id, objc_getClass("NSDictionary"), "dictionaryWithObject:forKey:",
                           id, mode, id, ns("NSFilePosixPermissions"));
    if (path && target && SEND0(uint64_t, component, "length") &&
        MSG4(BOOL, fm, sel_registerName("createDirectoryAtURL:withIntermediateDirectories:attributes:error:"),
              id, dir, BOOL, 0, id, permissions, id *, NULL)) {
        int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) {
            if (write_document(fd, name, data, (size_t)size)) {
                id ws = SEND0(id, objc_getClass("NSWorkspace"), "sharedWorkspace");
                id properties = SEND2(id, objc_getClass("NSDictionary"), "dictionaryWithObject:forKey:",
                                      id, ns("LSQuarantineTypeOtherDownload"), id, ns("LSQuarantineType"));
                if (SEND3(BOOL, target, "setResourceValue:forKey:error:", id, properties,
                          id, ns("NSURLQuarantinePropertiesKey"), id *, NULL) &&
                    SEND1(BOOL, ws, "openURL:", id, target)) opened = 1;
                else unlinkat(fd, name, 0);
            }
            close(fd);
        }
        if (!opened) SEND2(BOOL, fm, "removeItemAtURL:error:", id, dir, id *, NULL);
    }
    objc_autoreleasePoolPop(pool);
    return opened;
}

#include "darwin_app_files.h"

int64_t hdare_reveal(uint32_t kind, const uint8_t *group, uint64_t n, const uint8_t *key, uint64_t len) {
    void *pool = objc_autoreleasePoolPush();
    char name[256];
    int dir = !len || filename(key, len, name) ? collection(kind, group, n, 0) : INVALID;
    int status = dir;
    if (dir >= 0) {
        char path[PATH_MAX];
        status = len ? inspect(dir, name) : 0;
        if (!status && fcntl(dir, F_GETPATH, path)) status = UNAVAILABLE;
        if (!status) {
            id root = SEND1(id, objc_getClass("NSString"), "stringWithUTF8String:", const char *, path);
            id workspace = SEND0(id, objc_getClass("NSWorkspace"), "sharedWorkspace");
            id file = len ? SEND1(id, root, "stringByAppendingPathComponent:", id,
                                   SEND1(id, objc_getClass("NSString"), "stringWithUTF8String:", const char *, name)) : NULL;
            if (!workspace || !root || (len && !file) ||
                !SEND2(BOOL, workspace, "selectFile:inFileViewerRootedAtPath:", id, file, id, root))
                status = UNAVAILABLE;
        }
        close(dir);
    }
    objc_autoreleasePoolPop(pool);
    return status;
}
