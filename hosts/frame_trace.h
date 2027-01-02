// The optional, per-window flight recorder of the native hosts. Only sequence-tagged atomic
// values cross threads. No event payload, device identity, text or pixels enter the log.
// ui_host_web/web/frame_trace.js keeps the same rules in a page.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdatomic.h>
#ifdef __APPLE__
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <libproc.h>
#include <unistd.h>
#endif
#endif
#include <sys/resource.h>

#define TRACE_SLOTS 640u
#define TRACE_RUN_MOST 100000u
#define TRACE_WINDOW_US 5000000ull
#define TRACE_HITCH_US 50000ull
enum TraceField {
    // v1 prefix
    SEQ, INPUT_COUNT, INPUT_MASK, INPUT_US, POLL_US, DISPATCH_US, UPDATE_US,
    LAYOUT_US, PAINT_US, DRAWABLE_US, COMMIT_US, DISPLAY_US,
    LAYOUT_NODES, PAINT_NODES, REUSED_NODES,
    // v2
    SCHEDULED_US, GPU_START_US, GPU_END_US, KERNEL_START_US, KERNEL_END_US,
    IN_FLIGHT, ACQUIRE_START_US, REFRESH_US, NOMINAL_US,
    ROUTING_US, ACTIONS_US, RECONCILE_US, HOST_US,
    LONGEST_START_US, LONGEST_DURATION_US, LONGEST_KIND, TRIGGER,
    // v3. Effective mode at submit, including synchronized resize overrides.
    PRESENTATION_MODE,
    // v4. Transaction scheduling is distinct from presentation. A zero
    // presentedTime on a delivered callback differs from a pending callback.
    TRANSACTION_READY_US, PRESENT_CALLBACK_US, PRESENT_RESULT,
    // v5. What the frame cost. The last input is a number that only grows.
    LAST_INPUT, VIEW_CALLS, SHAPED_GLYPHS, UPLOAD_BYTES, WAKEUPS, PEAK_KIB, TRACE_FIELDS
};

typedef struct {
    uint64_t row[TRACE_FIELDS];
    _Atomic uint64_t display, callback;
    _Atomic uint64_t command[5];
    // When the frame's turn began to matter to somebody, or 0 for one that must not be a hitch.
    uint64_t start;
} TimingSlot;

// What a frame's PRESENT_RESULT says.
enum { PRESENT_NONE, PRESENT_AWAITED, PRESENT_TIMED, PRESENT_UNTIMED, PRESENT_UNSEEN };

typedef struct {
    _Atomic unsigned refs, in_flight;
    _Atomic uint64_t hitch;
    uint64_t frames;
    // Counted since the recorder began, since the last frame, and up to the last frame.
    uint64_t inputs, wakeups, uploaded;
    unsigned window;
    uint64_t pending[TRACE_FIELDS];
    uint64_t detail_start;
    unsigned detail_kind, capturing;
    // Nothing tells this host when a frame is on screen.
    unsigned unseen;
    // The length of a run that is kept whole, or 0 for the recorder of the last seconds. Alone,
    // every frame of the run waits until the GPU is done with it.
    uint64_t run;
    unsigned alone;
    uint64_t frozen[TRACE_SLOTS][TRACE_FIELDS];
    uint64_t frozen_seq, frozen_count;
    uint64_t capacity;
    TimingSlot slots[];
} FrameTrace;

// The clock of the platform's input events and presentation times.
static uint64_t trace_us(void) {
#ifdef __APPLE__
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000u;
#else
    struct timespec now;
    return clock_gettime(CLOCK_MONOTONIC, &now) ? 0 : (uint64_t)now.tv_sec * 1000000u + (uint64_t)now.tv_nsec / 1000u;
#endif
}

// Starts with one reference. The window number tells the captures of one process apart.
static FrameTrace *trace_new(uint64_t uploaded, uint64_t run) {
    static _Atomic unsigned windows;
    if (run > TRACE_RUN_MOST) return NULL;
    uint64_t capacity = run > TRACE_SLOTS ? run : TRACE_SLOTS;
    FrameTrace *t = calloc(1, sizeof(*t) + capacity * sizeof(t->slots[0]));
    if (!t) return NULL;
    t->run = run;
    t->capacity = capacity;
    atomic_init(&t->refs, 1);
    t->window = atomic_fetch_add(&windows, 1) + 1;
    t->uploaded = uploaded;
    return t;
}

