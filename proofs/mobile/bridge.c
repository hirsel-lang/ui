#include "bridge.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static _Thread_local uint64_t context;
uint64_t mobile_get(void) { return context; }
void mobile_set(uint64_t c) { context = c; }
void *proof_calloc(size_t count, size_t size) { return calloc(count, size); }
void proof_free(void *p) { free(p); }

#ifdef __ANDROID__
#include <signal.h>
_Static_assert(offsetof(struct sigaction, sa_flags) == 0 &&
               offsetof(struct sigaction, sa_sigaction) == 8, "sigaction");
int *__wrap___errno_location(void) { return &errno; }
void __wrap_bzero(void *p, size_t n) { memset(p, 0, n); }
#ifdef __aarch64__
uint64_t mobile_exchange(uint64_t *p, uint64_t value) {
    return __atomic_exchange_n(p, value, __ATOMIC_SEQ_CST);
}
uint64_t mobile_fetch_add64(uint64_t *p, uint64_t n) {
    return __atomic_fetch_add(p, n, __ATOMIC_SEQ_CST);
}
uint64_t mobile_fetch_sub64(uint64_t *p, uint64_t n) {
    return __atomic_fetch_sub(p, n, __ATOMIC_SEQ_CST);
}
uint64_t mobile_fetch_add32(uint32_t *p, uint64_t n) {
    return __atomic_fetch_add(p, n, __ATOMIC_SEQ_CST);
}
uint64_t mobile_cas64(uint64_t *p, uint64_t old, uint64_t value) {
    __atomic_compare_exchange_n(p, &old, value, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return old;
}
#endif
#endif
typedef struct {const unsigned char *ptr; uint64_t len;} View;
typedef struct {unsigned char *ptr; uint64_t cap,len;} Buffer;
typedef struct {
  uint32_t size,abi;
  View fp,digest;
  uint64_t limit,credit;
  uint32_t timeout;
  View grants,bases,store,helper;
  const void *inputs;
} Config;
_Static_assert(sizeof(Config)==136,"config");
extern int hirsel_embed_harness_manifest_fp(const unsigned char *,uint64_t,unsigned char *);
#if __APPLE__
extern View hirsel_archive_manifest(void);
extern int hirsel_archive_start(Config *,uint64_t *,Buffer *);
#else
extern const uint64_t probe_config[],probe_names[],probe_sources[];
extern uint8_t probe_entry(uint64_t,uint64_t,uint64_t);
extern int hirsel_embed_archive_start(Config *,uint64_t *,Buffer *,const unsigned char *,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,const uint64_t *,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,const uint64_t *,uint8_t(*)(uint64_t,uint64_t,uint64_t),uint64_t);
static View hirsel_archive_manifest(void) {
  static const unsigned char m[]="{\"entries\":[],\"tables\":[],\"version\":2}";
  return (View){m,sizeof(m)-1};
}
static int hirsel_archive_start(Config *cfg,uint64_t *gen,Buffer *buf){
  View m=hirsel_archive_manifest();
  return hirsel_embed_archive_start(cfg,gen,buf,m.ptr,m.len,probe_config[11],probe_config[12],probe_config[0],probe_config[7],probe_config[8],probe_names,0,0,0,0,0,probe_sources,probe_entry,0);
}
#endif

static pthread_mutex_t serial = PTHREAD_MUTEX_INITIALIZER;

static int snapshot(int base, const char *path, const uint8_t *input, size_t count,
                    uint8_t *frame, size_t *length) {
    int fd = openat(base, "draft", O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_TRUNC | O_CREAT, 0600);
    if (fd < 0) return 1;
    ssize_t written = write(fd, input, count);
    if (close(fd) || written != (ssize_t) count) return 2;
    if (unlinkat(base, "frame", 0) && errno != ENOENT) return 3;
    View m = hirsel_archive_manifest();
    uint8_t fp[32], reason[512];
    if (hirsel_embed_harness_manifest_fp(m.ptr, m.len, fp)) return 4;
    Config cfg = {.size = sizeof(Config), .abi = 4, .fp = {fp, sizeof(fp)},
                  .limit = 1048576, .credit = 1048576, .timeout = 3000,
                  .store = {(const uint8_t *)path, strlen(path)}};
    Buffer report = {reason, sizeof(reason), 0};
    uint64_t generation = 0;
    int status = hirsel_archive_start(&cfg, &generation, &report);
    if (status || generation) return 10 + status;
    fd = openat(base, "frame", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 5;
    size_t used = 0;
    while (used < NOTES_FRAME_CAPACITY) {
        ssize_t n = read(fd, frame + used, NOTES_FRAME_CAPACITY - used);
        if (!n) break;
        if (n < 0) { close(fd); return 6; }
        used += n;
    }
    close(fd);
    if (!used || used == NOTES_FRAME_CAPACITY) return 7;
    *length = used;
    return 0;
}

int notes_turn(const char *dir, const uint8_t *input, size_t count, uint8_t *frame, size_t *length) {
    if (count > 4096) return 8;
    int base = open(dir, O_RDONLY | O_CLOEXEC | O_DIRECTORY);
    if (base < 0) return 9;
    pthread_mutex_lock(&serial);
    int rc = snapshot(base, dir, input, count, frame, length);
    unlinkat(base, "draft", 0);
    unlinkat(base, "frame", 0);
    pthread_mutex_unlock(&serial);
    close(base);
    return rc;
}
