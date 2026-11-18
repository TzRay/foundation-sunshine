#pragma once
#include <stdint.h>
#include <string.h>

// Deterministic carrier data for both ends of the offline UDP fixture. Every
// cycle differs so a stale, repeated or partial buffer fails the byte comparison.
static inline void paced_carrier(uint8_t* bytes, size_t length, uint64_t index) {
    for (size_t i = 0; i < length; ++i)
        bytes[i] = (uint8_t)(i * 17 + (i >> 9) + index * 31 + (index >> 8));
    memcpy(bytes, "\x72\xf8\x1f\x4e\x16\x00\x02\x00", 8);
}