static uint64_t trace_peak_kib(void) {
#if defined(__APPLE__) && TARGET_OS_OSX
    // A foreign archive may not import getrusage on macOS.
    struct rusage_info_v4 used;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&used)) return 0;
    return used.ri_lifetime_max_phys_footprint / 1024u;
#else
    struct rusage used;
    if (getrusage(RUSAGE_SELF, &used)) return 0;
#ifdef __APPLE__
    return (uint64_t)used.ru_maxrss / 1024u;
#else
    return (uint64_t)used.ru_maxrss;
#endif
#endif
}

// Where the frame of this number is, while the ring has not come round to it.
static TimingSlot *trace_slot(FrameTrace *t, uint64_t seq) {
    return &t->slots[(seq - 1u) % t->capacity];
}

static void trace_release(FrameTrace *t) {
    if (t && atomic_fetch_sub_explicit(&t->refs, 1, memory_order_acq_rel) == 1) free(t);
}

// A callback may run after the slot has been recycled or the window closed.
static int trace_publish(_Atomic uint64_t *field, uint64_t seq, uint64_t value) {
    uint64_t pending = ~seq;
    return atomic_compare_exchange_strong(field, &pending, value);
}

static uint64_t trace_value(_Atomic uint64_t *field, uint64_t seq) {
    uint64_t value = atomic_load(field);
    return value == ~seq ? 0 : value;
}

static void trace_resolve(TimingSlot *slot, uint64_t *row) {
    uint64_t display = atomic_load(&slot->display);
    int pending = display == ~row[SEQ];
    row[DISPLAY_US] = pending ? 0 : display;
    row[PRESENT_CALLBACK_US] = pending ? 0 : trace_value(&slot->callback, row[SEQ]);
    if (!row[COMMIT_US]) row[PRESENT_RESULT] = PRESENT_NONE;
    else if (row[PRESENT_RESULT] != PRESENT_UNSEEN)
        row[PRESENT_RESULT] = pending ? PRESENT_AWAITED : display ? PRESENT_TIMED : PRESENT_UNTIMED;
    for (unsigned i = 0; i < 5; ++i)
        row[SCHEDULED_US+i] = trace_value(&slot->command[i], row[SEQ]);
}

// Only defer animation-only work. The next input always gets its own
// frame, and an occluded window cannot suppress animation indefinitely.
static inline int trace_input_pending(FrameTrace *t, uint64_t now, uint32_t limit_us) {
    if (!t || !t->frames) return 0;
    TimingSlot *s = trace_slot(t, t->frames);
    uint64_t commit = s->row[COMMIT_US];
    return s->row[INPUT_COUNT] && commit && now >= commit && now - commit < limit_us
        && atomic_load(&s->display) == ~s->row[SEQ];
}

static uint64_t trace_start(const uint64_t *row) {
    return row[INPUT_US] ? row[INPUT_US] : row[POLL_US];
}

// The callbacks only publish an ID. The UI thread takes the copy before it
// can overwrite any history. A late presentation cannot replace a newer hitch.
static void trace_detect(FrameTrace *t, uint64_t seq, uint64_t start, uint64_t end) {
    if (!start || end <= start + TRACE_HITCH_US) return;
    uint64_t last = atomic_load(&t->hitch);
    while (last < seq && !atomic_compare_exchange_weak(&t->hitch, &last, seq)) {}
}

static void trace_freeze(FrameTrace *t) {
    if (t->run) return;
    uint64_t seq = atomic_load(&t->hitch);
    if (seq <= t->frozen_seq || seq > t->frames || t->frames - seq >= TRACE_SLOTS) return;
    uint64_t first = t->frames > TRACE_SLOTS ? t->frames - TRACE_SLOTS : 0;
    t->frozen_count = 0;
    t->frozen_seq = seq;
    for (uint64_t i = first; i < seq; ++i) {
        TimingSlot *slot = trace_slot(t, i + 1);
        uint64_t *row = t->frozen[t->frozen_count++];
        memcpy(row, slot->row, sizeof(slot->row));
        trace_resolve(slot, row);
    }
    uint64_t *last = t->frozen[t->frozen_count-1];
    // 1 = already slow on the CPU, 2 = crossed the threshold by display.
    last[TRIGGER] = !last[COMMIT_US] || last[COMMIT_US] > trace_start(last) + TRACE_HITCH_US ? 1 : 2;
}

