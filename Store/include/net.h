#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "plat.h"

void net_init(void);
/* Downloads url to dst (via dst.part, renamed on success). Returns 0, a negative curl error, or the HTTP status.
   cancel may be NULL; set *cancel to stop the transfer. */
int net_get_file(const char* url, const char* dst, progress_fn cb, void* user, volatile int* cancel);
/* Small GET into memory (NUL-terminated). Caller frees. NULL on failure. */
char* net_get_text(const char* url, size_t max_bytes);
