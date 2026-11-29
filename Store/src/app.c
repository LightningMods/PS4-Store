/*
 * The Store UI, modelled on pkg-zone.com:
 *
 *  home    the site's curved, infinitely looping cover rail with its "now" panel and intro block, or
 *          (touchpad, remembered) a flat grid of covers for people who prefer to see many at once
 *  search  triangle opens an on-screen keyboard that filters the rail live (name, title ID, author)
 *  detail  cross opens the app page; the cover flies from the rail into place; download + install
 *
 * Everything is immediate mode: each frame derives the picture from a few numbers that ease toward
 * their targets, so every change animates.
 */
#include "app.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "anim.h"
#include "audio.h"
#include "boot.h"
#include "catalog.h"
#include "covers.h"
#include "gfx.h"
#include "log.h"
#include "prefs.h"
#include "tasks.h"

/* ============================================================================================ tokens */

#define GUT 64.f
#define CARD 336.f
#define GAP 30.f
#define STEP (CARD + GAP)
#define RAIL_TOP 268.f /* cover top edge of the centred card */
#define RAIL_CY (RAIL_TOP + CARD / 2)
#define PERSPECTIVE 1400.f

/* grid view: 8 columns across the content width, 3 rows on screen between the tabs and the footer */
#define GCOLS 8
#define GROWS 3
#define GS 196.f
#define GGAP ((VW - 2 * GUT - GCOLS * GS) / (GCOLS - 1))
#define GROW (GS + 62.f)
#define GRID_TOP 232.f
#define GRID_BOTTOM 1000.f
#define GRID_SEARCH_BOTTOM 636.f /* just above the search keyboard panel (KB_PANEL_Y) */

static rgba BG, PANEL, PANEL2, LINE, LINE2, TEXT, DIM, DIMMER, OK, PS4C, PS5C;

static const tstyle T_MONO = {F_MONO, 15.f, 0.04f, true};
static const tstyle T_MONO_S = {F_MONO, 13.5f, 0.04f, true};
static const tstyle T_LABEL = {F_MONO, 14.f, 0.04f, true};
static const tstyle T_WORDMARK = {F_DISPLAY, 104.f, -0.065f, false};
static const tstyle T_INTRO = {F_DISPLAY, 58.f, -0.045f, false};
static const tstyle T_NOW_H = {F_DISPLAY, 44.f, -0.04f, false};
static const tstyle T_BODY = {F_BODY, 21.f, 0.f, false};
static const tstyle T_BTN = {F_MEDIUM, 21.f, -0.01f, false};
static const tstyle T_TITLE = {F_DISPLAY, 92.f, -0.045f, false};
static const tstyle T_EMPTY = {F_DISPLAY, 76.f, -0.045f, false};
static const tstyle T_META = {F_MONO_MED, 21.f, 0.02f, true};
static const tstyle T_QUERY = {F_DISPLAY, 50.f, -0.03f, false};
static const tstyle T_KEY = {F_MONO_MED, 20.f, 0.04f, true};

/* PlayStation button glyphs, tinted like the pad */
#define G_CROSS "\xE2\x9C\x95"
#define G_CIRCLE "\xE2\x97\x8B"
#define G_TRIANGLE "\xE2\x96\xB3"
#define G_SQUARE "\xE2\x96\xA1"
#define G_DOWN "\xE2\x86\x93"
#define G_CHECK "\xE2\x9C\x93"
#define G_DOT " \xC2\xB7 "
#define G_ARROW "\xE2\x86\x92"
#define G_LEFT "\xE2\x86\x90"

static void palette_init(void) {
    BG = RGB(0x050507);
    PANEL = RGB(0x0d0d12);
    PANEL2 = RGB(0x15151c);
    LINE = RGBA(0xffffff, 0.12f);
    LINE2 = RGBA(0xffffff, 0.24f);
    TEXT = RGB(0xf4f4f6);
    DIM = RGB(0x8b8b96);
    DIMMER = RGB(0x55555f);
    OK = RGB(0x57e38f);
    PS4C = RGB(0x4fb6f2);
    PS5C = RGB(0xff5a6e);
}

/* backdrop tints per category, from the site's data-tint rules */
static const uint32_t TINT_TOP[CAT_COUNT] = {0x0d1a3d, 0x2a0f18, 0x1b1240, 0x0c2230, 0x10203f, 0x24200a};
static const uint32_t TINT_BOTTOM[CAT_COUNT] = {0x5a2a0c, 0x5c1a12, 0x3d1a57, 0x0f3a35, 0x4a0f3a, 0x6b4a0c};

/* ============================================================================================ input */

typedef struct {
    uint32_t held, pressed, fire; /* fire = pressed or auto-repeat */
    float lx;
} input_t;

static void read_input(const pad_state_t* p, double now, input_t* in) {
    static uint32_t prev;
    static double down_at[16], next_at[16];
    in->held = p->held;
    in->pressed = p->held & ~prev;
    in->fire = in->pressed;
    in->lx = p->lx;
    const uint32_t repeats = BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT | BTN_L1 | BTN_R1 | BTN_SQUARE;
    for (int b = 0; b < 16; b++) {
        uint32_t m = 1u << b;
        if (!(repeats & m)) continue;
        if (in->pressed & m) {
            down_at[b] = now;
            next_at[b] = now + 0.32;
        } else if ((p->held & m) && now >= next_at[b]) {
            in->fire |= m;
            next_at[b] = now + (now - down_at[b] > 1.4 ? 0.045 : 0.075);
        }
    }
    prev = p->held;
}

/* ============================================================================================ state */

enum { KEY_CHAR, KEY_SPACE, KEY_DEL, KEY_CLEAR, KEY_DONE };
typedef struct {
    int row, col, span, action;
    char ch;
    const char* label;
} osk_key_t;

static osk_key_t keys[64];
static int nkeys;

static struct {
    double now, dt;
    bool ready;
    /* list */
    int* list;
    int nlist;
    char query[48];
    int console_filter; /* 0 any, 1 ps4, 2 ps5 */
    double list_t0;
    /* rail */
    float pos, target;
    bool stick;
    int sel_app; /* app index under the selection, -1 when empty */
    double sel_t0;
    /* grid: the same selection (U.target is the list index, never wrapping) laid out in rows */
    bool grid;
    tween_t view;       /* 0 rail, 1 grid */
    int grid_top_t;     /* first row on screen */
    float grid_top;     /* eased toward grid_top_t */
    float ring_x, ring_y; /* animated focus ring */
    bool music;
    /* settings */
    bool settings_open, typing, sources_dirty, reload_pending, input_lock;
    tween_t settings;
    int set_row, confirm_row; /* focused row; the source row waiting for a second square to be removed */
    float set_scroll, set_focus_y;
    /* search */
    bool search_open;
    tween_t search;
    int key;
    float key_x, key_y, key_w; /* animated focus rect */
    double key_press_t0;
    int key_pressed;
    /* detail */
    bool detail_open;
    tween_t detail;
    int det_app, det_prev_app;
    double det_open_t0, det_switch_t0;
    int det_dir;
    int det_focus;
    float det_focus_x, det_focus_w;
    int det_tab;
    float tab_x, tab_w;
    /* look */
    rgba glow_top, glow_bottom;
    /* toasts */
    struct {
        char text[96];
        rgba color;
        double t0;
    } toast[4];
    int ntoast;
    tstate_t* last_state; /* one per catalog app, sized on each load */
    double boot_t0;
} U;

static int mod(int a, int n) {
    return n ? ((a % n) + n) % n : 0;
}
static bool looping(void) {
    return !U.grid && U.nlist * STEP > VW * 1.15f;
}
static float clamp_target(float t) {
    if (looping() || !U.nlist) return t;
    return clampf(t, 0, (float)(U.nlist - 1));
}
static int sel_index(void) {
    return U.nlist ? mod((int)lroundf(U.target), U.nlist) : -1;
}

/* ============================================================================================ list */

static bool console_ok(const app_t* a) {
    if (U.console_filter == 1) return a->has_ps4;
    if (U.console_filter == 2) return a->has_ps5;
    return true;
}

static void rebuild_list(bool keep) {
    int prev = U.sel_app;
    if (!U.list) U.list = malloc(sizeof(int) * (catalog.count + 1));
    int n = catalog_search(U.query, U.list, catalog.count);
    int m = 0;
    for (int i = 0; i < n; i++)
        if (console_ok(&catalog.apps[U.list[i]])) U.list[m++] = U.list[i];
    U.nlist = m;
    int start = 0;
    if (keep && prev >= 0)
        for (int i = 0; i < m; i++)
            if (U.list[i] == prev) start = i;
    U.pos = U.target = (float)start;
    U.grid_top = (float)(U.grid_top_t = start / GCOLS);
    U.list_t0 = U.now;
    U.sel_app = m ? U.list[start] : -1;
    U.sel_t0 = U.now;
}

static void move_rail(float delta) {
    if (!U.nlist) return;
    U.target = clamp_target(roundf(U.target) + delta);
}

/* ============================================================================================ toasts */

static void toast(const char* text, rgba c) {
    if (U.ntoast == 4) {
        memmove(&U.toast[0], &U.toast[1], sizeof U.toast[0] * 3);
        U.ntoast = 3;
    }
    snprintf(U.toast[U.ntoast].text, sizeof U.toast[0].text, "%s", text);
    U.toast[U.ntoast].color = c;
    U.toast[U.ntoast].t0 = U.now;
    U.ntoast++;
}

static void watch_tasks(void) {
    for (int i = 0; i < catalog.count && U.last_state; i++) {
        task_view_t t = tasks_get(i);
        if (t.state != U.last_state[i]) {
            char msg[96];
            if (t.state == T_DONE) {
                snprintf(msg, sizeof msg, G_CHECK " %s installed", catalog.apps[i].name);
                toast(msg, OK);
            } else if (t.state == T_FAILED) {
                snprintf(msg, sizeof msg, "%s: %s", catalog.apps[i].name, t.error);
                toast(msg, PS5C);
            } else if (t.state == T_INSTALLING && U.last_state[i] == T_DOWNLOADING) {
                snprintf(msg, sizeof msg, G_DOWN " %s downloaded, installing", catalog.apps[i].name);
                toast(msg, TEXT);
            }
            U.last_state[i] = t.state;
        }
    }
}

/* ============================================================================================ drawing helpers */

static rgba glyph_color(const char* g) {
    if (!strcmp(g, G_CROSS)) return RGB(0x8fb4ff);
    if (!strcmp(g, G_CIRCLE)) return RGB(0xff7b8d);
    if (!strcmp(g, G_TRIANGLE)) return RGB(0x4fe0b0);
    if (!strcmp(g, G_SQUARE)) return RGB(0xf09cf0);
    return TEXT;
}

/* "[ ✕ VIEW ]"-style hint; returns width */
static float hint(float x, float y, const char* glyph, const char* label, rgba c, bool draw) {
    tstyle s = T_MONO_S;
    float w = 0;
    if (glyph) {
        rgba gc = glyph_color(glyph);
        gc.a = c.a;
        if (draw) gfx_text(s, x, y, glyph, gc);
        w += gfx_text_w(s, glyph) + 9;
    }
    if (draw) gfx_text(s, x + w, y, label, c);
    return w + gfx_text_w(s, label);
}

/* a row of hints laid out right to left from rx */
static void legend(float x, float y, const char* const* pairs, int n, rgba c) {
    for (int i = 0; i < n; i++) x += hint(x, y, pairs[i * 2], pairs[i * 2 + 1], c, true) + 30;
}

/* the website's .btn-solid / .btn-line; progress >= 0 fills it like a bar */
typedef struct {
    float x, y, w, h;
} box_t;

typedef struct {
    float x, y, s;
} sq_t;

