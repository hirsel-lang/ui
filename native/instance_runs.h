// Shared by the native renderers: brings one frame's copy of the instance stream up to date.
#pragma once

#include <stdint.h>
#include <string.h>

#define INSTANCE_WORDS 32u
#define INSTANCE_BYTES (INSTANCE_WORDS * sizeof(uint32_t))

// Copies the instances of `words` that differ from the first `held` words of `known` into both
// `known` and `target`, and returns the bytes written. `known` is `target` itself where the CPU
// reads that memory at full speed, and a shadow of it where it may be write-combined.
static uint64_t write_changed_instances(
    uint32_t *target, uint32_t *known, uint64_t held, const uint32_t *words, uint64_t len)
{
    uint64_t written = 0;
    uint64_t at = 0;
    while (at < len) {
        if (at < held && memcmp(words + at, known + at, INSTANCE_BYTES) == 0) {
            at += INSTANCE_WORDS;
            continue;
        }
        uint64_t from = at;
        do {
            at += INSTANCE_WORDS;
        } while (at < len && !(at < held && memcmp(words + at, known + at, INSTANCE_BYTES) == 0));
        size_t run = (size_t)(at - from) * sizeof(uint32_t);
        memcpy(target + from, words + from, run);
        if (known != target) memcpy(known + from, words + from, run);
        written += run;
    }
    return written;
}
