/*
 * Desktop preview build (macOS / Linux, SDL2 + OpenGL 2.1). Same UI code as the console.
 *
 * Keys: arrows = d-pad, Enter = cross, Esc/Backspace = circle, T = triangle, S = square,
 *       Q/E = L1/R1, 1/3 = L2/R2, F12 = screenshot, close the window to quit.
 *
 * Env: STORE_DB=path/to/store.db (skip the network), STORE_COVER_SOURCE=dir with <TID>/cover.png,
 *      STORE_PS5=1 (pretend to be a PS5), STORE_REAL_DOWNLOADS=1 (actually fetch PKGs).
 *
 * --script "w2 R R X w1.5 shot:out.png q" drives the pad for automated screenshots:
 *      U D L R X O T S L1 R1 L2 R2 press a button, wN waits N seconds, holdR:N holds right for N seconds,
 *      shot:path saves the frame, q quits.
 */
#include <SDL.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "gl.h"
#include "log.h"
#include "plat.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#include "stb_image_write.h"

static SDL_Window* win;
static SDL_GLContext ctx;
static bool running = true;
static char data_dir[512], cover_dir[600], temp_dir[600], asset_dir[512];
static int fb_w, fb_h;
static char pending_shot[512];

/* ---------------------------------------------------------------- script */
static char script[4096];
static char* script_pos;
static double script_wait_until;
static uint32_t script_buttons, script_hold;
static double script_hold_until;
static int script_release_frames;

static uint32_t btn_from(const char* t) {
    static const struct {
        const char* n;
        uint32_t b;
    } map[] = {{"U", BTN_UP},       {"D", BTN_DOWN},   {"L", BTN_LEFT},  {"R", BTN_RIGHT},   {"X", BTN_CROSS},
               {"O", BTN_CIRCLE},   {"T", BTN_TRIANGLE}, {"S", BTN_SQUARE}, {"L1", BTN_L1},    {"R1", BTN_R1},
               {"L2", BTN_L2},      {"R2", BTN_R2},    {"OPT", BTN_OPTIONS}, {"TP", BTN_TOUCHPAD}, {"R3", BTN_R3}};
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if (!strcmp(t, map[i].n)) return map[i].b;
    return 0;
}

/* ---------------------------------------------------------------- text entry */

static int text_state; /* 0 idle, 1 typing, 2 done, 3 cancelled */
static char text_buf[256];

bool plat_text_begin(const char* title, const char* initial) {
    if (text_state == 1) return false;
    log_info("[sdl] text prompt: %s (type, Enter to confirm, Esc to cancel)", title);
    snprintf(text_buf, sizeof text_buf, "%s", initial ? initial : "");
    text_state = 1;
    SDL_StartTextInput();
    return true;
}

int plat_text_poll(char* out, int n) {
    if (text_state == 1) return 0;
    int r = text_state == 2 ? 1 : -1;
    if (r == 1) snprintf(out, n, "%s", text_buf);
    text_state = 0;
    SDL_StopTextInput();
    return r;
}

const char* plat_text_preview(void) {
    return text_state == 1 ? text_buf : NULL;
}

static void text_event(const SDL_Event* e) {
    if (text_state != 1) return;
    size_t n = strlen(text_buf);
    if (e->type == SDL_TEXTINPUT && n + strlen(e->text.text) < sizeof text_buf) strcat(text_buf, e->text.text);
    else if (e->type == SDL_KEYDOWN && e->key.keysym.sym == SDLK_BACKSPACE && n) text_buf[n - 1] = 0;
    else if (e->type == SDL_KEYDOWN && (e->key.keysym.sym == SDLK_RETURN || e->key.keysym.sym == SDLK_KP_ENTER)) text_state = 2;
    else if (e->type == SDL_KEYDOWN && e->key.keysym.sym == SDLK_ESCAPE) text_state = 3;
}

