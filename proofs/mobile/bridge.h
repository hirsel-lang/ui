#pragma once
#include <stddef.h>
#include <stdint.h>
#define NOTES_FRAME_CAPACITY 16384
int notes_turn(const char *dir, const uint8_t *input, size_t count, uint8_t *frame, size_t *length);