static box_t button(float x, float y, const char* label, bool solid, rgba accent, float progress, float alpha, float min_w) {
    const float h = 66, pad = 30;
    float tw = gfx_text_w(T_BTN, label), w = tw + pad * 2;
    if (w < min_w) w = min_w;
    float base = y + h / 2 + 7.5f;
    float tx = x + (w - tw) / 2;
    if (progress >= 0) {
        gfx_rrect(x, y, w, h, 4, with_alpha(RGBA(0xffffff, 0.04f), alpha));
        gfx_rrect_line(x, y, w, h, 4, 1, with_alpha(LINE2, alpha));
        float fw = w * clampf(progress, 0, 1);
        if (fw > 0.5f) {
            gfx_rrect(x, y, fw < 8 ? 8 : fw, h, 4, with_alpha(TEXT, alpha));
            gfx_clip(x, y, fw, h);
            gfx_text(T_BTN, tx, base, label, with_alpha(BG, alpha));
            gfx_unclip();
            gfx_clip(x + fw, y, w - fw + 1, h);
            gfx_text(T_BTN, tx, base, label, with_alpha(TEXT, alpha));
            gfx_unclip();
        } else gfx_text(T_BTN, tx, base, label, with_alpha(TEXT, alpha));
    } else if (solid) {
        gfx_rrect(x, y, w, h, 4, with_alpha(accent, alpha));
        rgba fg = accent.r + accent.g + accent.b > 2.4f ? BG : RGB(0xffffff);
        gfx_text(T_BTN, tx, base, label, with_alpha(fg, alpha));
    } else {
        gfx_rrect(x, y, w, h, 4, with_alpha(RGBA(0xffffff, 0.02f), alpha));
        gfx_rrect_line(x, y, w, h, 4, 1, with_alpha(accent.a ? accent : LINE2, alpha));
        gfx_text(T_BTN, tx, base, label, with_alpha(TEXT, alpha));
    }
    return (box_t){x, y, w, h};
}

static void focus_ring(float x, float y, float w, float h, float a) {
    float pulse = 0.75f + 0.25f * sinf((float)U.now * 4.2f);
    gfx_rrect_line(x - 6, y - 6, w + 12, h + 12, 8, 2, with_alpha(TEXT, a * pulse));
}

/* the site's Cover fallback: gradient in the app's hue with its initials */
static void cover_fallback(float x, float y, float s, const app_t* a, float alpha) {
    float h = a ? a->hue : 220;
    rgba c0 = hsl(h, 0.4f, 0.20f, alpha), c1 = hsl(h + 40, 0.4f, 0.09f, alpha);
    gfx_quad_grad(x, y, s, s, c0, mix_rgba(c0, c1, 0.5f), c1, mix_rgba(c0, c1, 0.5f));
    gfx_glow(x + s * 0.3f, y + s * 0.2f, s * 0.75f, s * 0.75f, hsl(h, 0.7f, 0.55f, 0.5f * alpha));
    if (a) {
        tstyle t = {F_DISPLAY, s * 0.2f, -0.06f, false};
        float tw = gfx_text_w(t, a->initials);
        gfx_text(t, x + (s - tw) / 2, y + s / 2 + s * 0.07f, a->initials, RGBA(0xffffff, 0.85f * alpha));
    }
}

/* cover with fallback underneath and a 1px hairline ring, at (x, y) size s in the current transform */
static void cover(float x, float y, float s, int app, float alpha, float prio) {
    const app_t* a = app >= 0 ? &catalog.apps[app] : NULL;
    float fade = 0;
    const image_t* img = NULL;
    if (app >= 0) {
        covers_want(app, prio);
        img = covers_get(app, U.now, &fade);
    }
    if (!img || fade < 1) cover_fallback(x, y, s, a, alpha);
    if (img) {
        float c[4][3] = {{x, y, 0}, {x + s, y, 0}, {x + s, y + s, 0}, {x, y + s, 0}};
        gfx_image_quad(img, c, alpha * fade);
    }
    gfx_rrect_line(x, y, s, s, s * 0.0156f, 1, with_alpha(LINE, alpha));
}

static void time_ago(double t, char* out, int n) {
    double s = U.now - t;
    if (s < 60) snprintf(out, n, "just now");
    else if (s < 3600) snprintf(out, n, "%d min ago", (int)(s / 60));
    else snprintf(out, n, "%d h ago", (int)(s / 3600));
}

/* "v1.05", or a dash when the source gave no version (FPKGi lists may not) */
static const char* vlabel(const char* v) {
    static char buf[4][40];
    static int k;
    if (!v || !v[0]) return "\xE2\x80\x93";
    k = (k + 1) % 4;
    snprintf(buf[k], sizeof buf[k], "v%s", v);
    return buf[k];
}

/* "https://example.com" -> "example.com" */
static const char* host_of(const char* url) {
    const char* h = strstr(url, "://");
    return h ? h + 3 : url;
}

static void size_text(uint64_t b, char* out, int n) {
    if (b >= (1ull << 30)) snprintf(out, n, "%.2f GB", b / 1073741824.0);
    else if (b >= (1ull << 20)) snprintf(out, n, "%.1f MB", b / 1048576.0);
    else snprintf(out, n, "%.0f KB", b / 1024.0);
}

/* ============================================================================================ backdrop */

static void draw_backdrop(void) {
    int cat = U.sel_app >= 0 ? catalog.apps[U.sel_app].category : CAT_OTHER;
    if (U.detail_open || tween_get(&U.detail, U.now) > 0.01f) cat = catalog.apps[U.det_app].category;
    rgba top = RGB(TINT_TOP[cat]), bottom = RGB(TINT_BOTTOM[cat]);
    if (!U.glow_top.a) U.glow_top = top, U.glow_bottom = bottom;
    float k = 1 - expf(-(float)U.dt / 0.35f); /* ~0.8 s like the site's transition */
    U.glow_top = mix_rgba(U.glow_top, top, k);
    U.glow_bottom = mix_rgba(U.glow_bottom, bottom, k);

    gfx_rect(0, 0, VW, VH, BG);
    float t = (float)U.now;
    /* radial-gradient(120% 70% at 50% -10%) and (90% 55% at 50% 115%), drifting slowly */
    gfx_glow(VW / 2 + sinf(t * 0.11f) * 60, -0.1f * VH, VW * 0.82f, VH * 0.52f, U.glow_top);
    gfx_glow(VW / 2 + cosf(t * 0.09f) * 80, 1.15f * VH, VW * 0.66f, VH * 0.45f, U.glow_bottom);
    gfx_glow(VW / 2 + cosf(t * 0.09f) * 80, 1.15f * VH, VW * 0.4f, VH * 0.3f, with_alpha(U.glow_bottom, 0.6f));
}

/* ============================================================================================ rail */

typedef struct {
    int k;
    float off;
} slot_t;

static int cmp_slot(const void* a, const void* b) {
    float x = fabsf(((const slot_t*)a)->off), y = fabsf(((const slot_t*)b)->off);
    return x < y ? 1 : x > y ? -1 : 0;
}

static void draw_card(int k, float off, float alpha_mul, int hide_cover_app) {
    int n = U.nlist;
    bool skeleton = !U.ready;
    int i = skeleton ? mod(k, 9) : mod(k, n);
    int app = skeleton ? -1 : U.list[i];
    float x = off * STEP;
    float d = x / (VW / 2.f);
    float a = clampf(d, -1.7f, 1.7f);
    float z = powf(fabsf(a), 1.7f) * 150;
    float rot = -a * 26 * (float)M_PI / 180;
    float alpha = clampf(1 - fmaxf(0, fabsf(d) - 1.05f) * 1.6f, 0, 1) * alpha_mul;
    /* slide-in when the list changes, staggered outward from the centre */
    float in = rise(U.now, U.list_t0, fminf(fabsf(off), 6) * 0.045f, 0.9f);
    alpha *= in;
    if (alpha <= 0.003f) return;
    float centre = clampf(1 - fabsf(off) * 2, 0, 1);

    gfx_push_xform(xf_translate(VW / 2 + x, RAIL_CY + (1 - in) * 50, z));
    gfx_push_xform(xf_rot_y(rot));
    const float h = CARD / 2;

    /* shadow: 0 30px 60px -30px rgb(0 0 0 / .9) */
    gfx_glow(0, h + 4, h * 1.05f, 44, RGBA(0x000000, 0.75f * alpha));

    if (skeleton) {
        float wave = 0.5f + 0.5f * sinf((float)U.now * 3.2f - k * 0.7f);
        gfx_rrect(-h, -h, CARD, CARD, 5, with_alpha(mix_rgba(PANEL, PANEL2, wave), alpha));
        gfx_rrect(-h, -h - 30, CARD * 0.6f, 10, 2, with_alpha(mix_rgba(PANEL, PANEL2, wave), alpha));
    } else {
        const app_t* ap = &catalog.apps[app];
        if (app != hide_cover_app) cover(-h, -h, CARD, app, alpha, fabsf(off));
        else covers_want(app, 0);

        /* label row above the cover */
        char num[16], ver[40];
        snprintf(num, sizeof num, "(%03d) ", i + 1);
        snprintf(ver, sizeof ver, "%s", vlabel(ap->version));
        rgba lc = with_alpha(mix_rgba(DIM, TEXT, centre), alpha);
        float vw = gfx_text_right(T_LABEL, h, -h - 13, ver, lc);
        float nw = gfx_text(T_LABEL, -h, -h - 13, num, lc);
        gfx_text_fit(T_LABEL, -h + nw, -h - 13, CARD - nw - vw - 16, ap->name, lc);

        /* download / install progress on the cover */
        task_view_t t = tasks_get(app);
        bool busy = t.state == T_QUEUED || t.state == T_DOWNLOADING || t.state == T_INSTALLING;
        if (busy) {
            gfx_rect_vgrad(-h, h - 90, CARD, 90, RGBA(0, 0), RGBA(0x000000, 0.75f * alpha));
            float p = t.state == T_INSTALLING ? t.progress : t.state == T_DOWNLOADING ? t.progress : 0;
            gfx_rrect(-h + 16, h - 22, CARD - 32, 4, 2, with_alpha(RGBA(0xffffff, 0.22f), alpha));
            gfx_rrect(-h + 16, h - 22, (CARD - 32) * p, 4, 2, with_alpha(t.state == T_INSTALLING ? OK : TEXT, alpha));
            char pct[40];
            snprintf(pct, sizeof pct, "%s %d%%", t.state == T_INSTALLING ? "Installing" : t.state == T_QUEUED ? "Queued" : "Downloading",
                     (int)(p * 100));
            gfx_text(T_MONO_S, -h + 16, h - 38, pct, with_alpha(TEXT, alpha));
        }

        /* foot: fades in under the centred card */
        if (centre > 0.01f) {
            rgba fc = with_alpha(DIM, alpha * centre);
            float fy = h + 30 - (1 - centre) * 4;
            gfx_text(T_LABEL, -h, fy, ap->category_label, fc);
            char cnt[32], foot[64];
            format_count(ap->downloads, cnt, sizeof cnt);
            if (tasks_installed(app) && !busy) gfx_text_right(T_LABEL, h, fy, G_CHECK " Installed", with_alpha(OK, alpha * centre));
            else {
                if (ap->downloads < 0) snprintf(foot, sizeof foot, "%s", ap->size); /* lists without a download count */
                else snprintf(foot, sizeof foot, G_DOWN " %s", cnt);
                gfx_text_right(T_LABEL, h, fy, foot, fc);
            }
        }
    }
    gfx_pop_xform();
    gfx_pop_xform();
}

