/*
 * PS4 platform layer (OpenOrbis). Module loading, the jailbreak PRX, the BGFT install sequence and the
 * paths are carried over from the previous Store (basic_6/source/{main,common_init,installpkg}.c).
 */
#include <stdbool.h>
#include <stddef.h>
#include <orbis/AppInstUtil.h>
#include <orbis/_types/audio_out.h>
#include <orbis/_types/ime_dialog.h>
#include <orbis/UserService.h>
#include <orbis/Sysmodule.h>
#include <orbis/SystemService.h>
#include <orbis/libkernel.h>
#include <orbisGl.h>
#include <orbisPad.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "boot.h"
#include "gl.h"
#include "log.h"
#include "MsgDialog.h"
#include "thread.h"
#include "plat.h"

#define APP_DIR "/user/app/NPXS39041"
#define SYSMODULE_MESSAGE_DIALOG 0x00A4 /* libSceMsgDialog.sprx */

#define SYSMODULE_INTERNAL_SYSTEM_SERVICE 0x80000010
#define SYSMODULE_INTERNAL_USER_SERVICE 0x80000011
#define SYSMODULE_INTERNAL_PAD 0x80000024
#define SYSMODULE_INTERNAL_NETCTL 0x80000009
#define SYSMODULE_INTERNAL_NET 0x8000001C
#define SYSMODULE_INTERNAL_HTTP 0x8000000A
#define SYSMODULE_INTERNAL_SSL 0x8000000B
#define SYSMODULE_INTERNAL_COMMON_DIALOG 0x80000018
#define SYSMODULE_INTERNAL_SYSUTIL 0x80000026
#define SYSMODULE_INTERNAL_BGFT 0x8000002A
#define SYSMODULE_INTERNAL_APPINSTUTIL 0x80000014

/* ------------------------------------------------------------------ BGFT (private API, as in installpkg.h) */

enum { BGFT_TASK_OPTION_INVISIBLE = 0x2 };

struct bgft_download_param {
    int user_id;
    int entitlement_type;
    const char* id;
    const char* content_url;
    const char* content_ex_url;
    const char* content_name;
    const char* icon_path;
    const char* sku_id;
    int option;
    const char* playgo_scenario_id;
    const char* release_date;
    const char* package_type;
    const char* package_sub_type;
    unsigned long package_size;
};
struct bgft_download_param_ex {
    struct bgft_download_param param;
    unsigned int slot;
};
struct bgft_task_progress {
    unsigned int bits;
    int error_result;
    unsigned long length;
    unsigned long transferred;
    unsigned long length_total;
    unsigned long transferred_total;
    unsigned int num_index;
    unsigned int num_total;
    unsigned int rest_sec;
    unsigned int rest_sec_total;
    int preparing_percent;
    int local_copy_percent;
};
struct bgft_init_params {
    void* heap;
    size_t heap_size;
};

int sceBgftServiceInit(struct bgft_init_params* params);
int sceBgftServiceIntDownloadRegisterTaskByStorageEx(struct bgft_download_param_ex* params, int* task_id);
int sceBgftServiceDownloadStartTask(int task_id);
int sceBgftServiceDownloadGetProgress(int task_id, struct bgft_task_progress* progress);
int sysctlbyname(const char* name, void* oldp, size_t* oldlenp, const void* newp, size_t newlen);

/* liborbisPad / liborbisGl reference these debug hooks; the old Store stubbed them the same way */
void debugNetPrintf(int level, char* format, ...) {
    (void)level, (void)format;
}
unsigned char* orbisNfsGetFileContent(const char* filename) {
    (void)filename;
    return NULL;
}

/* ------------------------------------------------------------------ state */

static bool running = true;
static OrbisPadConfig* pad_conf;
static char temp_dir[300];
static char ua[64];
static pthread_mutex_t install_mu = PTHREAD_MUTEX_INITIALIZER;
static bool appinst_ready, bgft_ready;

static int (*jailbreak_me)(void);

static void log_lock(bool lock, void* ud) {
    if (lock) pthread_mutex_lock((pthread_mutex_t*)ud);
    else pthread_mutex_unlock((pthread_mutex_t*)ud);
}