static void script_text(const char* s) {
    if (text_state != 1) {
        log_warn("[script] text:%s with no prompt open", s);
        return;
    }
    snprintf(text_buf, sizeof text_buf, "%s", s);
    text_state = 2;
}

void plat_quit(void) {
    running = false;
}

const char* plat_build_id(void) {
    return "desktop preview";
}

static void script_step(void) {
    double now = plat_now();
    script_buttons = 0;
    if (script_release_frames > 0) {
        script_release_frames--;
        return;
    }
    if (script_hold) {
        if (now < script_hold_until) {
            script_buttons = script_hold;
            return;
        }
        script_hold = 0;
        script_release_frames = 1;
        return;
    }
    if (!script_pos || now < script_wait_until) return;
    while (*script_pos == ' ') script_pos++;
    if (!*script_pos) {
        script_pos = NULL;
        return;
    }
    char tok[512];
    int n = 0;
    while (script_pos[n] && script_pos[n] != ' ' && n < 511) tok[n] = script_pos[n], n++;
    tok[n] = 0;
    script_pos += n;
    if (tok[0] == 'w' && tok[1] >= '0' && tok[1] <= '9') script_wait_until = now + atof(tok + 1);
    else if (!strncmp(tok, "shot:", 5)) snprintf(pending_shot, sizeof pending_shot, "%s", tok + 5);
    else if (!strcmp(tok, "q")) running = false;
    else if (!strncmp(tok, "text:", 5)) script_text(tok + 5); /* finishes an open text prompt with this text */
    else if (!strncmp(tok, "hold", 4)) {
        char* c = strchr(tok, ':');
        if (c) {
            *c = 0;
            script_hold = btn_from(tok + 4);
            script_hold_until = now + atof(c + 1);
        }
    } else {
        script_buttons = btn_from(tok);
        script_release_frames = 1;
        if (!script_buttons) log_warn("[script] unknown token %s", tok);
    }
}

/* ---------------------------------------------------------------- lifecycle */

bool plat_init(int argc, char** argv) {
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--script") && i + 1 < argc) {
            snprintf(script, sizeof script, "%s", argv[++i]);
            script_pos = script;
        }
    log_set_level(LOG_INFO);
    const char* base = SDL_GetBasePath();
    snprintf(asset_dir, sizeof asset_dir, "%sassets", base ? base : "./");
    if (access(asset_dir, R_OK) != 0) snprintf(asset_dir, sizeof asset_dir, "assets");
    snprintf(data_dir, sizeof data_dir, "%s", getenv("STORE_DATA") ? getenv("STORE_DATA") : ".store-data");
    snprintf(cover_dir, sizeof cover_dir, "%s/covers", data_dir);
    snprintf(temp_dir, sizeof temp_dir, "%s/downloads", data_dir);
    mkdir(data_dir, 0777);
    char p[700];
    snprintf(p, sizeof p, "%s/installed", data_dir);
    mkdir(p, 0777);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        log_error("SDL_Init: %s", SDL_GetError());
        return false;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 1);
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, 4);
    int ww = getenv("STORE_WINDOW_W") ? atoi(getenv("STORE_WINDOW_W")) : 1280;
    win = SDL_CreateWindow("PKG-Zone Store (preview)", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, ww, ww * 9 / 16,
                           SDL_WINDOW_OPENGL | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE);
    if (!win) {
        SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 0);
        SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, 0);
        win = SDL_CreateWindow("PKG-Zone Store (preview)", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, ww, ww * 9 / 16,
                               SDL_WINDOW_OPENGL | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE);
    }
    if (!win) return false;
    ctx = SDL_GL_CreateContext(win);
    if (!ctx) return false;
    SDL_GL_SetSwapInterval(1);
    for (int i = 0; i < SDL_NumJoysticks(); i++)
        if (SDL_IsGameController(i)) SDL_GameControllerOpen(i);
    log_info("[sdl] GL %s, assets %s, data %s", glGetString(GL_VERSION), asset_dir, data_dir);
    return true;
}