static void draw_rail(float alpha, float scale, int hide_cover_app) {
    int n = U.ready ? U.nlist : 9;
    if (!n) return;
    bool loop = U.ready ? looping() : false;
    float pos = U.ready ? U.pos : 4;
    int radius = (int)ceilf(VW / STEP / 2) + 2;
    slot_t slots[64];
    int ns = 0;
    int c = (int)lroundf(pos);
    if (loop) {
        for (int k = c - radius; k <= c + radius && ns < 64; k++) slots[ns++] = (slot_t){k, k - pos};
    } else {
        for (int k = 0; k < n && ns < 64; k++)
            if (fabsf(k - pos) <= radius) slots[ns++] = (slot_t){k, k - pos};
    }
    qsort(slots, ns, sizeof slots[0], cmp_slot);

    gfx_set_perspective(VW / 2.f, RAIL_TOP + CARD * 0.4f, PERSPECTIVE);
    if (scale != 1) {
        gfx_push_xform(xf_mul(xf_translate(VW / 2, RAIL_CY, 0), xf_mul(xf_scale(scale), xf_translate(-VW / 2, -RAIL_CY, 0))));
    }
    for (int s = 0; s < ns; s++) draw_card(slots[s].k, slots[s].off, alpha, hide_cover_app);
    if (scale != 1) gfx_pop_xform();

    /* .rail-progress: a short segment travelling along a 140px hairline */
    float pa = alpha * (1 - tween_get(&U.search, U.now));
    if (U.ready && U.nlist > 1 && pa > 0.002f) {
        alpha = pa;
        float py = RAIL_TOP + CARD + 74, w = fmaxf(10, 140.f / U.nlist);
        float p = fmodf(fmodf(U.pos, U.nlist) + U.nlist, U.nlist) / (U.nlist - 1);
        gfx_rect(VW / 2 - 70, py, 140, 1, with_alpha(LINE, alpha));
        gfx_rect(VW / 2 - 70 + fminf(1, p) * (140 - w), py - 0.5f, w, 2, with_alpha(TEXT, alpha));
    }
}

/* ============================================================================================ grid */

static int grid_rows(void) {
    return (U.nlist + GCOLS - 1) / GCOLS;
}

/* keep the selected row on screen: all GROWS rows normally, only the top one while the keyboard is up */
static void grid_follow(bool snap) {
    int i = sel_index();
    if (i < 0) return;
    int row = i / GCOLS, visible = U.search_open ? 1 : GROWS;
    if (row < U.grid_top_t) U.grid_top_t = row;
    if (row > U.grid_top_t + visible - 1) U.grid_top_t = row - visible + 1;
    int max_top = grid_rows() - (U.search_open ? 1 : GROWS);
    if (U.grid_top_t > max_top) U.grid_top_t = max_top;
    if (U.grid_top_t < 0) U.grid_top_t = 0;
    U.grid_top = snap ? (float)U.grid_top_t : approach(U.grid_top, (float)U.grid_top_t, 12, (float)U.dt);
    if (fabsf(U.grid_top - U.grid_top_t) < 0.001f) U.grid_top = (float)U.grid_top_t;
}

static sq_t grid_cell(int i) {
    return (sq_t){GUT + (i % GCOLS) * (GS + GGAP), GRID_TOP + (i / GCOLS - U.grid_top) * GROW, GS};
}

static void grid_move(int delta) {
    int n = U.nlist, i = sel_index();
    if (i < 0) return;
    int to = i + delta;
    if (delta == GCOLS && to >= n && i / GCOLS < grid_rows() - 1) to = n - 1; /* into a short last row */
    if (to < 0 || to >= n) {
        if (delta == -GCOLS || delta == GCOLS) return; /* up / down at the edge: stay put */
        to = to < 0 ? 0 : n - 1;
    }
    U.target = U.pos = (float)to;
}

static void draw_grid(float alpha, float search_t, int hide_cover_app) {
    bool skeleton = !U.ready;
    int n = skeleton ? GCOLS * GROWS : U.nlist;
    if (!n || alpha <= 0.002f) return;
    int sel = skeleton ? -1 : sel_index();
    /* the search keyboard slides over the lower rows: stop the grid at its top edge instead */
    float bottom = lerpf(GRID_BOTTOM, GRID_SEARCH_BOTTOM, ease(search_t));
    int first = (int)floorf(U.grid_top), last = (int)ceilf(U.grid_top + (bottom - GRID_TOP) / GROW);

    /* cells scrolling past the tabs row or into the footer are clipped */
    gfx_clip(0, GRID_TOP - 14, VW, bottom - GRID_TOP + 14);
    for (int row = first; row <= last; row++) {
        for (int col = 0; col < GCOLS; col++) {
            int i = row * GCOLS + col;
            if (i < 0 || i >= n) continue;
            sq_t c = grid_cell(i);
            if (c.y > bottom || c.y + GROW < GRID_TOP - 14) continue;
            /* slide-in when the list changes, row by row from the top of the screen */
            float in = rise(U.now, U.list_t0, fminf((row - first) * GCOLS + col, 18) * 0.022f, 0.7f);
            float a = alpha * in, y = c.y + (1 - in) * 30;
            if (a <= 0.003f) continue;

            if (skeleton) {
                float wave = 0.5f + 0.5f * sinf((float)U.now * 3.2f - i * 0.5f);
                rgba sk = with_alpha(mix_rgba(PANEL, PANEL2, wave), a);
                gfx_rrect(c.x, y, GS, GS, 4, sk);
                gfx_rrect(c.x, y + GS + 18, GS * 0.7f, 10, 2, sk);
                continue;
            }

            int app = U.list[i];
            const app_t* ap = &catalog.apps[app];
            bool on = i == sel;
            gfx_glow(c.x + GS / 2, y + GS + 4, GS * 0.55f, 26, RGBA(0x000000, 0.6f * a));
            float prio = fabsf((float)(i / GCOLS - sel / GCOLS)) + fabsf((float)(col - sel % GCOLS)) * 0.1f;
            if (app != hide_cover_app) cover(c.x, y, GS, app, a, prio);
            else covers_want(app, 0);

            task_view_t t = tasks_get(app);
            bool busy = t.state == T_QUEUED || t.state == T_DOWNLOADING || t.state == T_INSTALLING;
            if (busy) {
                float p = t.state == T_QUEUED ? 0 : t.progress;
                gfx_rect_vgrad(c.x, y + GS - 56, GS, 56, RGBA(0, 0), RGBA(0x000000, 0.75f * a));
                gfx_rrect(c.x + 12, y + GS - 16, GS - 24, 4, 2, with_alpha(RGBA(0xffffff, 0.22f), a));
                gfx_rrect(c.x + 12, y + GS - 16, (GS - 24) * p, 4, 2, with_alpha(t.state == T_INSTALLING ? OK : TEXT, a));
            }

            /* name, then installed / progress / category and downloads */
            rgba nc = with_alpha(on ? TEXT : mix_rgba(DIM, TEXT, 0.35f), a);
            gfx_text_fit(T_LABEL, c.x, y + GS + 28, GS, ap->name, nc);
            char meta[64], cnt[32];
            rgba mc = with_alpha(DIM, a);
            if (busy) {
                snprintf(meta, sizeof meta, "%s %d%%", t.state == T_INSTALLING ? "Installing" : t.state == T_QUEUED ? "Queued" : "Downloading",
                         (int)(t.progress * 100));
                mc = with_alpha(TEXT, a);
            } else if (tasks_installed(app)) {
                snprintf(meta, sizeof meta, G_CHECK " Installed");
                mc = with_alpha(OK, a);
            } else {
                format_count(ap->downloads, cnt, sizeof cnt);
                if (ap->downloads < 0) snprintf(meta, sizeof meta, "%s" G_DOT "%s", ap->category_label, ap->size);
                else snprintf(meta, sizeof meta, "%s" G_DOT G_DOWN " %s", ap->category_label, cnt);
            }
            gfx_text_fit(T_MONO_S, c.x, y + GS + 50, GS, meta, mc);
        }
    }

    /* focus ring glides between cells */
    if (sel >= 0 && hide_cover_app < 0) {
        sq_t c = grid_cell(sel);
        if (U.ring_x == 0 && U.ring_y == 0) U.ring_x = c.x, U.ring_y = c.y;
        U.ring_x = approach(U.ring_x, c.x, 20, (float)U.dt);
        U.ring_y = approach(U.ring_y, c.y, 20, (float)U.dt);
        focus_ring(U.ring_x, U.ring_y, GS, GS, alpha * rise(U.now, U.list_t0, 0.1f, 0.5f));
    }
    gfx_unclip();

    /* scroll position: a thin track at the right edge when there is more than a screen */
    int rows = grid_rows();
    if (!skeleton && rows > GROWS) {
        float th = bottom - GRID_TOP - 40, tx = VW - GUT / 2.f;
        float h = fmaxf(30, th * GROWS / rows), p = U.grid_top / (rows - GROWS);
        gfx_rect(tx, GRID_TOP, 1, th, with_alpha(LINE, alpha));
        gfx_rect(tx - 0.5f, GRID_TOP + clampf(p, 0, 1) * (th - h), 2, h, with_alpha(TEXT, alpha));
    }
}

/* ============================================================================================ view & music */

static void set_view(bool grid) {
    int i = sel_index();
    U.grid = grid;
    if (i >= 0) U.target = U.pos = (float)i; /* the rail may have wrapped past the ends */
    U.ring_x = U.ring_y = 0;
    grid_follow(true);
    tween_to(&U.view, grid ? 1 : 0, 0.5f, U.now);
    prefs.grid = grid;
    prefs_save();
}

static void set_music(bool on) {
    U.music = on;
    audio_set_enabled(on);
    toast(on ? "Music on" : "Music off", DIM);
    prefs.music = on;
    prefs_save();
}

/* ============================================================================================ home */

static void draw_topbar(float alpha) {
    float in = rise(U.now, U.boot_t0, 0, 0.9f);
    float y = 120 + (1 - in) * 30;
    float a = alpha * in;
    float x = GUT - 4;
    x += gfx_text(T_WORDMARK, x, y, "PKG", with_alpha(TEXT, a));
    x += gfx_text(T_WORDMARK, x, y, "-", with_alpha(DIMMER, a));
    gfx_text(T_WORDMARK, x, y, "Zone", with_alpha(TEXT, a));

    /* top right, like the site's nav: app count and the store label */
    char right[64];
    if (U.ready) snprintf(right, sizeof right, "Apps %d" G_DOT "HB-Store", catalog.count);
    else snprintf(right, sizeof right, "HB-Store");
    gfx_text_right(T_MONO, VW - GUT, 62, right, with_alpha(DIM, a));

    /* tabs row: search on the left, console segment on the right */
    float ty = 196;
    char s[96];
    if (U.query[0]) {
        snprintf(s, sizeof s, "[ " G_TRIANGLE " Search: \"%s\" ]", U.query);
        float w = gfx_text(T_MONO, GUT, ty, s, with_alpha(TEXT, a));
        snprintf(s, sizeof s, "%d result%s" G_DOT, U.nlist, U.nlist == 1 ? "" : "s");
        w += 18 + gfx_text(T_MONO, GUT + w + 18, ty, s, with_alpha(DIM, a));
        hint(GUT + w, ty, G_CIRCLE, "Clear", with_alpha(DIM, a), true);
    } else {
        float w = gfx_text(T_MONO, GUT, ty, "[ ", with_alpha(TEXT, a));
        w += hint(GUT + w, ty, G_TRIANGLE, "Search", with_alpha(TEXT, a), true);
        gfx_text(T_MONO, GUT + w, ty, " ]", with_alpha(TEXT, a));
    }

    /* .seg: ANY | PS4 | PS5, switched with L2 / R2 */
    const char* segs[3] = {"Any", "PS4", "PS5"};
    float sw[3], total = 0;
    for (int i = 0; i < 3; i++) total += (sw[i] = gfx_text_w(T_MONO, segs[i]) + 30);
    float sx = VW - GUT - total, sy = ty - 25, sh = 36;
    float hw = gfx_text_w(T_MONO_S, "L2/R2") + 18;
    gfx_text(T_MONO_S, sx - hw, ty, "L2/R2", with_alpha(DIMMER, a));
    gfx_rrect_line(sx, sy, total, sh, 3, 1, with_alpha(LINE, a));
    static float seg_x = -1;
    float tx = sx;
    for (int i = 0; i < U.console_filter; i++) tx += sw[i];
    if (seg_x < 0) seg_x = tx;
    seg_x = approach(seg_x, tx, 16, (float)U.dt);
    gfx_rrect(seg_x, sy, sw[U.console_filter], sh, 3, with_alpha(TEXT, a));
    float cx = sx;
    for (int i = 0; i < 3; i++) {
        if (i) gfx_rect(cx, sy, 1, sh, with_alpha(LINE, a));
        float on = clampf(1 - fabsf(seg_x - cx) / sw[i], 0, 1);
        gfx_text(T_MONO, cx + 15, ty, segs[i], with_alpha(mix_rgba(DIM, BG, on), a));
        cx += sw[i];
    }
}

