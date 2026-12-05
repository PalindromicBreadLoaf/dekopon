// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

// libounce does not export newlib's arc4random.
// This is a reminder to maybe make a PR for libounce that does this.

#include <cstddef>
#include <cstdint>

#include <switch.h>

extern "C" {

void arc4random_buf(void* buf, size_t len) {
    randomGet(buf, len);
}

uint32_t arc4random(void) {
    uint32_t value;
    randomGet(&value, sizeof(value));
    return value;
}

uint32_t arc4random_uniform(uint32_t upper_bound) {
    if (upper_bound < 2) {
        return 0;
    }
    const uint32_t min = -upper_bound % upper_bound;
    uint32_t value;
    do {
        value = arc4random();
    } while (value < min);
    return value % upper_bound;
}
}