/* ---------------------------------------------------------------- audio */

static SDL_AudioDeviceID audio_dev;
static audio_fn audio_cb;
static void* audio_user;

static void sdl_audio(void* u, Uint8* stream, int len) {
    (void)u;
    audio_cb((int16_t*)stream, len / 4, audio_user);
}

bool plat_audio_start(audio_fn fn, void* user) {
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        log_warn("[sdl] no audio: %s", SDL_GetError());
        return false;
    }
    audio_cb = fn;
    audio_user = user;
    SDL_AudioSpec want = {0}, got;
    want.freq = 48000;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = sdl_audio;
    audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &got, 0);
    if (!audio_dev) {
        log_warn("[sdl] no audio device: %s", SDL_GetError());
        return false;
    }
    SDL_PauseAudioDevice(audio_dev, 0);
    log_info("[sdl] audio on %s", SDL_GetCurrentAudioDriver());
    return true;
}

void plat_audio_stop(void) {
    if (audio_dev) SDL_CloseAudioDevice(audio_dev);
    audio_dev = 0;
}

void plat_shutdown(void) {
    plat_audio_stop();
    if (ctx) SDL_GL_DeleteContext(ctx);
    if (win) SDL_DestroyWindow(win);
    SDL_Quit();
}

void plat_exit(int code) {
    exit(code);
}

void plat_thread_setup(void) {}

void plat_fatal(const char* fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    log_fatal("%s", msg);
    exit(1);
}

bool plat_running(void) {
    return running;
}

void plat_poll(pad_state_t* pad) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT) running = false;
        text_event(&e);
        if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F12) snprintf(pending_shot, sizeof pending_shot, "shot-%ld.png", (long)time(NULL));
        if (e.type == SDL_CONTROLLERDEVICEADDED) SDL_GameControllerOpen(e.cdevice.which);
    }
    const Uint8* k = SDL_GetKeyboardState(NULL);
    uint32_t b = 0;
    if (k[SDL_SCANCODE_UP]) b |= BTN_UP;
    if (k[SDL_SCANCODE_DOWN]) b |= BTN_DOWN;
    if (k[SDL_SCANCODE_LEFT]) b |= BTN_LEFT;
    if (k[SDL_SCANCODE_RIGHT]) b |= BTN_RIGHT;
    if (k[SDL_SCANCODE_RETURN] || k[SDL_SCANCODE_SPACE]) b |= BTN_CROSS;
    if (k[SDL_SCANCODE_ESCAPE] || k[SDL_SCANCODE_BACKSPACE]) b |= BTN_CIRCLE;
    if (k[SDL_SCANCODE_T]) b |= BTN_TRIANGLE;
    if (k[SDL_SCANCODE_S]) b |= BTN_SQUARE;
    if (k[SDL_SCANCODE_Q]) b |= BTN_L1;
    if (k[SDL_SCANCODE_E]) b |= BTN_R1;
    if (k[SDL_SCANCODE_1]) b |= BTN_L2;
    if (k[SDL_SCANCODE_3]) b |= BTN_R2;
    if (k[SDL_SCANCODE_G]) b |= BTN_TOUCHPAD;
    if (k[SDL_SCANCODE_M]) b |= BTN_R3;
    if (k[SDL_SCANCODE_TAB]) b |= BTN_OPTIONS;
    if (text_state == 1) b = 0; /* keys are text while a prompt is open */
    float lx = 0;
    /* any game controller works too */
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        SDL_GameController* gc = SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i));
        if (!gc) continue;
        static const struct {
            SDL_GameControllerButton s;
            uint32_t b;
        } m[] = {{SDL_CONTROLLER_BUTTON_DPAD_UP, BTN_UP},       {SDL_CONTROLLER_BUTTON_DPAD_DOWN, BTN_DOWN},
                 {SDL_CONTROLLER_BUTTON_DPAD_LEFT, BTN_LEFT},   {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, BTN_RIGHT},
                 {SDL_CONTROLLER_BUTTON_A, BTN_CROSS},          {SDL_CONTROLLER_BUTTON_B, BTN_CIRCLE},
                 {SDL_CONTROLLER_BUTTON_Y, BTN_TRIANGLE},       {SDL_CONTROLLER_BUTTON_X, BTN_SQUARE},
                 {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, BTN_L1},  {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, BTN_R1},
                 {SDL_CONTROLLER_BUTTON_START, BTN_OPTIONS},    {SDL_CONTROLLER_BUTTON_BACK, BTN_TOUCHPAD},
                 {SDL_CONTROLLER_BUTTON_RIGHTSTICK, BTN_R3}};
        for (size_t j = 0; j < sizeof m / sizeof m[0]; j++)
            if (SDL_GameControllerGetButton(gc, m[j].s)) b |= m[j].b;
        if (SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 16000) b |= BTN_L2;
        if (SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16000) b |= BTN_R2;
        float ax = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX) / 32767.f;
        if (ax > 0.15f || ax < -0.15f) lx = ax;
    }
    script_step();
    b |= script_buttons;
    pad->held = b;
    pad->lx = lx;
    pad->ly = 0;
}