static void draw_now(float x, float y, float w, float alpha) {
    if (U.sel_app < 0) return;
    const app_t* ap = &catalog.apps[U.sel_app];
    float e = rise(U.now, U.sel_t0, 0, 0.45f);
    float a = alpha * e;
    y += (1 - e) * 8;
    const float h = 236;
    gfx_rrect(x, y, w, h, 6, with_alpha(RGBA(0x0d0d12, 0.62f), alpha));
    gfx_rrect_line(x, y, w, h, 6, 1, with_alpha(LINE, alpha));
    float px = x + 26, py = y + 40;
    char lbl[96], cnt[32];
    snprintf(lbl, sizeof lbl, "(%03d/%03d)" G_DOT "%s", sel_index() + 1, U.nlist, ap->category_label);
    gfx_text(T_LABEL, px, py, lbl, with_alpha(DIM, a));
    gfx_text_fit(T_NOW_H, px, py + 56, w - 52, ap->name, with_alpha(TEXT, a));
    format_count(ap->downloads, cnt, sizeof cnt);
    if (ap->downloads < 0) snprintf(lbl, sizeof lbl, "%s%s%s", ap->size, ap->desc[0] ? G_DOT : "", ap->desc);
    else snprintf(lbl, sizeof lbl, "by %s" G_DOT "%s downloads", ap->author[0] ? ap->author : "unknown", cnt);
    gfx_text_fit((tstyle){F_BODY, 19, 0, false}, px, py + 92, w - 52, lbl, with_alpha(DIM, a));

    /* small .btn-line row */
    float bx = px, by = py + 118, bh = 46;
    char b2[64];
    task_view_t t = tasks_get(U.sel_app);
    bool busy = t.state == T_QUEUED || t.state == T_DOWNLOADING || t.state == T_INSTALLING;
    if (busy) snprintf(b2, sizeof b2, "%s %d%%", t.state == T_INSTALLING ? "Installing" : "Downloading", (int)(t.progress * 100));
    else
        snprintf(b2, sizeof b2, G_DOWN " %s" G_DOT "%s", ap->has_ps4 || !ap->has_ps5 ? "PS4" : "PS5",
                 vlabel(ap->has_ps4 || !ap->has_ps5 ? ap->version : ap->ps5_version));
    const char* glyphs[2] = {G_CROSS, G_SQUARE};
    const char* labels[2] = {"View", b2};
    for (int i = 0; i < 2; i++) {
        float bw = hint(0, 0, glyphs[i], labels[i], TEXT, false) + 36;
        gfx_rrect(bx, by, bw, bh, 4, with_alpha(RGBA(0xffffff, 0.02f), a));
        gfx_rrect_line(bx, by, bw, bh, 4, 1, with_alpha(i == 1 && busy ? OK : LINE2, a));
        hint(bx + 18, by + bh / 2 + 6, glyphs[i], labels[i], with_alpha(TEXT, a), true);
        bx += bw + 12;
    }
}

static void draw_footer(float alpha, const char* const* pairs, int n) {
    float y = 1046;
    gfx_rect(GUT, y - 34, VW - 2 * GUT, 1, with_alpha(LINE, alpha));
    gfx_text(T_MONO_S, GUT, y, "\xC2\xA9 PKG-Zone", with_alpha(DIM, alpha));
    float lw = 0;
    for (int i = 0; i < n; i++) lw += hint(0, 0, pairs[i * 2], pairs[i * 2 + 1], DIM, false) + 30;
    legend(VW / 2 - (lw - 30) / 2, y, pairs, n, with_alpha(DIM, alpha));
    char r[80], ago[32];
    int active = tasks_active();
    if (!U.ready) snprintf(r, sizeof r, "Syncing");
    else if (active) snprintf(r, sizeof r, G_DOWN " %d active", active);
    else if (boot_offline()) snprintf(r, sizeof r, "Offline" G_DOT "saved catalog");
    else {
        time_ago(boot_synced_at(), ago, sizeof ago);
        snprintf(r, sizeof r, "Synced %s", ago);
    }
    gfx_text_right(T_MONO_S, VW - GUT, y, r, with_alpha(active ? TEXT : DIM, alpha));
}

static void draw_home(float alpha, float search_t, int hide_cover_app) {
    if (alpha <= 0.002f) return;
    draw_topbar(alpha);

    if (U.ready && U.nlist == 0) {
        /* .empty */
        float e = rise(U.now, U.list_t0, 0, 0.6f);
        gfx_text_center(T_EMPTY, VW / 2, RAIL_CY + 10 + (1 - e) * 20, "Nothing here.", with_alpha(DIM, alpha * e));
        float w = hint(0, 0, G_CIRCLE, "Clear search", TEXT, false);
        hint(VW / 2 - w / 2, RAIL_CY + 80, G_CIRCLE, "Clear search", with_alpha(TEXT, alpha * e), true);
    } else if (boot_state() == BOOT_FAILED) {
        gfx_text_center(T_EMPTY, VW / 2, RAIL_CY - 10, "Can't reach the store.", with_alpha(TEXT, alpha));
        gfx_text_center(T_BODY, VW / 2, RAIL_CY + 46, boot_status(), with_alpha(DIM, alpha));
        float w = hint(0, 0, G_CROSS, "Try again", TEXT, false);
        hint(VW / 2 - w / 2, RAIL_CY + 110, G_CROSS, "Try again", with_alpha(TEXT, alpha), true);
    } else {
        float gv = tween_get(&U.view, U.now);
        if (gv < 0.998f) draw_rail(alpha * (1 - gv), (1 - 0.05f * (1 - alpha)) * (1 - 0.04f * gv), hide_cover_app);
        if (gv > 0.002f) draw_grid(alpha * gv, search_t, hide_cover_app);
    }

    /* .below.floating: dark gradient, intro on the left, the "now" panel on the right (rail view only) */
    float rail_a = alpha * (1 - tween_get(&U.view, U.now));
    float drop = ease(search_t) * 340;
    float ba = rail_a * (1 - search_t);
    gfx_rect_vgrad(0, 690, VW, 160, RGBA(0x050507, 0), RGBA(0x050507, 0.82f * rail_a));
    gfx_rect_vgrad(0, 850, VW, VH - 850, RGBA(0x050507, 0.82f * rail_a), RGBA(0x050507, 0.94f * rail_a));
    if (ba > 0.002f) {
        float col = (VW - 2 * GUT - 32) * 1.25f / 2.f;
        float in = rise(U.now, U.boot_t0, 0.1f, 0.9f);
        float iy = 790 + drop + (1 - in) * 24;
        gfx_text(T_LABEL, GUT, iy, "Homebrew store" G_DOT "PS4 / PS5", with_alpha(DIM, ba * in));
        tstyle t = T_INTRO;
        float lx = GUT, ly = iy + 74;
        float w1 = gfx_text(t, lx, ly, "Homebrew for your console.", with_alpha(TEXT, ba * in));
        (void)w1;
        gfx_text(t, lx, ly + 58, "Installed straight from the HB-Store.", with_alpha(DIM, ba * in));
        if (U.ready) draw_now(GUT + col + 32, 754 + drop, VW - 2 * GUT - col - 32, ba);
        else {
            /* SyncPill: what boot is doing */
            float px = GUT + col + 32, py = 900;
            char st[160];
            snprintf(st, sizeof st, "%s", boot_status());
            float pw = gfx_text_w(T_MONO_S, st) + 70;
            gfx_rrect(px, py, pw, 46, 23, with_alpha(RGBA(0x0d0d12, 0.7f), ba));
            gfx_rrect_line(px, py, pw, 46, 23, 1, with_alpha(LINE, ba));
            float sp = (float)U.now * 5;
            for (int i = 0; i < 3; i++)
                gfx_circle(px + 22 + i * 0 + cosf(sp + i * 2.1f) * 6, py + 23 + sinf(sp + i * 2.1f) * 6, 2.5f,
                           with_alpha(TEXT, ba * (0.4f + 0.2f * i)));
            gfx_text(T_MONO_S, px + 46, py + 28, st, with_alpha(TEXT, ba));
        }
    }

    static const char* rail_legend[] = {G_CROSS,    "View",      G_TRIANGLE, "Search", G_SQUARE,  "Download", "L1/R1",
                                        "Jump",     "Touchpad",  "Grid view", "R3",    "Music",   "Options",  "Settings"};
    static const char* grid_legend[] = {G_CROSS,    "View",      G_TRIANGLE, "Search", G_SQUARE,  "Download", "L1/R1",
                                        "Page",     "Touchpad",  "Rail view", "R3",    "Music",   "Options",  "Settings"};
    draw_footer(alpha * (1 - search_t), U.grid ? grid_legend : rail_legend, 7);
}

/* ============================================================================================ search */

static void keys_init(void) {
    const char* rows[3] = {"ABCDEFGHIJKLM", "NOPQRSTUVWXYZ", "1234567890-.'"};
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 13; c++) keys[nkeys++] = (osk_key_t){r, c, 1, KEY_CHAR, rows[r][c], NULL};
    keys[nkeys++] = (osk_key_t){3, 0, 5, KEY_SPACE, 0, "Space"};
    keys[nkeys++] = (osk_key_t){3, 5, 3, KEY_DEL, 0, "Delete"};
    keys[nkeys++] = (osk_key_t){3, 8, 2, KEY_CLEAR, 0, "Clear"};
    keys[nkeys++] = (osk_key_t){3, 10, 3, KEY_DONE, 0, "Done"};
}

#define KB_X GUT
#define KB_KEY 74.f
#define KB_GAP 10.f
#define KB_Y 778.f
#define KB_H 52.f
#define KB_PANEL_Y 652.f

static box_t key_box(const osk_key_t* k, float yoff) {
    return (box_t){KB_X + 30 + k->col * (KB_KEY + KB_GAP), KB_Y + yoff + k->row * (KB_H + 8), k->span * KB_KEY + (k->span - 1) * KB_GAP, KB_H};
}

static void key_move(int dr, int dc) {
    osk_key_t* k = &keys[U.key];
    if (dc) {
        int row = k->row, target = dc > 0 ? k->col + k->span : k->col - 1;
        if (target < 0) target = 12;
        if (target > 12) target = 0;
        for (int i = 0; i < nkeys; i++)
            if (keys[i].row == row && target >= keys[i].col && target < keys[i].col + keys[i].span) U.key = i;
    }
    if (dr) {
        int row = (k->row + dr + 4) % 4;
        float cc = k->col + k->span / 2.f;
        int best = U.key;
        float bd = 1e9f;
        for (int i = 0; i < nkeys; i++) {
            if (keys[i].row != row) continue;
            float d = fabsf(keys[i].col + keys[i].span / 2.f - cc);
            if (d < bd) bd = d, best = i;
        }
        U.key = best;
    }
}

