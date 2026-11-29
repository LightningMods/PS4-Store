#pragma once
#include <stdint.h>

/* Decodes one code point and advances *p. Invalid bytes come back as U+FFFD. */
static inline uint32_t utf8_next(const char** p) {
    const unsigned char* s = (const unsigned char*)*p;
    uint32_t c = s[0];
    int n = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
    if (n < 0) {
        *p += 1;
        return 0xFFFD;
    }
    if (n == 0) {
        *p += 1;
        return c;
    }
    c &= 0x3F >> n;
    for (int i = 1; i <= n; i++) {
        if ((s[i] & 0xC0) != 0x80) {
            *p += i;
            return 0xFFFD;
        }
        c = (c << 6) | (s[i] & 0x3F);
    }
    *p += n + 1;
    return c;
}
