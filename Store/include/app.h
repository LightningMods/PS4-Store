#pragma once
#include "plat.h"

void app_init(void);
/* one frame: input, animation and drawing */
void app_frame(const pad_state_t* pad, double now, double dt);
void app_shutdown(void);
