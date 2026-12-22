// Deterministic tests for the flight recorder, independent of a window and VSync:
//
//   cc -Wall -Wextra -o out/frame_trace_test hosts/frame_trace_test.c && out/frame_trace_test
#undef NDEBUG
#define _GNU_SOURCE
#include <assert.h>
#include "frame_trace.h"

// A run keeps its first frame when the history would have lost it and the five seconds are over.
static void whole_run(void) {
    const uint64_t frames = TRACE_SLOTS + 260u, base = 20000000;
    FrameTrace *t = trace_new(0, frames);
    for (uint64_t i = 1; i <= frames; i++) {
        t->pending[POLL_US] = base + 100000 * i;
        TimingSlot *s = trace_frame(t, 100 * i);
        s->row[COMMIT_US] = base + 100000 * i + 60000;
        trace_detect(t, i, base + 100000 * i, s->row[COMMIT_US]);
    }
    assert(trace_publish(&trace_slot(t, 1)->display, 1, base + 170000));
    // As much later as a report could come.
    uint64_t size = trace_size(t);
    char *json = calloc(1, size + 1), start[128];
    assert(trace_dump(t, (uint8_t *)json, size, 0) > 2 && !trace_dump(t, (uint8_t *)json + size, 0, 0));
    int n = snprintf(start, sizeof(start), "{\"format\":\"hirsel.frame-trace.v5\",\"window\":%u,\"origin\":%llu,\"run\":%llu,\"alone\":false,\"frames\":[[1,",
                     t->window, (unsigned long long)base + 99999, (unsigned long long)frames);
    assert(n > 0 && !strncmp(json, start, (size_t)n));
    uint64_t rows = 0;
    for (char *p = strstr(json, "\"frames\":[") + 10; (p = strchr(p, '[')); p++) {
        unsigned long long id, poll;
        assert(sscanf(p, "[%llu,0,0,0,%llu,", &id, &poll) == 2);
        rows++;
        assert(id == rows && poll == 100000 * (rows - 1) + 1);
    }
    assert(rows == frames);
    free(json);
    trace_release(t);
}