static void search_close(void) {
    U.search_open = false;
    tween_to(&U.search, 0, 0.45f, U.now);
}

static void query_changed(void) {
    rebuild_list(false);
}

static void key_activate(void) {
    osk_key_t* k = &keys[U.key];
    size_t n = strlen(U.query);
    U.key_press_t0 = U.now;
    U.key_pressed = U.key;
    switch (k->action) {
        case KEY_CHAR:
            if (n < sizeof U.query - 1) U.query[n] = (char)(k->ch >= 'A' && k->ch <= 'Z' ? k->ch + 32 : k->ch), U.query[n + 1] = 0;
            break;
        case KEY_SPACE:
            if (n && n < sizeof U.query - 1 && U.query[n - 1] != ' ') U.query[n] = ' ', U.query[n + 1] = 0;
            break;
        case KEY_DEL:
            if (n) U.query[n - 1] = 0;
            break;
        case KEY_CLEAR: U.query[0] = 0; break;
        case KEY_DONE: search_close(); return;
    }
    query_changed();
}

static void draw_search(float t) {
    if (t <= 0.002f) return;
    float e = ease(t);
    float yoff = (1 - e) * 360;
    float a = e;
    float x = GUT, y = KB_PANEL_Y + yoff, w = VW - 2 * GUT, h = VH - 34 - KB_PANEL_Y;
    gfx_rrect(x, y, w, h, 6, with_alpha(RGBA(0x0d0d12, 0.82f), a));
    gfx_rrect_line(x, y, w, h, 6, 1, with_alpha(LINE, a));

    /* input line */
    float ix = x + 30, iy = y + 82;
    gfx_text(T_LABEL, ix, y + 36, "Search" G_DOT "name, title ID, author", with_alpha(DIM, a));
    float qw = 0;
    if (U.query[0]) qw = gfx_text(T_QUERY, ix, iy + 22, U.query, with_alpha(TEXT, a));
    else gfx_text(T_QUERY, ix + 42, iy + 22, U.grid ? "Type to filter the grid" : "Type to filter the rail", with_alpha(DIMMER, a));
    /* .cursor: blinking block */
    if (fmodf((float)U.now, 1.05f) < 0.525f) gfx_rect(ix + qw + 4, iy - 16, 26, 42, with_alpha(TEXT, a));
    char res[32];
    snprintf(res, sizeof res, "%03d result%s", U.nlist, U.nlist == 1 ? "" : "s");
    gfx_text_right(T_MONO, x + 30 + 13 * KB_KEY + 12 * KB_GAP, y + 36, res, with_alpha(U.nlist ? TEXT : PS5C, a));

    /* keys */
    osk_key_t* fk = &keys[U.key];
    box_t fb = key_box(fk, yoff);
    if (U.key_w <= 0) U.key_x = fb.x, U.key_y = fb.y, U.key_w = fb.w;
    U.key_x = approach(U.key_x, fb.x, 22, (float)U.dt);
    U.key_y = approach(U.key_y, fb.y, 22, (float)U.dt);
    U.key_w = approach(U.key_w, fb.w, 22, (float)U.dt);
    for (int i = 0; i < nkeys; i++) {
        box_t b = key_box(&keys[i], yoff);
        gfx_rrect(b.x, b.y, b.w, b.h, 4, with_alpha(RGBA(0xffffff, 0.03f), a));
        gfx_rrect_line(b.x, b.y, b.w, b.h, 4, 1, with_alpha(LINE, a));
    }
    /* the sliding focus block (btn-solid), with a press pop */
    float pop = U.key_pressed == U.key ? 1 - rise(U.now, U.key_press_t0, 0, 0.25f) : 0;
    float g = pop * 4;
    gfx_rrect(U.key_x + g, U.key_y + g, U.key_w - 2 * g, KB_H - 2 * g, 4, with_alpha(TEXT, a));
    for (int i = 0; i < nkeys; i++) {
        box_t b = key_box(&keys[i], yoff);
        char s[2] = {keys[i].ch, 0};
        const char* lbl = keys[i].label ? keys[i].label : s;
        /* text colour follows the focus block as it slides over */
        float over = clampf(1 - fabsf((b.x + b.w / 2) - (U.key_x + U.key_w / 2)) / (b.w / 2 + 6), 0, 1) *
                     clampf(1 - fabsf(b.y - U.key_y) / 40, 0, 1);
        tstyle ks = T_KEY;
        if (keys[i].label) ks.size = 16;
        gfx_text_center(ks, b.x + b.w / 2, b.y + 33, lbl, with_alpha(mix_rgba(TEXT, BG, over), a));
    }

    /* right column: best match + controls */
    float rx = x + 30 + 13 * KB_KEY + 12 * KB_GAP + 60, rw = x + w - 30 - rx;
    gfx_text(T_LABEL, rx, y + 36, U.query[0] ? "Best match" : "Selected", with_alpha(DIM, a));
    if (U.sel_app >= 0) {
        const app_t* ap = &catalog.apps[U.sel_app];
        cover(rx, y + 60, 112, U.sel_app, a, 0);
        gfx_text_fit((tstyle){F_DISPLAY, 30, -0.03f, false}, rx + 130, y + 100, rw - 130, ap->name, with_alpha(TEXT, a));
        char sub[96];
        snprintf(sub, sizeof sub, "%s" G_DOT "%s", ap->category_label, vlabel(ap->version));
        gfx_text_fit(T_LABEL, rx + 130, y + 134, rw - 130, sub, with_alpha(DIM, a));
    }
    float ly = y + 250;
    hint(rx, ly, G_CROSS, "Type", with_alpha(DIM, a), true);
    hint(rx + rw / 2, ly, G_SQUARE, "Delete", with_alpha(DIM, a), true);
    hint(rx, ly + 36, "L1/R1", "Browse", with_alpha(DIM, a), true);
    hint(rx + rw / 2, ly + 36, G_CIRCLE, "Done", with_alpha(DIM, a), true);
    hint(rx, ly + 72, "R2", "Open match", with_alpha(DIM, a), true);
}

/* ============================================================================================ detail */

#define DC_X 64.f
#define DC_Y 140.f
#define DC_S 600.f
#define RX (DC_X + DC_S + 72.f)
#define RW (VW - GUT - RX)

static sq_t rail_cover_rect(void) {
    /* where the selected cover sits on screen: its grid cell, or the centred card (flat, z = 0 when settled) */
    if (U.grid) return grid_cell(sel_index() < 0 ? 0 : sel_index());
    float off = U.pos - roundf(U.pos);
    return (sq_t){VW / 2 - CARD / 2 - off * STEP, RAIL_TOP, CARD};
}

static void open_detail(void) {
    if (U.sel_app < 0) return;
    U.detail_open = true;
    U.det_app = U.det_prev_app = U.sel_app;
    U.det_open_t0 = U.now;
    U.det_switch_t0 = -10;
    U.det_focus = 0;
    U.det_tab = catalog.apps[U.det_app].desc[0] ? 0 : 1;
    U.det_focus_w = 0;
    U.tab_w = 0;
    tween_to(&U.detail, 1, 0.75f, U.now);
}

static void close_detail(void) {
    U.detail_open = false;
    tween_to(&U.detail, 0, 0.6f, U.now);
}

static void detail_switch(int dir) {
    move_rail((float)dir);
    U.pos = U.target; /* the rail is hidden; keep it settled so closing lands on the card */
    int i = sel_index();
    if (i < 0) return;
    U.det_prev_app = U.det_app;
    U.det_app = U.list[i];
    U.sel_app = U.det_app;
    U.sel_t0 = U.now;
    U.det_switch_t0 = U.now;
    U.det_dir = dir;
    U.det_tab = catalog.apps[U.det_app].desc[0] ? 0 : 1;
}

/* label for the primary action and how full its bar is */
static const char* primary_label(int app, char* buf, int n, float* progress, bool* solid) {
    const app_t* ap = &catalog.apps[app];
    task_view_t t = tasks_get(app);
    *progress = -1;
    *solid = true;
    bool ps5 = plat_is_ps5() && ap->has_ps5;
    const char* v = ps5 ? ap->ps5_version : ap->version;
    const char* sz = ps5 ? ap->ps5_size : ap->size;
    char spd[32] = "";
    switch (t.state) {
        case T_QUEUED:
            *progress = 0;
            snprintf(buf, n, "Waiting for a free slot\xE2\x80\xA6");
            break;
        case T_DOWNLOADING:
            *progress = t.progress;
            if (t.speed > 0) {
                size_text((uint64_t)t.speed, spd, sizeof spd);
                snprintf(buf, n, "Downloading %d%%" G_DOT "%s/s", (int)(t.progress * 100), spd);
            } else snprintf(buf, n, "Downloading %d%%", (int)(t.progress * 100));
            break;
        case T_INSTALLING:
            *progress = t.progress;
            snprintf(buf, n, "Installing %d%%", (int)(t.progress * 100));
            break;
        case T_DONE: snprintf(buf, n, G_CHECK " Installed" G_DOT "%s", vlabel(v)); *solid = false; break;
        case T_FAILED: snprintf(buf, n, "Try again" G_DOT "%s", vlabel(v)); break;
        default:
            if (tasks_installed(app)) snprintf(buf, n, "Reinstall" G_DOT "%s" G_DOT "%s", vlabel(v), sz), *solid = false;
            else snprintf(buf, n, G_DOWN " Download & install" G_DOT "%s" G_DOT "%s", vlabel(v), sz);
    }
    return buf;
}

static void detail_activate(void) {
    int app = U.det_app;
    task_view_t t = tasks_get(app);
    if (U.det_focus == 0) {
        if (t.state == T_DOWNLOADING || t.state == T_QUEUED || t.state == T_INSTALLING) return;
        tasks_start(app);
    } else {
        if (t.state == T_DOWNLOADING || t.state == T_QUEUED) {
            tasks_cancel(app);
            toast("Download cancelled", DIM);
        } else {
            /* More from this author: search for them */
            const app_t* ap = &catalog.apps[app];
            snprintf(U.query, sizeof U.query, "%s", ap->author);
            for (char* p = U.query; *p; p++)
                if (*p >= 'A' && *p <= 'Z') *p += 32;
            rebuild_list(true);
            close_detail();
        }
    }
}

static void draw_meta(float x, float y, float w, const char* k, const char* v, float a) {
    gfx_rect(x, y, w - 24, 1, with_alpha(LINE, a));
    gfx_text(T_MONO_S, x, y + 32, k, with_alpha(DIM, a));
    gfx_text_fit(T_META, x, y + 68, w - 30, v, with_alpha(TEXT, a));
}