// A turn starts when its poll returns. A draw without a preceding poll can occur on startup, and
// polls with no draw consume no history slots.
static void trace_begin(FrameTrace *t) {
    trace_freeze(t);
    t->detail_kind = t->capturing = 0;
    t->wakeups++;
    memset(t->pending, 0, sizeof(t->pending));
    t->pending[POLL_US] = trace_us();
}

// One event of the poll. `when` is 0 for one that says no time. Startup geometry is one of those
// and does not count, nor do key releases and frame ticks.
static void trace_input(FrameTrace *t, uint32_t kind, uint64_t when) {
    if (!((kind >= 1 && kind <= 6) || (kind == 8 && when) || kind == 13 || kind == 14)) return;
    uint64_t *row = t->pending;
    if (when && when <= row[POLL_US] && (!row[INPUT_US] || when < row[INPUT_US])) row[INPUT_US] = when;
    row[INPUT_MASK] |= 1ull << kind;
    row[INPUT_COUNT]++;
    t->inputs++;
}

static TimingSlot *trace_frame(FrameTrace *t, uint64_t uploaded) {
    if (!t) return NULL;
    trace_freeze(t);
    TimingSlot *slot = trace_slot(t, t->frames + 1);
    // A CPU hitch can be frozen before Metal is done. Collect its late
    // timestamps before the ring wraps, even if nobody ever exports it.
    uint64_t old = slot->row[SEQ];
    if (old <= t->frozen_seq && t->frozen_seq - old < t->frozen_count)
        trace_resolve(slot, t->frozen[t->frozen_count - 1 - (t->frozen_seq - old)]);
    memcpy(slot->row, t->pending, sizeof(t->pending));
    memset(t->pending, 0, sizeof(t->pending));
    slot->row[SEQ] = ++t->frames;
    slot->row[LAST_INPUT] = t->inputs;
    slot->row[UPLOAD_BYTES] = uploaded - t->uploaded;
    slot->row[WAKEUPS] = t->wakeups;
    slot->row[PEAK_KIB] = trace_peak_kib();
    // The turn that writes a capture down is slow because of it.
    slot->start = t->capturing ? 0 : trace_start(slot->row);
    t->uploaded = uploaded;
    t->wakeups = 0;
    atomic_store(&slot->display, ~t->frames);
    atomic_store(&slot->callback, ~t->frames);
    for (unsigned i = 0; i < 5; ++i) atomic_store(&slot->command[i], ~t->frames);
    return slot;
}

static void trace_commit(FrameTrace *t, TimingSlot *slot) {
    if (!slot) return;
    slot->row[IN_FLIGHT] = atomic_fetch_add(&t->in_flight, 1) + 1;
    slot->row[COMMIT_US] = trace_us();
    if (t->unseen) slot->row[PRESENT_RESULT] = PRESENT_UNSEEN;
    trace_detect(t, slot->row[SEQ], slot->start, slot->row[COMMIT_US]);
}

// Each transition closes the preceding span. Sums may be discontiguous,
// so only the longest single span carries a timestamp in the exported trace.
static void trace_detail(FrameTrace *t, unsigned kind, uint64_t now) {
    uint64_t *row = t->pending;
    if (t->detail_kind) {
        uint64_t elapsed = now - t->detail_start;
        row[ROUTING_US + t->detail_kind - 1] += elapsed;
        if (elapsed > row[LONGEST_DURATION_US]) {
            row[LONGEST_START_US] = t->detail_start;
            row[LONGEST_DURATION_US] = elapsed;
            row[LONGEST_KIND] = t->detail_kind;
        }
    }
    t->detail_kind = kind <= 4 ? kind : 0;
    t->detail_start = now;
}