static pthread_t main_thread;

/* The toolchain's <signal.h> carries musl/Linux values, but the PS4 kernel is FreeBSD: use its ABI directly. */
#define BSD_SA_ONSTACK 0x0001
#define BSD_SA_RESETHAND 0x0004
#define BSD_SA_SIGINFO 0x0040
#define BSD_SIGBUS 10
struct bsd_stack {
    void* ss_sp;
    size_t ss_size;
    int ss_flags;
};
/* FreeBSD amd64 ucontext_t: uc_mcontext starts at +16; in it rbp +72, mc_addr (fault address) +136, rip +160,
   rsp +184. siginfo_t si_addr is at +24. */
#define UC_REG(uc, off) (*(const uint64_t*)((const char*)(uc) + 16 + (off)))
#define ALT_STACK (64 * 1024)

/* Each thread gets its own signal stack, so a report is written even when the crash is a stack overflow. */
void plat_thread_setup(void) {
    struct bsd_stack ss = {malloc(ALT_STACK), ALT_STACK, 0};
    if (ss.ss_sp && sigaltstack((const stack_t*)&ss, NULL) != 0) free(ss.ss_sp);
}

static void put(int fd, const char* fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n > 0) write(fd, b, n < (int)sizeof b ? n : (int)sizeof b - 1);
}

/* Crash report for crash.txt: rip and a frame-pointer backtrace, plus &main so the addresses can be mapped back
   to build-ps4/store.elf (address - main_runtime + main_in_elf). No stdio or malloc: the heap may be broken. */
