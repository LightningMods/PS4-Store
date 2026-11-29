/*
 * Download + install jobs, one per app. Each runs on its own thread:
 * QUEUED -> DOWNLOADING -> INSTALLING -> DONE (or FAILED / CANCELLED).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { T_IDLE, T_QUEUED, T_DOWNLOADING, T_INSTALLING, T_DONE, T_FAILED, T_CANCELLED } tstate_t;

typedef struct {
    tstate_t state;
    float progress;  /* 0..1 within the current phase */
    uint64_t done, total;
    float speed;     /* bytes/s, smoothed */
    double finished_at;
    char error[96];
} task_view_t;

void tasks_init(int app_count);
void tasks_shutdown(void);
void tasks_start(int app);
void tasks_cancel(int app); /* only stops a download; an install the console accepted keeps going */
task_view_t tasks_get(int app);
int tasks_active(void); /* downloading or installing */
bool tasks_installed(int app);
void tasks_update(double now); /* main thread: starts queued jobs */
