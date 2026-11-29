#pragma once
#include <stddef.h>
#include <stdint.h>

/* The UI's primary faces linked into the binary (PS4 only), or NULL when `file` is not embedded */
const uint8_t* fonts_embedded(const char* file, size_t* len);