static void on_signal(int sig, void* si, void* ucv) {
    extern const char store_build_id[];
    extern int main(int, char**);
    int fd = open(APP_DIR "/logs/crash.txt", O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (fd >= 0) {
        uint64_t rip = ucv ? UC_REG(ucv, 160) : 0, rbp = ucv ? UC_REG(ucv, 72) : 0, rsp = ucv ? UC_REG(ucv, 184) : 0;
        uint64_t addr = ucv ? UC_REG(ucv, 136) : 0;
        put(fd, "signal %d build %s thread %s\n", sig, store_build_id,
            pthread_equal(pthread_self(), main_thread) ? "main" : "worker");
        put(fd, "fault_addr %#lx si_addr %#lx main %p\n", (unsigned long)addr,
            (unsigned long)(si ? *(const uint64_t*)((const char*)si + 24) : 0), (void*)main);
        put(fd, "rip %#lx rsp %#lx rbp %#lx (FreeBSD offsets; unverified on PS4)\n", (unsigned long)rip,
            (unsigned long)rsp, (unsigned long)rbp);
        /* raw dumps to pin down the PS4's real context layout: look for code addresses near main and stack
           addresses near this thread's stack */
        put(fd, "this frame %p\nsiginfo:", (void*)&fd);
        for (int i = 0; si && i < 8; i++) put(fd, " %#lx", (unsigned long)((const uint64_t*)si)[i]);
        put(fd, "\nucontext:\n");
        for (int i = 0; ucv && i < 80; i++)
            put(fd, "%s+%03x %#018lx", i % 4 ? "  " : (i ? "\n" : ""), i * 8, (unsigned long)((const uint64_t*)ucv)[i]);
        put(fd, "\nbacktrace (from rbp above):\n");
        /* walk saved rbp/return-address pairs; stop on anything that does not look like a frame */
        const uint64_t* fp = (const uint64_t*)rbp;
        for (int i = 0; i < 24 && fp && ((uintptr_t)fp & 7) == 0 && (uint64_t)(uintptr_t)fp >= rsp; i++) {
            put(fd, "  %#lx\n", (unsigned long)fp[1]);
            const uint64_t* next = (const uint64_t*)fp[0];
            if (next <= fp || (uintptr_t)next - (uintptr_t)fp > 8 * 1024 * 1024) break;
            fp = next;
        }
        close(fd);
    }
    _exit(128 + sig);
}

void plat_exit(int code) {
    log_info("[ps4] exit %d", code);
    sceSystemServiceLoadExec("exit", NULL);
    for (;;) sceKernelUsleep(100000); /* LoadExec does not return on success */
}

/* System message box with an OK button; blocks until it is closed. */
static void show_message(const char* msg) {
    if (sceSysmoduleLoadModule(SYSMODULE_MESSAGE_DIALOG) < 0) return;
    sceCommonDialogInitialize();
    sceMsgDialogInitialize();
    OrbisMsgDialogParam param;
    OrbisMsgDialogParamInitialize(&param);
    param.mode = ORBIS_MSG_DIALOG_MODE_USER_MSG;
    OrbisMsgDialogUserMessageParam user;
    memset(&user, 0, sizeof user);
    user.msg = msg;
    user.buttonType = ORBIS_MSG_DIALOG_BUTTON_TYPE_OK;
    param.userMsgParam = &user;
    if (sceMsgDialogOpen(&param) < 0) return;
    while (sceMsgDialogUpdateStatus() != ORBIS_COMMON_DIALOG_STATUS_FINISHED) sceKernelUsleep(16000);
    sceMsgDialogTerminate();
}

void plat_fatal(const char* fmt, ...) {
    char msg[512], box[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    log_fatal("[ps4] %s", msg);
    snprintf(box, sizeof box, "Store cannot start:\n%s\n\nLog: " APP_DIR "/logs/store.log", msg);
    show_message(box);
    plat_exit(1);
}

bool plat_init(int argc, char** argv) {
    (void)argc, (void)argv;
    /* the jailbreak PRX ships in the pkg, same as before */
    int prx = sceKernelLoadStartModule("/app0/Media/jb.prx", 0, NULL, 0, 0, 0);
    if (prx < 0) plat_fatal("Could not load /app0/Media/jb.prx (0x%08X)", (unsigned)prx);
    int ret = sceKernelDlsym(prx, "jailbreak_me", (void**)&jailbreak_me);
    if (ret < 0 || !jailbreak_me) plat_fatal("jailbreak_me not found in jb.prx (0x%08X)", (unsigned)ret);
    if ((ret = jailbreak_me()) != 0) plat_fatal("Jailbreak failed (%d)", ret);

    mkdir(APP_DIR "/logs", 0777);
    mkdir(APP_DIR "/storedata", 0777);
    unlink(APP_DIR "/logs/store.log");
    static pthread_mutex_t log_mu = PTHREAD_MUTEX_INITIALIZER;
    log_set_lock(log_lock, &log_mu);
    log_set_level(LOG_DEBUG);
    FILE* fp = fopen(APP_DIR "/logs/store.log", "w");
    if (fp) log_add_fp(fp, LOG_DEBUG);
    extern const char store_build_id[]; /* generated at link time by the Makefile */
    log_info("[ps4] Store (new UI) build %s", store_build_id);

    static const uint32_t mods[] = {SYSMODULE_INTERNAL_SYSTEM_SERVICE, SYSMODULE_INTERNAL_USER_SERVICE, SYSMODULE_INTERNAL_PAD,
                                    SYSMODULE_INTERNAL_NETCTL,          SYSMODULE_INTERNAL_NET,          SYSMODULE_INTERNAL_HTTP,
                                    SYSMODULE_INTERNAL_SSL,             SYSMODULE_INTERNAL_COMMON_DIALOG, SYSMODULE_INTERNAL_SYSUTIL,
                                    SYSMODULE_INTERNAL_BGFT,            SYSMODULE_INTERNAL_APPINSTUTIL};
    for (size_t i = 0; i < sizeof mods / sizeof mods[0]; i++)
        if ((ret = sceSysmoduleLoadModuleInternal(mods[i])) != 0) plat_fatal("System module 0x%x failed to load (0x%08X)", mods[i], (unsigned)ret);
    log_info("[ps4] system modules loaded");

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    main_thread = pthread_self();
    /* this libc's sa_sigaction macro names the wrong member */
    sa.__sa_handler.__sa_sigaction = (void (*)(int, struct __siginfo*, void*))on_signal;
    /* FreeBSD flag values; a fault inside the handler ends the process */
    sa.sa_flags = BSD_SA_SIGINFO | BSD_SA_RESETHAND | BSD_SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    plat_thread_setup();
    int sigs[] = {SIGSEGV, BSD_SIGBUS, SIGILL, SIGFPE, SIGABRT};
    for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++) sigaction(sigs[i], &sa, NULL);

    if (!orbisPadInit()) plat_fatal("Controller init failed");
    pad_conf = orbisPadGetConf();
    log_info("[ps4] pad ready");

    if ((ret = sceKernelLoadStartModule("/system/common/lib/libScePigletv2VSH.sprx", 0, NULL, 0, NULL, NULL)) < 0)
        plat_fatal("Piglet (libScePigletv2VSH) failed to load (0x%08X)", (unsigned)ret);
    sceSystemServiceHideSplashScreen();
    if ((ret = orbisGlInit(VW, VH)) <= 0) plat_fatal("OpenGL ES init failed (%d)", ret);
    /* liborbisGl leaves vsync off, so swaps return at once (the UI ran at 1000+ fps); plat_swap limits the
       rate instead. eglSwapInterval(1) is not an option: with it the first swaps never returned. */
    log_info("[ps4] GL ready");

    uint32_t sdk = 0;
    size_t len = sizeof sdk;
    sysctlbyname("kern.sdk_version", &sdk, &len, NULL, 0);
    snprintf(ua, sizeof ua, "StoreHAX/GL-0x%x", sdk);
    return true;
}

/* ------------------------------------------------------------------ audio */

/* libSceAudioOut is loaded at runtime, not linked: a library the system cannot resolve at launch stops the
   whole Store from starting, while a failed load here only means no music */
static int32_t (*sceAudioOutInit)(void);
static int32_t (*sceAudioOutOpen)(int32_t, int32_t, int32_t, uint32_t, uint32_t, uint32_t);
static int32_t (*sceAudioOutOutput)(int32_t, const void*);
static int32_t (*sceAudioOutClose)(int32_t);

static int audio_handle = -1;
static volatile int audio_quit;
static pthread_t audio_thread;
static audio_fn audio_cb;
static void* audio_user;

#define AUDIO_GRAIN 256 /* frames per sceAudioOutOutput, ~5.3 ms at 48 kHz */

static void* audio_main(void* arg) {
    (void)arg;
    static int16_t buf[2][AUDIO_GRAIN * 2];
    int b = 0;
    /* sceAudioOutOutput blocks until the previous grain has played, which paces this loop */
    while (!audio_quit) {
        audio_cb(buf[b], AUDIO_GRAIN, audio_user);
        sceAudioOutOutput(audio_handle, buf[b]);
        b ^= 1;
    }
    sceAudioOutOutput(audio_handle, NULL); /* wait for the last grain */
    return NULL;
}

static bool audio_lib_load(void) {
    int mod = sceKernelLoadStartModule("libSceAudioOut.sprx", 0, NULL, 0, NULL, NULL);
    if (mod < 0) mod = sceKernelLoadStartModule("/system/common/lib/libSceAudioOut.sprx", 0, NULL, 0, NULL, NULL);
    if (mod < 0) {
        log_warn("[ps4] no audio: libSceAudioOut did not load (0x%08X)", (unsigned)mod);
        return false;
    }
    if (sceKernelDlsym(mod, "sceAudioOutInit", (void**)&sceAudioOutInit) < 0 || sceKernelDlsym(mod, "sceAudioOutOpen", (void**)&sceAudioOutOpen) < 0 ||
        sceKernelDlsym(mod, "sceAudioOutOutput", (void**)&sceAudioOutOutput) < 0 || sceKernelDlsym(mod, "sceAudioOutClose", (void**)&sceAudioOutClose) < 0 ||
        !sceAudioOutInit || !sceAudioOutOpen || !sceAudioOutOutput || !sceAudioOutClose) {
        log_warn("[ps4] no audio: libSceAudioOut is missing functions");
        return false;
    }
    return true;
}

bool plat_audio_start(audio_fn fn, void* user) {
    log_info("[ps4] starting audio");
    if (!audio_lib_load()) return false;
    int ret = sceAudioOutInit();
    if (ret < 0) log_info("[ps4] sceAudioOutInit 0x%08X (already initialised is fine)", (unsigned)ret);
    int user_id = -1;
    sceUserServiceGetInitialUser(&user_id);
    audio_handle = sceAudioOutOpen(user_id, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, AUDIO_GRAIN, 48000, ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
    if (audio_handle < 0) /* the system user, as some homebrew does */
        audio_handle = sceAudioOutOpen(0xFF, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, AUDIO_GRAIN, 48000, ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
    if (audio_handle < 0) {
        log_warn("[ps4] no audio: sceAudioOutOpen 0x%08X (user %d)", (unsigned)audio_handle, user_id);
        return false;
    }
    audio_cb = fn;
    audio_user = user;
    audio_quit = 0;
    if (thread_start(&audio_thread, audio_main, NULL) != 0) {
        sceAudioOutClose(audio_handle);
        audio_handle = -1;
        return false;
    }
    log_info("[ps4] audio ready (port %d)", audio_handle);
    return true;
}

void plat_audio_stop(void) {
    if (audio_handle < 0) return;
    audio_quit = 1;
    pthread_join(audio_thread, NULL);
    sceAudioOutClose(audio_handle);
    audio_handle = -1;
}

void plat_shutdown(void) {
    plat_audio_stop();
    orbisPadFinish();
    orbisGlFinish();
}

bool plat_running(void) {
    return running;
}

void plat_poll(pad_state_t* p) {
    memset(p, 0, sizeof *p);
    if (orbisPadUpdate() != 0 || !pad_conf || !pad_conf->padDataCurrent) return;
    unsigned int b = pad_conf->padDataCurrent->buttons;
    static const struct {
        unsigned int o;
        uint32_t m;
    } map[] = {{ORBISPAD_UP, BTN_UP},         {ORBISPAD_DOWN, BTN_DOWN},     {ORBISPAD_LEFT, BTN_LEFT},
               {ORBISPAD_RIGHT, BTN_RIGHT},   {ORBISPAD_CROSS, BTN_CROSS},   {ORBISPAD_CIRCLE, BTN_CIRCLE},
               {ORBISPAD_TRIANGLE, BTN_TRIANGLE}, {ORBISPAD_SQUARE, BTN_SQUARE}, {ORBISPAD_L1, BTN_L1},
               {ORBISPAD_R1, BTN_R1},         {ORBISPAD_L2, BTN_L2},         {ORBISPAD_R2, BTN_R2},
               {ORBISPAD_OPTIONS, BTN_OPTIONS}, {ORBISPAD_TOUCH_PAD, BTN_TOUCHPAD}, {ORBISPAD_R3, BTN_R3}};
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if (b & map[i].o) p->held |= map[i].m;
    float lx = (pad_conf->padDataCurrent->leftStick.x - 128) / 127.f;
    float ly = (pad_conf->padDataCurrent->leftStick.y - 128) / 127.f;
    p->lx = lx > 0.15f || lx < -0.15f ? lx : 0;
    p->ly = ly > 0.15f || ly < -0.15f ? ly : 0;
}

void plat_quit(void) {
    running = false;
}

const char* plat_build_id(void) {
    extern const char store_build_id[];
    return store_build_id;
}

/* ------------------------------------------------------------------ system keyboard */

/* libSceImeDialog is loaded at runtime for the same reason as the audio library */
static int (*ime_init)(const OrbisImeDialogSetting*, void*);
static OrbisDialogStatus (*ime_status)(void);
static int (*ime_result)(OrbisDialogResult*);
static void (*ime_term)(void);
static bool ime_active;
static uint16_t ime_title[64], ime_text[260]; /* the dialog works in UTF-16 */

static bool ime_load(void) {
    if (ime_init) return true;
    int r = sceSysmoduleLoadModule(0x0096); /* SCE_SYSMODULE_IME_DIALOG */
    if (r < 0) log_warn("[ps4] IME dialog sysmodule 0x%08X", (unsigned)r);
    int mod = sceKernelLoadStartModule("libSceImeDialog.sprx", 0, NULL, 0, NULL, NULL);
    if (mod < 0) mod = sceKernelLoadStartModule("/system/common/lib/libSceImeDialog.sprx", 0, NULL, 0, NULL, NULL);
    if (mod < 0) {
        log_warn("[ps4] no keyboard: libSceImeDialog did not load (0x%08X)", (unsigned)mod);
        return false;
    }
    if (sceKernelDlsym(mod, "sceImeDialogInit", (void**)&ime_init) < 0 || sceKernelDlsym(mod, "sceImeDialogGetStatus", (void**)&ime_status) < 0 ||
        sceKernelDlsym(mod, "sceImeDialogGetResult", (void**)&ime_result) < 0 || sceKernelDlsym(mod, "sceImeDialogTerm", (void**)&ime_term) < 0 ||
        !ime_init || !ime_status || !ime_result || !ime_term) {
        log_warn("[ps4] no keyboard: libSceImeDialog is missing functions");
        ime_init = NULL;
        return false;
    }
    return true;
}

static void to_utf16(const char* s, uint16_t* out, size_t n) {
    size_t i = 0;
    for (; s && *s && i + 1 < n; s++) out[i++] = (unsigned char)*s; /* ASCII is all an address needs */
    out[i] = 0;
}

bool plat_text_begin(const char* title, const char* initial) {
    if (ime_active || !ime_load()) return false;
    memset(ime_text, 0, sizeof ime_text);
    to_utf16(title, ime_title, sizeof ime_title / 2);
    to_utf16(initial, ime_text, sizeof ime_text / 2);
    OrbisImeDialogSetting p;
    memset(&p, 0, sizeof p);
    p.userId = 0xFE; /* everyone, as the original Store did */
    p.type = ORBIS_TYPE_TYPE_URL;
    p.enterLabel = ORBIS_BUTTON_LABEL_DEFAULT;
    p.maxTextLength = 255;
    p.inputTextBuffer = (wchar_t*)ime_text;
    p.title = (const wchar_t*)ime_title;
    int r = ime_init(&p, NULL);
    if (r < 0) {
        log_warn("[ps4] sceImeDialogInit 0x%08X", (unsigned)r);
        return false;
    }
    ime_active = true;
    return true;
}

int plat_text_poll(char* out, int n) {
    if (!ime_active) return -1;
    OrbisDialogStatus st = ime_status();
    if (st == ORBIS_DIALOG_STATUS_RUNNING) return 0;
    int ret = -1;
    if (st == ORBIS_DIALOG_STATUS_STOPPED) {
        OrbisDialogResult res;
        memset(&res, 0, sizeof res);
        ime_result(&res);
        if (res.endstatus == ORBIS_DIALOG_OK) {
            int i = 0;
            for (; ime_text[i] && i + 1 < n; i++) out[i] = ime_text[i] < 0x80 ? (char)ime_text[i] : '?';
            out[i] = 0;
            ret = 1;
        }
    }
    ime_term();
    ime_active = false;
    return ret;
}

const char* plat_text_preview(void) {
    return NULL;
}

void plat_begin_frame(int* w, int* h) {
    *w = VW;
    *h = VH;
    glClearColor(0.02f, 0.02f, 0.027f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

void plat_swap(void) {
    static int swaps;
    if (swaps < 3) log_info("[ps4] swap %d", swaps); /* a stall in the first swaps shows up as the last line */
    orbisGlSwapBuffers();
    if (swaps < 3) log_info("[ps4] swap %d done", swaps);
    swaps++;
    /* never more than 60 frames a second, even if the swap does not wait for vsync */
    static double next;
    double now = plat_now();
    if (next > now) {
        sceKernelUsleep((unsigned)((next - now) * 1e6));
        next += 1.0 / 60;
    } else next = now + 1.0 / 60;
}

/* Wall-clock seconds since the process started. Not clock_gettime(CLOCK_MONOTONIC): the toolchain's value (1,
   from musl) is CLOCK_VIRTUAL on the PS4's FreeBSD kernel, i.e. this process's CPU time, which made every
   animation crawl and the frame limiter stall. */
double plat_now(void) {
    return sceKernelGetProcessTime() * 1e-6;
}

/* After jailbreak_me the process is out of its sandbox and /app0 no longer resolves; the pkg's files are
   reached through the pfsmnt mount instead (the old Store's asset_path did the same). */
const char* plat_asset_dir(void) {
    static const char* dir;
    if (!dir) dir = access("/mnt/sandbox/pfsmnt/NPXS39041-app0/assets", R_OK) == 0 ? "/mnt/sandbox/pfsmnt/NPXS39041-app0/assets"
                                                                                    : "/app0/assets";
    return dir;
}
const char* plat_data_dir(void) {
    return APP_DIR;
}
const char* plat_cover_dir(void) {
    return APP_DIR "/storedata";
}
const char* plat_temp_dir(void) {
    if (!temp_dir[0]) snprintf(temp_dir, sizeof temp_dir, "%s", settings.temp_path[0] ? settings.temp_path : APP_DIR "/downloads");
    return temp_dir;
}
const char* plat_user_agent(void) {
    return ua;
}
bool plat_is_ps5(void) {
    return false; /* this build is the PS4 app */
}

static bool appinst_init(void) {
    if (!appinst_ready) appinst_ready = sceAppInstUtilInitialize() == 0;
    return appinst_ready;
}

static bool bgft_init(void) {
    if (bgft_ready) return true;
    static struct bgft_init_params params;
    params.heap_size = 1024 * 1024;
    params.heap = calloc(1, params.heap_size);
    if (!params.heap) return false;
    bgft_ready = sceBgftServiceInit(&params) == 0;
    return bgft_ready;
}

bool plat_app_installed(const char* tid) {
    int exists = 0;
    pthread_mutex_lock(&install_mu);
    bool ok = appinst_init() && sceAppInstUtilAppExists(tid, &exists) == 0;
    pthread_mutex_unlock(&install_mu);
    return ok && exists;
}

int plat_install_pkg(const char* pkg, const char* tid_hint, const char* name, progress_fn cb, void* user) {
    char title_id[16] = {0}, label[128];
    int is_app = 0, task = -1, ret;
    (void)tid_hint;
    pthread_mutex_lock(&install_mu);
    if (!appinst_init() || !bgft_init()) {
        pthread_mutex_unlock(&install_mu);
        return -1;
    }
    ret = sceAppInstUtilGetTitleIdFromPkg(pkg, title_id, &is_app);
    if (ret) goto fail;
    snprintf(label, sizeof label, "%s", name && name[0] ? name : title_id);

    struct bgft_download_param_ex dp;
    memset(&dp, 0, sizeof dp);
    dp.param.entitlement_type = 5;
    dp.param.id = "";
    dp.param.content_url = pkg;
    dp.param.content_name = label;
    dp.param.icon_path = "/update/fakepic.png";
    dp.param.playgo_scenario_id = "0";
    dp.param.option = BGFT_TASK_OPTION_INVISIBLE;
    dp.slot = 0;
    ret = sceBgftServiceIntDownloadRegisterTaskByStorageEx(&dp, &task);
    if (ret == (int)0x80990088 || ret == (int)0x80990015) {
        /* already installed: the previous Store replaced it the same way */
        if ((ret = sceAppInstUtilAppUnInstall(title_id)) != 0) goto fail;
        ret = sceBgftServiceIntDownloadRegisterTaskByStorageEx(&dp, &task);
    }
    if (ret) goto fail;
    if ((ret = sceBgftServiceDownloadStartTask(task)) != 0) goto fail;
    pthread_mutex_unlock(&install_mu);

    for (;;) {
        struct bgft_task_progress pr;
        memset(&pr, 0, sizeof pr);
        ret = sceBgftServiceDownloadGetProgress(task, &pr);
        if (ret) break;
        if (pr.error_result) {
            ret = pr.error_result;
            break;
        }
        if (cb && pr.length) cb(user, pr.transferred, pr.length);
        if (pr.length && pr.transferred >= pr.length) break;
        usleep(100000);
    }
    unlink(pkg);
    return ret;
fail:
    pthread_mutex_unlock(&install_mu);
    log_error("[ps4] install %s failed: 0x%08X", pkg, (unsigned)ret);
    unlink(pkg);
    return ret ? ret : -1;
}

const char* plat_error_text(int code) {
    (void)code;
    return NULL; /* the UI shows the raw code */
}

void plat_screenshot(const char* path) {
    (void)path;
}
