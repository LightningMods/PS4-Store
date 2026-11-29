/* Small animation helpers. Times are seconds. */
#pragma once
#include <math.h>

static inline float clampf(float v, float a, float b) {
    return v < a ? a : v > b ? b : v;
}
static inline float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

/* frame-rate independent exponential approach; rate ~ 1/seconds */
static inline float approach(float cur, float target, float rate, float dt) {
    return target + (cur - target) * expf(-rate * dt);
}

/* CSS cubic-bezier(x1, y1, x2, y2) */
static inline float bezier(float x1, float y1, float x2, float y2, float t) {
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    float u = t;
    for (int i = 0; i < 8; i++) { /* Newton on x(u) = t */
        float x = 3 * (1 - u) * (1 - u) * u * x1 + 3 * (1 - u) * u * u * x2 + u * u * u - t;
        float dx = 3 * (1 - u) * (1 - u) * x1 + 6 * (1 - u) * u * (x2 - x1) + 3 * u * u * (1 - x2);
        if (fabsf(dx) < 1e-5f) break;
        u -= x / dx;
        u = clampf(u, 0, 1);
    }
    return 3 * (1 - u) * (1 - u) * u * y1 + 3 * (1 - u) * u * u * y2 + u * u * u;
}

/* the site's --ease: cubic-bezier(0.22, 1, 0.36, 1) */
static inline float ease(float t) {
    return bezier(0.22f, 1.f, 0.36f, 1.f, t);
}
static inline float ease_in_out(float t) {
    return bezier(0.65f, 0.f, 0.35f, 1.f, t);
}

/* progress of an animation that started at t0 (after delay) and lasts dur, eased */
static inline float rise(double now, double t0, float delay, float dur) {
    return ease(clampf((float)((now - t0 - delay) / dur), 0, 1));
}

/* a value that runs from -> to over dur seconds once set */
typedef struct {
    float from, to;
    double t0;
    float dur;
} tween_t;

static inline float tween_get(const tween_t* tw, double now) {
    float t = tw->dur > 0 ? clampf((float)((now - tw->t0) / tw->dur), 0, 1) : 1;
    return lerpf(tw->from, tw->to, ease(t));
}
static inline void tween_to(tween_t* tw, float to, float dur, double now) {
    tw->from = tween_get(tw, now);
    tw->to = to;
    tw->t0 = now;
    tw->dur = dur;
}
static inline int tween_done(const tween_t* tw, double now) {
    return now - tw->t0 >= tw->dur;
}