static void draw_detail_content(int app, float a, float dy, double t0, bool opening) {
    const app_t* ap = &catalog.apps[app];
    /* staggered .rise per block while opening */
#define STAG(i) (opening ? rise(U.now, t0, 0.08f + (i) * 0.05f, 0.8f) : 1.f)
#define RY(i) (dy + (1 - STAG(i)) * 26)

    /* bar */
    float s0 = STAG(0);
    float bw = gfx_text(T_MONO, GUT, 84 + RY(0), "[ ", with_alpha(TEXT, a * s0));
    bw += hint(GUT + bw, 84 + RY(0), G_CIRCLE, "Back", with_alpha(TEXT, a * s0), true);
    gfx_text(T_MONO, GUT + bw, 84 + RY(0), " ]", with_alpha(TEXT, a * s0));
    char bar[200];
    snprintf(bar, sizeof bar, "(%s)" G_DOT "%s%s%s", ap->category_label, ap->has_ps4 ? "PS4" : "", ap->has_ps4 && ap->has_ps5 ? " / " : "",
             ap->has_ps5 ? "PS5" : "");
    const source_status_t* ss;
    if (ap->source > 0 && ap->source < boot_sources(&ss)) {
        /* apps from an extra source say where they come from */
        size_t bl = strlen(bar);
        snprintf(bar + bl, sizeof bar - bl, G_DOT "%s", host_of(ss[ap->source].url));
    }
    gfx_text_right(T_MONO, VW - GUT, 84 + RY(0), bar, with_alpha(DIM, a * s0));

    /* title (two lines at most) */
    float s1 = STAG(1);
    float asc = gfx_ascent(T_TITLE);
    int lines = gfx_text_wrap(T_TITLE, RX, DC_Y + asc * 0.82f + RY(1), RW, 90, 2, ap->name, with_alpha(TEXT, a * s1));
    float y = DC_Y + 90 * lines + 34;

    /* meta: two rows of three */
    float s2 = STAG(2);
    char dl[32], ps4[64], ps5[64];
    float count_e = opening ? rise(U.now, t0, 0.2f, 1.2f) : 1;
    format_count((long long)(ap->downloads * count_e), dl, sizeof dl);
    if (ap->has_ps4) snprintf(ps4, sizeof ps4, "%s" G_DOT "%s", vlabel(ap->version), ap->size);
    else snprintf(ps4, sizeof ps4, "\xE2\x80\x93");
    if (ap->has_ps5) snprintf(ps5, sizeof ps5, "%s" G_DOT "%s", vlabel(ap->ps5_version), ap->ps5_size);
    else snprintf(ps5, sizeof ps5, "\xE2\x80\x93");
    float cw = RW / 3;
    draw_meta(RX, y + RY(2) - dy, cw, "Author", ap->author[0] ? ap->author : "\xE2\x80\x93", a * s2);
    draw_meta(RX + cw, y + RY(2) - dy, cw, "Downloads", dl, a * s2);
    draw_meta(RX + 2 * cw, y + RY(2) - dy, cw, "Updated", ap->updated[0] ? ap->updated : "\xE2\x80\x93", a * s2);
    float s3 = STAG(3);
    draw_meta(RX, y + 92 + RY(3) - dy, cw, "PS4", ps4, a * s3);
    draw_meta(RX + cw, y + 92 + RY(3) - dy, cw, "PS5", ps5, a * s3);
    draw_meta(RX + 2 * cw, y + 92 + RY(3) - dy, cw, "Title ID", ap->tid, a * s3);
    y += 92 * 2 + 30;

    /* actions */
    float s4 = STAG(4);
    float ay = y + RY(4) - dy;
    char pl[128];
    float prog;
    bool solid;
    primary_label(app, pl, sizeof pl, &prog, &solid);
    task_view_t t = tasks_get(app);
    rgba accent = t.state == T_DONE ? OK : TEXT;
    /* size the primary button for its idle label so it doesn't jump while the label counts */
    char idle[128];
    snprintf(idle, sizeof idle, G_DOWN " Download & install" G_DOT "%s" G_DOT "%s", vlabel(ap->version), ap->size);
    box_t b0 = button(RX, ay, pl, solid, accent, prog, a * s4, fmaxf(260, gfx_text_w(T_BTN, idle) + 60));
    if (t.state == T_DONE) {
        /* a ring that blooms once when the install lands */
        float bloom = rise(U.now, t.finished_at, 0, 0.9f);
        if (bloom < 1) gfx_rrect_line(b0.x - bloom * 14, b0.y - bloom * 14, b0.w + bloom * 28, b0.h + bloom * 28, 6 + bloom * 10, 2,
                                      with_alpha(OK, a * (1 - bloom)));
    }
    char sec[96];
    bool cancel = t.state == T_DOWNLOADING || t.state == T_QUEUED;
    if (cancel) snprintf(sec, sizeof sec, "Cancel");
    else snprintf(sec, sizeof sec, "More from %s " G_ARROW, ap->author);
    bool has_sec = cancel || ap->author[0];
    box_t b1 = b0;
    if (has_sec) b1 = button(b0.x + b0.w + 16, ay, sec, false, cancel ? PS5C : LINE2, -1, a * s4, 180);
    if (!has_sec && app == U.det_app) U.det_focus = 0;
    if (U.detail_open && app == U.det_app) {
        box_t f = U.det_focus == 0 ? b0 : b1;
        if (U.det_focus_w <= 0) U.det_focus_x = f.x, U.det_focus_w = f.w;
        U.det_focus_x = approach(U.det_focus_x, f.x, 20, (float)U.dt);
        U.det_focus_w = approach(U.det_focus_w, f.w, 20, (float)U.dt);
        focus_ring(U.det_focus_x, f.y, U.det_focus_w, f.h, a * s4);
    }
    if (t.state == T_FAILED && t.error[0]) gfx_text(T_MONO_S, RX, ay + 66 + 34, t.error, with_alpha(PS5C, a * s4));
    else if (t.state == T_DOWNLOADING && t.total) {
        char d1[24], d2[24], line[80];
        size_text(t.done, d1, sizeof d1);
        size_text(t.total, d2, sizeof d2);
        snprintf(line, sizeof line, "%s of %s", d1, d2);
        gfx_text(T_MONO_S, RX, ay + 66 + 34, line, with_alpha(DIM, a * s4));
    }
    y = ay - (RY(4) - dy) + 66 + 70;

    /* tabs: About / Details */
    float s5 = STAG(5);
    float ty = y + RY(5) - dy;
    const char* tabs[2] = {"About", "Details"};
    float tx = RX, tw[2], txs[2];
    for (int i = 0; i < 2; i++) {
        txs[i] = tx;
        tw[i] = gfx_text_w(T_MONO, tabs[i]);
        rgba c = with_alpha(U.det_tab == i ? TEXT : DIM, a * s5);
        gfx_text(T_MONO, tx, ty, tabs[i], c);
        tx += tw[i] + 36;
    }
    hint(tx + 8, ty, "L1/R1", "", with_alpha(DIMMER, a * s5), true);
    if (U.tab_w <= 0) U.tab_x = txs[U.det_tab], U.tab_w = tw[U.det_tab];
    U.tab_x = approach(U.tab_x, txs[U.det_tab], 18, (float)U.dt);
    U.tab_w = approach(U.tab_w, tw[U.det_tab], 18, (float)U.dt);
    gfx_rect(RX, ty + 16, RW, 1, with_alpha(LINE, a * s5));
    gfx_rect(U.tab_x, ty + 15, U.tab_w, 2, with_alpha(TEXT, a * s5));

    float py = ty + 58;
    float pa = a * s5;
    if (U.det_tab == 0) {
        if (ap->desc[0]) gfx_text_wrap(T_BODY, RX, py, RW - 40, 32, (int)((1000 - py) / 32), ap->desc, with_alpha(mix_rgba(DIM, TEXT, 0.6f), pa));
        else gfx_text(T_BODY, RX, py, "No description yet.", with_alpha(DIM, pa));
    } else {
        /* the site's .release-list rows */
        struct {
            const char* tag;
            rgba c;
            const char *v, *fw, *sz;
            bool on;
        } rows[2] = {{"PS4", PS4C, ap->version, ap->fw, ap->size, ap->has_ps4}, {"PS5", PS5C, ap->ps5_version, ap->ps5_fw, ap->ps5_size, ap->has_ps5}};
        float ry = py - 6;
        for (int i = 0; i < 2; i++) {
            if (!rows[i].on) continue;
            float tgw = gfx_text_w(T_MONO_S, rows[i].tag) + 16;
            gfx_rrect_line(RX, ry - 22, tgw, 30, 2, 1, with_alpha(rows[i].c, pa));
            gfx_text(T_MONO_S, RX + 8, ry - 1, rows[i].tag, with_alpha(rows[i].c, pa));
            char v[48];
            snprintf(v, sizeof v, "%s", vlabel(rows[i].v));
            float vw = gfx_text(T_MONO, RX + 90, ry, v, with_alpha(TEXT, pa));
            gfx_text(T_MONO_S, RX + 98 + vw, ry, "current", with_alpha(OK, pa));
            gfx_text(T_MONO, RX + 330, ry, rows[i].fw[0] ? rows[i].fw : "\xE2\x80\x93", with_alpha(DIM, pa));
            gfx_text(T_MONO, RX + 560, ry, rows[i].sz, with_alpha(DIM, pa));
            gfx_rect(RX, ry + 22, RW, 1, with_alpha(LINE, pa));
            ry += 60;
        }
        if (ap->source == 0) gfx_text(T_MONO_S, RX, ry + 10, "Older releases are on pkg-zone.com", with_alpha(DIMMER, pa));
    }
#undef STAG
#undef RY
}

static void draw_detail(float v) {
    if (v <= 0.002f) return;
    bool opening = U.detail_open;
    float a = opening ? clampf((v - 0.15f) / 0.6f, 0, 1) : clampf(v * 1.4f - 0.3f, 0, 1);
    /* switching apps with up/down: old content slides out, new slides in */
    float sw = rise(U.now, U.det_switch_t0, 0, 0.5f);
    if (sw < 1 && U.det_prev_app != U.det_app) {
        draw_detail_content(U.det_prev_app, a * (1 - sw), -U.det_dir * 40 * sw, U.det_open_t0, false);
        draw_detail_content(U.det_app, a * sw, U.det_dir * 40 * (1 - sw), U.det_open_t0, false);
    } else {
        draw_detail_content(U.det_app, a, 0, U.det_open_t0, opening && U.now - U.det_open_t0 < 2);
    }
    static const char* det_legend[] = {G_CROSS, "Select", G_CIRCLE, "Back", "L1/R1", "Tab", "\xE2\x86\x91\xE2\x86\x93", "Previous / next app"};
    draw_footer(a, det_legend, 4);
}

/* the cover that flies between the rail and the detail page */
static void draw_hero(float v) {
    if (v <= 0.002f) return;
    sq_t from = rail_cover_rect(), to = {DC_X, DC_Y, DC_S};
    float x = lerpf(from.x, to.x, v), y = lerpf(from.y, to.y, v), s = lerpf(from.s, to.s, v);
    /* ambient glow in the app's hue behind the big cover */
    const app_t* ap = &catalog.apps[U.det_app];
    gfx_glow(x + s / 2, y + s / 2, s * 0.95f, s * 0.95f, hsl(ap->hue, 0.55f, 0.35f, 0.35f * v));
    gfx_glow(x + s / 2, y + s + 20, s * 0.6f, 50, RGBA(0, 0.7f));
    float sw = rise(U.now, U.det_switch_t0, 0, 0.5f);
    if (sw < 1 && U.det_prev_app != U.det_app) {
        float sl = U.det_dir * 40;
        cover(x, y - sl * sw, s, U.det_prev_app, 1 - sw, -1);
        cover(x, y + sl * (1 - sw), s, U.det_app, sw, -1);
    } else cover(x, y, s, U.det_app, 1, -1);
}

/* ============================================================================================ settings */

enum { ROW_HEAD, ROW_MUSIC, ROW_LAYOUT, ROW_MAIN_SOURCE, ROW_SOURCE, ROW_ADD, ROW_VERSION, ROW_EXIT };

typedef struct {
    int kind, src; /* src: index into prefs.src for ROW_SOURCE */
    char label[96], value[160];
    rgba vc;
} srow_t;

#define MAX_ROWS (12 + MAX_SOURCES)
#define SET_W 1060.f
#define SET_TOP 290.f
#define SET_BOTTOM 990.f
#define SET_ROW_H 72.f
#define SET_HEAD_H 66.f
#define SET_PX 1220.f

static bool row_selectable(int kind) {
    return kind != ROW_HEAD && kind != ROW_VERSION;
}

static void row(srow_t* r, int* n, int kind, int src, const char* label, rgba vc, const char* fmt, ...) {
    if (*n >= MAX_ROWS) return;
    srow_t* o = &r[(*n)++];
    o->kind = kind, o->src = src, o->vc = vc;
    snprintf(o->label, sizeof o->label, "%s", label);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(o->value, sizeof o->value, fmt, ap);
    va_end(ap);
}

