/*
 * Platform layer. Everything console-specific lives behind this header:
 * platform_ps4.c on the PS4, platform_sdl.c for the desktop preview build.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Virtual canvas: the whole UI is laid out in 1920x1080 pixels. */
#define VW 1920
#define VH 1080

enum {
    BTN_UP = 1 << 0,
    BTN_DOWN = 1 << 1,
    BTN_LEFT = 1 << 2,
    BTN_RIGHT = 1 << 3,
    BTN_CROSS = 1 << 4,
    BTN_CIRCLE = 1 << 5,
    BTN_TRIANGLE = 1 << 6,
    BTN_SQUARE = 1 << 7,
    BTN_L1 = 1 << 8,
    BTN_R1 = 1 << 9,
    BTN_L2 = 1 << 10,
    BTN_R2 = 1 << 11,
    BTN_OPTIONS = 1 << 12,
    BTN_TOUCHPAD = 1 << 13, /* touchpad click: switches between the rail and the grid */
    BTN_R3 = 1 << 14,       /* right stick click: music on / off */
};

/* text entry: the system keyboard on the console (it draws itself over the app), typed keys on desktop.
   Poll once per frame: 0 still typing, 1 done (out holds the text), -1 cancelled or unavailable. */
bool plat_text_begin(const char* title, const char* initial);
int plat_text_poll(char* out, int n);
const char* plat_text_preview(void); /* the text so far where the platform has no keyboard UI of its own, else NULL */

void plat_quit(void);              /* leave the frame loop (Settings > Exit) */
const char* plat_build_id(void);

/* audio: the callback fills `frames` interleaved stereo S16 frames at 48 kHz on the platform's audio thread */
typedef void (*audio_fn)(int16_t* out, int frames, void* user);
bool plat_audio_start(audio_fn fn, void* user);
void plat_audio_stop(void);

typedef struct {
    uint32_t held;  /* buttons down this frame */
    float lx, ly;   /* left stick, -1..1, dead zone already applied */
} pad_state_t;

typedef void (*progress_fn)(void* user, uint64_t done, uint64_t total);

/* lifecycle */
bool plat_init(int argc, char** argv);
void plat_shutdown(void);
/* Leave the app. On the console this must replace returning from main, which the system reports as a
   crash (CE-34878-0). plat_fatal shows the message to the user first. */
void plat_exit(int code) __attribute__((noreturn));
void plat_fatal(const char* fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
/* per-thread setup (the console's crash handler needs a signal stack in every thread); thread_start calls it */
void plat_thread_setup(void);
bool plat_running(void);          /* false once the user asked to quit */
void plat_poll(pad_state_t* pad); /* pump events + read the pad */
void plat_begin_frame(int* fb_w, int* fb_h);
void plat_swap(void);
double plat_now(void); /* seconds, monotonic */

/* paths */
const char* plat_asset_dir(void); /* read-only app assets (fonts) */
const char* plat_data_dir(void);  /* writable: store.db, settings, logs */
const char* plat_cover_dir(void); /* writable: cached cover PNGs */
const char* plat_temp_dir(void);  /* writable: PKG downloads */
const char* plat_user_agent(void);

/* console specifics */
bool plat_is_ps5(void);
bool plat_app_installed(const char* title_id);
/* Installs a downloaded PKG. Blocks (call from a worker thread), reports progress, returns 0 on success
   or a console error code. Deletes the PKG when it is done with it. */
int plat_install_pkg(const char* pkg_path, const char* title_id, const char* name, progress_fn cb, void* user);
const char* plat_error_text(int code); /* short human text for an install error code (may return NULL) */

/* Desktop only: write the last rendered frame to a PNG (no-op on the console). */
void plat_screenshot(const char* path);