int main(void) {
    whole_run();
    FrameTrace *t = trace_new(500, 0);
    uint8_t bytes[262144];
    assert(!trace_dump(t, bytes, sizeof(bytes), 1));
    uint64_t base = 10000000;
    assert(!trace_input_pending(NULL, base, 20000));
    assert(!trace_input_pending(t, base, 20000));
    t->pending[INPUT_COUNT] = 1;
    t->pending[POLL_US] = base;
    trace_detail(t, 1, base);
    trace_detail(t, 3, base + 5);
    trace_detail(t, 1, base + 61005);
    trace_detail(t, 0, base + 61009);
    t->inputs = 7;
    t->wakeups = 3;
    TimingSlot *s = trace_frame(t, 900);
    assert(s->row[LAST_INPUT] == 7 && s->row[UPLOAD_BYTES] == 400 && s->row[WAKEUPS] == 3);
    assert(s->row[ROUTING_US] == 9 && s->row[RECONCILE_US] == 61000);
    assert(s->row[LONGEST_KIND] == 3 && s->row[LONGEST_START_US] == base + 5);
    assert(s->row[LONGEST_DURATION_US] == 61000);
    trace_detect(t, 1, base, base + 50000);
    trace_detect(t, 1, 0, base + 50001);
    assert(!atomic_load(&t->hitch));
    s->row[COMMIT_US] = base + 62000;
    assert(trace_input_pending(t, base + 62001, 20000));
    assert(!trace_input_pending(t, base + 82000, 20000));
    trace_detect(t, 1, base, s->row[COMMIT_US]);
    trace_freeze(t);
    assert(t->frozen_seq == 1 && t->frozen[0][TRIGGER] == 1);
    assert(trace_publish(&s->command[2], 1, base + 63000));
    assert(t->frozen[0][PRESENT_RESULT] == 1);
    assert(trace_publish(&s->callback, 1, base + 70100));
    assert(trace_publish(&s->display, 1, base + 70000));
    assert(!trace_input_pending(t, base + 70100, 20000));
    for (unsigned i = 1; i <= TRACE_SLOTS; i++) {
        t->pending[POLL_US] = base + 70000 + 10000 * i;
        trace_frame(t, 900);
    }
    assert(!trace_publish(&s->display, 1, base + 80000));
    assert(!trace_publish(&s->callback, 1, base + 80100));
    assert(!trace_publish(&s->command[2], 1, base + 64000));
    assert(trace_dump(t, bytes, sizeof(bytes), 1) > 2);
    assert(t->frozen_count == 1 && t->frozen[0][DISPLAY_US] == base + 70000);
    assert(t->frozen[0][GPU_END_US] == base + 63000);
    assert(t->frozen[0][PRESENT_RESULT] == 2 && t->frozen[0][PRESENT_CALLBACK_US] == base + 70100);
    assert(trace_dump(t, bytes, 10, 1) == 0);
    // What a frame cost is counted since the one before it.
    assert(!t->slots[(t->frames - 1) % TRACE_SLOTS].row[UPLOAD_BYTES] && !t->wakeups);
    FrameTrace *other = trace_new(0, 0);
    assert(other->window != t->window);
    trace_release(other);
    uint64_t seq = t->frames;
    uint64_t start = s->row[POLL_US];
    s->row[COMMIT_US] = start + 100;
    trace_publish(&s->display, seq, start + 50001);
    trace_detect(t, seq, start, start + 50001);
    trace_detect(t, seq-1, start, start + 55000);
    trace_freeze(t);
    assert(t->frozen_seq == seq && t->frozen_count == TRACE_SLOTS);
    assert(t->frozen[TRACE_SLOTS-1][TRIGGER] == 2);
    assert(trace_dump(t, bytes, sizeof(bytes), 1) > 2);
    assert(!trace_dump(t, bytes, sizeof(bytes), 0));
    t->pending[POLL_US] = trace_us();
    s = trace_frame(t, 900);
    trace_commit(t, s);
    assert(s->row[IN_FLIGHT] == 1 && trace_dump(t, bytes, sizeof(bytes), 0) > 2);
    assert(t->frozen_seq == seq);
    assert(!trace_input_pending(t, s->row[COMMIT_US]+1, 20000));
    t->pending[INPUT_COUNT] = 1;
    s = trace_frame(t, 900);
    trace_commit(t, s);
    uint64_t at = s->row[COMMIT_US]+10;
    assert(trace_publish(&s->callback, s->row[SEQ], at));
    assert(trace_input_pending(t, at, 20000));
    assert(trace_publish(&s->display, s->row[SEQ], 0));
    assert(!trace_input_pending(t, at, 20000));
    trace_resolve(s, s->row);
    assert(!s->row[DISPLAY_US] && s->row[PRESENT_RESULT] == 3 && s->row[PRESENT_CALLBACK_US] == at);
    // The oldest time of a poll's input counts. What came without one, or claims to be from the
    // future, is an input all the same, but window geometry without one is not.
    trace_begin(t);
    uint64_t poll = t->pending[POLL_US], known = t->inputs;
    trace_input(t, 1, poll - 200);
    trace_input(t, 6, poll - 900);
    trace_input(t, 4, 0);
    trace_input(t, 2, poll + 1);
    trace_input(t, 7, poll - 5000);
    trace_input(t, 8, 0);
    assert(t->pending[INPUT_US] == poll - 900 && t->pending[INPUT_COUNT] == 4);
    assert(t->pending[INPUT_MASK] == (1u << 1 | 1u << 6 | 1u << 4 | 1u << 2) && t->inputs == known + 4);
    trace_input(t, 8, poll - 1000);
    assert(t->pending[INPUT_US] == poll - 1000 && t->pending[INPUT_COUNT] == 5);
    // Without anything that tells, no frame is said to be on screen or about to be.
    t->unseen = 1;
    s = trace_frame(t, 900);
    trace_commit(t, s);
    trace_resolve(s, s->row);
    assert(!s->row[DISPLAY_US] && s->row[PRESENT_RESULT] == PRESENT_UNSEEN);
    s = trace_frame(t, 900);
    trace_resolve(s, s->row);
    assert(s->row[PRESENT_RESULT] == PRESENT_NONE);
    trace_release(t);
    return 0;
}