/* the rows, rebuilt every frame from the live state */
static int build_rows(srow_t* r) {
    int n = 0;
    const source_status_t* ss;
    int nss = boot_sources(&ss);

    row(r, &n, ROW_HEAD, -1, "General", DIM, "");
    row(r, &n, ROW_MUSIC, -1, "Background music", U.music ? TEXT : DIM, U.music ? "On" : "Off");
    row(r, &n, ROW_LAYOUT, -1, "Layout", TEXT, U.grid ? "Grid" : "Carousel");

    if (U.ready) row(r, &n, ROW_HEAD, -1, "Sources", DIM, "%d apps", catalog.count);
    else row(r, &n, ROW_HEAD, -1, "Sources", DIM, "%s", boot_status());
    const source_status_t* m = nss ? &ss[0] : NULL;
    switch (m ? m->state : SRC_PENDING) {
        case SRC_OK: row(r, &n, ROW_MAIN_SOURCE, -1, host_of(m->url), DIM, "Main store" G_DOT "%d apps", m->apps); break;
        case SRC_CACHED: row(r, &n, ROW_MAIN_SOURCE, -1, host_of(m->url), DIM, "Main store" G_DOT "offline, saved copy"); break;
        case SRC_FAILED: row(r, &n, ROW_MAIN_SOURCE, -1, host_of(m->url), PS5C, "Main store" G_DOT "unreachable"); break;
        default: row(r, &n, ROW_MAIN_SOURCE, -1, m ? host_of(m->url) : "Main store", DIM, "Syncing\xE2\x80\xA6");
    }
    for (int i = 0; i < prefs.nsrc; i++) {
        const pref_source_t* p = &prefs.src[i];
        const source_status_t* st = NULL;
        for (int k = 1; k < nss; k++)
            if (!strcmp(ss[k].url, p->url)) st = &ss[k];
        const char* host = host_of(p->url);
        if (U.confirm_row == n) row(r, &n, ROW_SOURCE, i, host, PS5C, "Press " G_SQUARE " again to remove");
        else if (!p->on) row(r, &n, ROW_SOURCE, i, host, DIMMER, "Off");
        else if (!st || st->state == SRC_OFF) row(r, &n, ROW_SOURCE, i, host, TEXT, "On" G_DOT "syncs when you leave Settings");
        else if (st->state == SRC_PENDING) row(r, &n, ROW_SOURCE, i, host, DIM, "Syncing\xE2\x80\xA6");
        else if (st->state == SRC_OK) row(r, &n, ROW_SOURCE, i, host, OK, "On" G_DOT "%d apps", st->apps);
        else if (st->state == SRC_CACHED) row(r, &n, ROW_SOURCE, i, host, TEXT, "On" G_DOT "offline, %d apps saved", st->apps);
        else row(r, &n, ROW_SOURCE, i, host, PS5C, "On" G_DOT "unreachable");
    }
    const char* typed = U.typing ? plat_text_preview() : NULL;
    if (typed) row(r, &n, ROW_ADD, -1, "+ Add a source", TEXT, "%s_", typed);
    else if (U.typing) row(r, &n, ROW_ADD, -1, "+ Add a source", DIM, "Typing\xE2\x80\xA6");
    else row(r, &n, ROW_ADD, -1, "+ Add a source", DIM, prefs.nsrc >= MAX_SOURCES ? "List is full" : "");

    row(r, &n, ROW_HEAD, -1, "Store", DIM, "");
    row(r, &n, ROW_VERSION, -1, "Version", DIM, "build %s", plat_build_id());
    row(r, &n, ROW_EXIT, -1, "Exit the Store", DIM, "");
    return n;
}

static const char* row_help(const srow_t* r) {
    switch (r->kind) {
        case ROW_MUSIC: return "The Store's own lo-fi soundtrack. R3 turns it on or off from any screen.";
        case ROW_LAYOUT: return "Carousel is the curved rail with the app panel. Grid shows eight covers per row. The touchpad also switches.";
        case ROW_MAIN_SOURCE:
            return "The main store. Its address is CDN= in settings.ini, which the Store's updater also uses, so it isn't changed here.";
        case ROW_SOURCE:
            return "Another store: a PKG-Zone style host (store.db) or a FPKGi content list (.json). Its apps appear alongside the main "
                   "store's. If both list the same title ID, the main store's entry is shown.";
        case ROW_ADD:
            return "Type a store host's address (https://example.com, serving /store.db like PKG-Zone) or a link to a FPKGi list such as "
                   "https://example.com/GAMES.json.";
        case ROW_EXIT: return "Close the Store and go back to the home screen.";
        default: return "";
    }
}

static int settings_focus(srow_t* rows, int n) {
    if (U.set_row >= n) U.set_row = n - 1;
    if (U.set_row < 0) U.set_row = 0;
    while (U.set_row < n - 1 && !row_selectable(rows[U.set_row].kind)) U.set_row++;
    return U.set_row;
}

static void open_settings(void) {
    U.settings_open = true;
    U.confirm_row = -1;
    U.set_row = 1;
    U.set_focus_y = -1;
    U.set_scroll = 0;
    tween_to(&U.settings, 1, 0.6f, U.now);
}

static void close_settings(void) {
    U.settings_open = false;
    U.confirm_row = -1;
    tween_to(&U.settings, 0, 0.5f, U.now);
    if (U.sources_dirty) {
        U.sources_dirty = false;
        U.reload_pending = true;
        if (U.ready && tasks_active()) toast("Sources update after your downloads finish", DIM);
    }
}

/* drop the catalog and everything indexed by it, then sync every source again */
static void reload_catalog(void) {
    log_info("[app] reloading the catalog for the new source list");
    U.ready = false;
    tasks_shutdown();
    covers_shutdown();
    free(U.list);
    U.list = NULL;
    U.nlist = 0;
    U.sel_app = U.det_app = -1;
    U.list_t0 = U.now;
    boot_start();
}

static void add_source(char* url) {
    const char* why = prefs_check_source(url);
    if (why) {
        toast(why, PS5C);
        return;
    }
    bool dup = !strcasecmp(url, settings.cdn);
    for (int i = 0; i < prefs.nsrc; i++) dup |= !strcasecmp(url, prefs.src[i].url);
    if (dup) {
        toast("That source is already in the list", DIM);
        return;
    }
    pref_source_t* s = &prefs.src[prefs.nsrc++];
    snprintf(s->url, sizeof s->url, "%s", url);
    s->on = true;
    prefs_save();
    U.sources_dirty = true;
    toast("Source added" G_DOT "it syncs when you leave Settings", OK);
    /* focus the new row */
    srow_t rows[MAX_ROWS];
    int n = build_rows(rows);
    for (int i = 0; i < n; i++)
        if (rows[i].kind == ROW_SOURCE && rows[i].src == prefs.nsrc - 1) U.set_row = i;
}

static void settings_input(const input_t* in) {
    srow_t rows[MAX_ROWS];
    int n = build_rows(rows);
    int f = settings_focus(rows, n);
    const srow_t* r = &rows[f];
    if (in->pressed & ~BTN_SQUARE) U.confirm_row = -1;

    if (in->pressed & (BTN_CIRCLE | BTN_OPTIONS)) {
        close_settings();
        return;
    }
    if (in->fire & BTN_UP)
        for (int i = f - 1; i >= 0; i--)
            if (row_selectable(rows[i].kind)) {
                U.set_row = i;
                break;
            }
    if (in->fire & BTN_DOWN)
        for (int i = f + 1; i < n; i++)
            if (row_selectable(rows[i].kind)) {
                U.set_row = i;
                break;
            }
    if (in->pressed & BTN_CROSS) {
        switch (r->kind) {
            case ROW_MUSIC: set_music(!U.music); break;
            case ROW_LAYOUT: set_view(!U.grid); break;
            case ROW_MAIN_SOURCE: toast("The main store is set by CDN= in settings.ini", DIM); break;
            case ROW_SOURCE: {
                pref_source_t* s = &prefs.src[r->src];
                s->on = !s->on;
                prefs_save();
                U.sources_dirty = true;
                toast(s->on ? "Source on" G_DOT "it syncs when you leave Settings" : "Source off", DIM);
                break;
            }
            case ROW_ADD:
                if (prefs.nsrc >= MAX_SOURCES) toast("The list is full: remove a source first", DIM);
                else if (plat_text_begin("Add a store source", "https://")) U.typing = true;
                else toast("The keyboard couldn't open", PS5C);
                break;
            case ROW_EXIT: plat_quit(); break;
        }
    }
    if ((in->pressed & BTN_SQUARE) && r->kind == ROW_SOURCE) {
        if (U.confirm_row != f) U.confirm_row = f;
        else {
            memmove(&prefs.src[r->src], &prefs.src[r->src + 1], sizeof prefs.src[0] * (prefs.nsrc - r->src - 1));
            prefs.nsrc--;
            prefs_save();
            U.sources_dirty = true;
            U.confirm_row = -1;
            toast("Source removed", DIM);
        }
    }
}

static void draw_settings(float v) {
    if (v <= 0.002f) return;
    float a = U.settings_open ? clampf((v - 0.1f) / 0.7f, 0, 1) : clampf(v * 1.4f - 0.3f, 0, 1);
    float lift = (1 - ease(v)) * 30;
    srow_t rows[MAX_ROWS];
    int n = build_rows(rows);
    int f = settings_focus(rows, n);

    /* bar and heading, like the app page */
    float bw = gfx_text(T_MONO, GUT, 84, "[ ", with_alpha(TEXT, a));
    bw += hint(GUT + bw, 84, G_CIRCLE, "Back", with_alpha(TEXT, a), true);
    gfx_text(T_MONO, GUT + bw, 84, " ]", with_alpha(TEXT, a));
    gfx_text_right(T_MONO, VW - GUT, 84, "HB-Store" G_DOT "Settings", with_alpha(DIM, a));
    gfx_text(T_TITLE, GUT - 4, 200 + lift, "Settings", with_alpha(TEXT, a));

    /* list: headers are shorter than rows; scroll so the focused row stays in view */
    float ys[MAX_ROWS], y = 0;
    for (int i = 0; i < n; i++) ys[i] = y, y += rows[i].kind == ROW_HEAD ? SET_HEAD_H : SET_ROW_H;
    float view_h = SET_BOTTOM - SET_TOP, total = y;
    static float scroll_t;
    float fy = ys[f];
    if (fy - SET_HEAD_H < scroll_t) scroll_t = fy - SET_HEAD_H; /* keep the section header above it visible */
    if (fy + SET_ROW_H > scroll_t + view_h) scroll_t = fy + SET_ROW_H - view_h;
    scroll_t = clampf(scroll_t, 0, fmaxf(0, total - view_h));
    U.set_scroll = approach(U.set_scroll, scroll_t, 14, (float)U.dt);
    if (U.set_focus_y < 0) U.set_focus_y = fy;
    U.set_focus_y = approach(U.set_focus_y, fy, 20, (float)U.dt);

    float top = SET_TOP + lift;
    gfx_clip(0, top - 8, VW, view_h + 8);
    float hy = top + U.set_focus_y - U.set_scroll;
    gfx_rrect(GUT - 20, hy + 6, SET_W + 40, SET_ROW_H - 12, 6, with_alpha(RGBA(0xffffff, 0.07f), a));
    gfx_rect(GUT - 20, hy + 6, 3, SET_ROW_H - 12, with_alpha(TEXT, a));
    for (int i = 0; i < n; i++) {
        const srow_t* r = &rows[i];
        float ry = top + ys[i] - U.set_scroll;
        if (ry > SET_BOTTOM + 10 || ry + SET_ROW_H < top - 10) continue;
        if (r->kind == ROW_HEAD) {
            gfx_text(T_LABEL, GUT, ry + 44, r->label, with_alpha(DIM, a));
            gfx_text_right(T_LABEL, GUT + SET_W, ry + 44, r->value, with_alpha(DIMMER, a));
            gfx_rect(GUT, ry + SET_HEAD_H - 8, SET_W, 1, with_alpha(LINE, a));
            continue;
        }
        bool on = i == f;
        rgba lc = r->kind == ROW_VERSION ? DIM : on ? TEXT : mix_rgba(DIM, TEXT, 0.7f);
        float vw = gfx_text_w(T_MONO, r->value);
        gfx_text_fit(T_BTN, GUT, ry + SET_ROW_H / 2 + 8, SET_W - fminf(vw, SET_W * 0.55f) - 40, r->label, with_alpha(lc, a));
        gfx_text_fit(T_MONO, GUT + SET_W - fminf(vw, SET_W * 0.55f), ry + SET_ROW_H / 2 + 6, SET_W * 0.55f, r->value, with_alpha(r->vc, a));
        gfx_rect(GUT, ry + SET_ROW_H - 1, SET_W, 1, with_alpha(RGBA(0xffffff, 0.06f), a));
    }
    gfx_unclip();

    /* right panel: what the focused row does */
    const srow_t* r = &rows[f];
    float px = SET_PX, pw = VW - GUT - px, py = top;
    gfx_rrect(px, py, pw, 380, 6, with_alpha(RGBA(0x0d0d12, 0.62f), a));
    gfx_rrect_line(px, py, pw, 380, 6, 1, with_alpha(LINE, a));
    const char* group = r->kind == ROW_MUSIC || r->kind == ROW_LAYOUT ? "General" : r->kind == ROW_EXIT ? "Store" : "Sources";
    gfx_text(T_LABEL, px + 26, py + 40, group, with_alpha(DIM, a));
    gfx_text_fit(T_NOW_H, px + 26, py + 100, pw - 52, r->label, with_alpha(TEXT, a));
    gfx_text_wrap(T_BODY, px + 26, py + 148, pw - 52, 30, 6, row_help(r), with_alpha(mix_rgba(DIM, TEXT, 0.6f), a));
    if (r->kind == ROW_SOURCE) {
        hint(px + 26, py + 350, G_CROSS, prefs.src[r->src].on ? "Turn off" : "Turn on", with_alpha(DIM, a), true);
        hint(px + 26 + 190, py + 350, G_SQUARE, "Remove", with_alpha(DIM, a), true);
    }

    static const char* legend[] = {G_CROSS, "Select", G_CIRCLE, "Back", "\xE2\x86\x91\xE2\x86\x93", "Move", "R3", "Music"};
    draw_footer(a, legend, 4);
}