// The end of dispatch, update, layout or paint.
static inline void trace_mark(FrameTrace *t, unsigned phase, uint64_t layout, uint64_t paint, uint64_t reuse) {
    if (phase < DISPATCH_US || phase > PAINT_US) return;
    uint64_t *row = t->pending;
    row[phase] = trace_us();
    if (phase == DISPATCH_US) trace_detail(t, 0, row[phase]);
    if (phase == PAINT_US) {
        row[LAYOUT_NODES] = layout;
        row[PAINT_NODES] = paint;
        row[REUSED_NODES] = reuse;
    }
}

static int trace_stamp(unsigned j) {
    return (j >= INPUT_US && j <= DISPLAY_US) || (j >= SCHEDULED_US && j <= KERNEL_END_US)
        || j == ACQUIRE_START_US || j == LONGEST_START_US
        || j == TRANSACTION_READY_US || j == PRESENT_CALLBACK_US;
}

// Enough bytes for any capture: a comma or bracket and at most 20 digits for every number.
static inline uint64_t trace_size(FrameTrace *t) {
    return t ? 256u + t->capacity * (TRACE_FIELDS * 21u + 2u) : 0u;
}

// Zero means unavailable, including an occluded window or a pending present.
// Frozen time is anchored to the hitch, independent of when it is saved.
// The origin is the uptime at time 0. Writes nothing without a frame to show.
static uint32_t trace_dump(FrameTrace *t, uint8_t *buf, size_t cap, int frozen) {
    if (!t || !buf) return 0;
    t->capturing = 1;
    trace_freeze(t);
    uint64_t end = trace_us();
    uint64_t first = t->frames > t->capacity ? t->frames - t->capacity : 0;
    uint64_t count = t->frames - first;
    if (frozen) {
        count = t->frozen_count;
        for (uint64_t i = 0; i < count; ++i) {
            uint64_t *row = t->frozen[i];
            TimingSlot *slot = trace_slot(t, row[SEQ]);
            if (slot->row[SEQ] == row[SEQ]) trace_resolve(slot, row);
        }
        if (count) {
            uint64_t *last = t->frozen[count-1];
            end = last[POLL_US];
            for (unsigned j = 0; j < TRACE_FIELDS; ++j)
                if (trace_stamp(j) && last[j] > end) end = last[j];
        }
    }
    uint64_t start = end > TRACE_WINDOW_US ? end - TRACE_WINDOW_US : 0;
    if (t->run && t->frames) start = trace_start(trace_slot(t, first + 1)->row) - 1;
    char run[64] = "";
    if (t->run) snprintf(run, sizeof(run), "\"run\":%llu,\"alone\":%s,", (unsigned long long)t->run, t->alone ? "true" : "false");
    int head = snprintf((char *)buf, cap, "{\"format\":\"hirsel.frame-trace.v5\",\"window\":%u,\"origin\":%llu,%s\"frames\":[",
                        t->window, (unsigned long long)start, run);
    if (head <= 0 || (size_t)head >= cap) return 0;
    size_t first_row = (size_t)head, pos = first_row;
    for (uint64_t i = 0; i < count; ++i) {
        TimingSlot *slot = trace_slot(t, first + i + 1);
        uint64_t *row = frozen ? t->frozen[i] : slot->row;
        if (row[POLL_US] <= start && !row[TRIGGER]) continue;
        if (!frozen) trace_resolve(slot, row);
        if (cap - pos < 4) return 0;
        if (pos > first_row) buf[pos++] = ',';
        buf[pos++] = '[';
        for (unsigned j = 0; j < TRACE_FIELDS; ++j) {
            uint64_t v = row[j];
            if (trace_stamp(j)) v = v > start && v <= end ? v - start : 0;
            int n = snprintf((char *)buf + pos, cap - pos, "%s%llu", j ? "," : "", (unsigned long long)v);
            if (n <= 0 || (size_t)n + 2 >= cap - pos) return 0;
            pos += (size_t)n;
        }
        buf[pos++] = ']';
    }
    if (pos == first_row || cap - pos < 2) return 0;
    buf[pos++] = ']';
    buf[pos++] = '}';
    return (uint32_t)pos;
}