void plat_begin_frame(int* w, int* h) {
    SDL_GL_GetDrawableSize(win, &fb_w, &fb_h);
    *w = fb_w;
    *h = fb_h;
    glClearColor(0.02f, 0.02f, 0.027f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

void plat_swap(void) {
    if (pending_shot[0]) {
        plat_screenshot(pending_shot);
        pending_shot[0] = 0;
    }
    SDL_GL_SwapWindow(win);
}

void plat_screenshot(const char* path) {
    uint8_t* px = malloc((size_t)fb_w * fb_h * 4);
    if (!px) return;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, fb_w, fb_h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    /* bottom-up -> top-down, opaque */
    uint8_t* out = malloc((size_t)fb_w * fb_h * 3);
    for (int y = 0; y < fb_h; y++)
        for (int x = 0; x < fb_w; x++)
            for (int c = 0; c < 3; c++) out[((size_t)y * fb_w + x) * 3 + c] = px[((size_t)(fb_h - 1 - y) * fb_w + x) * 4 + c];
    stbi_write_png(path, fb_w, fb_h, 3, out, fb_w * 3);
    free(px);
    free(out);
    log_info("[sdl] screenshot %s (%dx%d)", path, fb_w, fb_h);
}

double plat_now(void) {
    return SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency();
}

const char* plat_asset_dir(void) {
    return asset_dir;
}
const char* plat_data_dir(void) {
    return data_dir;
}
const char* plat_cover_dir(void) {
    return cover_dir;
}
const char* plat_temp_dir(void) {
    return temp_dir;
}
const char* plat_user_agent(void) {
    return getenv("STORE_PS5") ? "StoreHAX/GL-PS5-preview" : "StoreHAX/GL-preview";
}
bool plat_is_ps5(void) {
    return getenv("STORE_PS5") != NULL;
}

bool plat_app_installed(const char* tid) {
    char p[700];
    snprintf(p, sizeof p, "%s/installed/%s", data_dir, tid);
    return access(p, F_OK) == 0;
}

int plat_install_pkg(const char* pkg, const char* tid, const char* name, progress_fn cb, void* user) {
    (void)name;
    /* pretend: the console's installer reports progress for a couple of seconds */
    for (int i = 0; i <= 100; i++) {
        if (cb) cb(user, i, 100);
        usleep(18000);
    }
    unlink(pkg);
    char p[700];
    snprintf(p, sizeof p, "%s/installed/%s", data_dir, tid);
    FILE* f = fopen(p, "w");
    if (f) fclose(f);
    return 0;
}

const char* plat_error_text(int code) {
    (void)code;
    return NULL;
}