/* ============================================================================================ toasts */

static void draw_toasts(void) {
    float y = U.detail_open || U.search_open || U.settings_open || U.grid ? 980 : 728;
    for (int i = U.ntoast - 1; i >= 0; i--) {
        float age = (float)(U.now - U.toast[i].t0);
        if (age > 4.2f) {
            memmove(&U.toast[i], &U.toast[i + 1], sizeof U.toast[0] * (U.ntoast - i - 1));
            U.ntoast--;
            continue;
        }
        float in = rise(U.now, U.toast[i].t0, 0, 0.5f), out = age > 3.6f ? ease((age - 3.6f) / 0.6f) : 0;
        float a = in * (1 - out);
        float w = gfx_text_w(T_MONO_S, U.toast[i].text) + 56;
        float x = VW - GUT - w + (1 - in) * 60 + out * 60;
        gfx_rrect(x, y - 48, w, 52, 26, with_alpha(RGBA(0x0d0d12, 0.92f), a));
        gfx_rrect_line(x, y - 48, w, 52, 26, 1, with_alpha(U.toast[i].color, 0.6f * a));
        gfx_circle(x + 24, y - 22, 4, with_alpha(U.toast[i].color, a));
        gfx_text(T_MONO_S, x + 40, y - 17, U.toast[i].text, with_alpha(TEXT, a));
        y -= 64;
    }
}

/* ============================================================================================ frame */

static void on_ready(void) {
    static bool first = true;
    U.ready = true;
    covers_init(catalog.count);
    tasks_init(catalog.count);
    if (first) U.console_filter = plat_is_ps5() ? 0 : 1; /* a reload keeps the viewer's choice */
    first = false;
    rebuild_list(false);
    free(U.last_state);
    U.last_state = malloc(sizeof *U.last_state * (catalog.count + 1));
    for (int i = 0; i < catalog.count && U.last_state; i++) U.last_state[i] = T_IDLE;
}

static void handle_input(const input_t* in) {
    /* after the keyboard closes, wait for the confirming button to be let go */
    if (U.typing) return;
    if (U.input_lock) {
        if (!in->held) U.input_lock = false;
        return;
    }
    if (in->pressed & BTN_R3) set_music(!U.music); /* works on every screen */
    if (U.settings_open) {
        settings_input(in);
        return;
    }
    bool home = !U.detail_open && !U.search_open;
    if (home && (in->pressed & BTN_OPTIONS)) {
        open_settings();
        return;
    }
    if (!U.ready) {
        if (boot_state() == BOOT_FAILED && (in->pressed & BTN_CROSS)) boot_start();
        return;
    }
    if (U.detail_open) {
        if (in->pressed & BTN_CIRCLE) close_detail();
        else if (in->pressed & BTN_CROSS) detail_activate();
        else if (in->fire & BTN_LEFT) U.det_focus = 0;
        else if (in->fire & BTN_RIGHT) U.det_focus = 1;
        else if (in->pressed & (BTN_L1 | BTN_R1)) U.det_tab ^= 1;
        else if (in->fire & BTN_UP) detail_switch(-1);
        else if (in->fire & BTN_DOWN) detail_switch(1);
        return;
    }
    if (U.search_open) {
        if (in->pressed & (BTN_CIRCLE | BTN_TRIANGLE)) search_close();
        else if (in->pressed & BTN_CROSS) key_activate();
        else if (in->fire & BTN_SQUARE) {
            size_t n = strlen(U.query);
            if (n) U.query[n - 1] = 0, query_changed();
        } else if (in->fire & BTN_LEFT) key_move(0, -1);
        else if (in->fire & BTN_RIGHT) key_move(0, 1);
        else if (in->fire & BTN_UP) key_move(-1, 0);
        else if (in->fire & BTN_DOWN) key_move(1, 0);
        else if (in->fire & BTN_L1) move_rail(-1);
        else if (in->fire & BTN_R1) move_rail(1);
        else if ((in->pressed & BTN_R2) && U.nlist) {
            search_close();
            open_detail();
        }
        return;
    }
    if (boot_state() == BOOT_FAILED) return;
    if (in->pressed & BTN_TOUCHPAD) set_view(!U.grid);
    if (U.grid) {
        if (in->fire & BTN_LEFT) grid_move(-1);
        if (in->fire & BTN_RIGHT) grid_move(1);
        if (in->fire & BTN_UP) grid_move(-GCOLS);
        if (in->fire & BTN_DOWN) grid_move(GCOLS);
        if (in->fire & BTN_L1) grid_move(-GCOLS * GROWS);
        if (in->fire & BTN_R1) grid_move(GCOLS * GROWS);
    } else {
        if (in->fire & BTN_LEFT) move_rail(-1);
        if (in->fire & BTN_RIGHT) move_rail(1);
        if (in->fire & BTN_L1) move_rail(-5);
        if (in->fire & BTN_R1) move_rail(5);
    }
    if (in->pressed & BTN_L2) U.console_filter = (U.console_filter + 2) % 3, rebuild_list(true);
    if (in->pressed & BTN_R2) U.console_filter = (U.console_filter + 1) % 3, rebuild_list(true);
    if (in->pressed & BTN_TRIANGLE) {
        U.search_open = true;
        tween_to(&U.search, 1, 0.6f, U.now);
    }
    if ((in->pressed & BTN_CIRCLE) && U.query[0]) {
        U.query[0] = 0;
        rebuild_list(true);
    }
    if ((in->pressed & BTN_CROSS) && U.nlist && fabsf(U.pos - U.target) < 0.35f) open_detail();
    if ((in->pressed & BTN_SQUARE) && U.sel_app >= 0) {
        task_view_t t = tasks_get(U.sel_app);
        if (t.state != T_DOWNLOADING && t.state != T_INSTALLING && t.state != T_QUEUED) {
            tasks_start(U.sel_app);
            char m[96];
            snprintf(m, sizeof m, G_DOWN " %s queued", catalog.apps[U.sel_app].name);
            toast(m, TEXT);
        }
    }
    /* left stick: continuous scrolling, settles on a card when released (rail only; the grid uses the d-pad) */
    if (U.grid) return;
    if (fabsf(in->lx) > 0.2f) {
        U.target = clamp_target(U.target + in->lx * fabsf(in->lx) * (float)U.dt * 16);
        U.stick = true;
    } else if (U.stick) {
        U.stick = false;
        U.target = clamp_target(roundf(U.target));
    }
}

void app_init(void) {
    palette_init();
    keys_init();
    memset(&U.detail, 0, sizeof U.detail);
    U.sel_app = -1;
    U.det_app = -1;
    U.confirm_row = -1;
    U.boot_t0 = -1;
    prefs_load();
    U.grid = prefs.grid;
    U.music = prefs.music;
    U.view = (tween_t){U.grid ? 1.f : 0.f, U.grid ? 1.f : 0.f, 0, 0};
    audio_init();
    audio_set_enabled(U.music);
    if (!plat_audio_start(audio_render, NULL)) log_warn("[app] no audio output; music disabled");
    boot_start();
}

void app_frame(const pad_state_t* pad, double now, double dt) {
    U.now = now;
    U.dt = dt > 0.1 ? 0.1 : dt;
    if (U.boot_t0 < 0) U.boot_t0 = now;
    if (!U.ready && boot_state() == BOOT_READY) on_ready();

    input_t in;
    read_input(pad, now, &in);
    if (U.typing) {
        char typed[256];
        int r = plat_text_poll(typed, sizeof typed);
        if (r != 0) {
            U.typing = false;
            U.input_lock = true;
            if (r == 1) add_source(typed);
        }
    }
    handle_input(&in);
    /* new sources apply once Settings is closed and no download depends on the current catalog */
    if (U.reload_pending && !U.settings_open && boot_state() != BOOT_RUNNING && (!U.ready || !tasks_active())) {
        U.reload_pending = false;
        reload_catalog();
    }

    if (U.ready) {
        /* the site's rail eases 14% of the way per 60 Hz frame */
        U.pos = approach(U.pos, U.target, 9.05f, (float)U.dt);
        if (fabsf(U.pos - U.target) < 0.0005f || U.grid) U.pos = U.target;
        if (U.grid) grid_follow(U.detail_open); /* behind the detail page, keep it settled for the way back */
        int i = sel_index();
        int app = i >= 0 ? U.list[i] : -1;
        if (app != U.sel_app) U.sel_app = app, U.sel_t0 = now;
        tasks_update(now);
        watch_tasks();
        covers_update(now);
    }

    float dv = tween_get(&U.detail, now);
    float sv = tween_get(&U.search, now);
    float stv = tween_get(&U.settings, now);
    float home_a = (1 - clampf(dv * 1.8f, 0, 1)) * (1 - clampf(stv * 1.8f, 0, 1));

    draw_backdrop();
    draw_home(home_a, sv, dv > 0.002f ? U.det_app : -1);
    draw_search(sv * home_a);
    gfx_set_perspective(VW / 2.f, VH / 2.f, PERSPECTIVE);
    if (dv > 0.002f) {
        draw_hero(dv);
        draw_detail(dv);
    }
    draw_settings(stv);
    draw_toasts();
}

void app_shutdown(void) {
    tasks_shutdown();
    covers_shutdown();
    catalog_free();
    free(U.list);
}
