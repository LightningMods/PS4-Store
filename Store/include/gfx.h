/*
 * Immediate-mode 2D/3D renderer built on the two shader programs that already ship as precompiled
 * binaries in the Store (the PS4 has no runtime GLSL compiler):
 *
 *  - "mask" program (font_vs/font_fs): position, uv, per-vertex color; draws color * atlas.alpha.
 *    One alpha atlas holds a white texel, glyphs, rounded-rect masks and a soft glow, so text,
 *    rectangles, gradients, rounded boxes, strokes and glows all go through one batched program.
 *  - "image" program (coverflow_vs1/fs1): RGBA texture * uniform alpha, for covers.
 *
 * Coordinates are virtual 1920x1080 pixels, y down. A CSS-like perspective projection is always
 * active; anything at z = 0 lands exactly on its pixel, so flat UI ignores it. A CPU-side transform
 * (gfx_push_xform) lets whole groups (a cover card with its labels) be rotated into 3D.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "gl.h"

typedef struct {
    float r, g, b, a;
} rgba;

static inline rgba RGB(uint32_t hex) {
    return (rgba){((hex >> 16) & 255) / 255.f, ((hex >> 8) & 255) / 255.f, (hex & 255) / 255.f, 1.f};
}
static inline rgba RGBA(uint32_t hex, float a) {
    rgba c = RGB(hex);
    c.a = a;
    return c;
}
static inline rgba with_alpha(rgba c, float a) {
    c.a *= a;
    return c;
}
static inline rgba mix_rgba(rgba a, rgba b, float t) {
    return (rgba){a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}
rgba hsl(float h, float s, float l, float a);

/* 3x4 affine transform, row-major: p' = M * (x, y, z, 1) */
typedef struct {
    float m[12];
} xform_t;
xform_t xf_identity(void);
xform_t xf_translate(float x, float y, float z);
xform_t xf_rot_y(float rad);
xform_t xf_scale(float s);
xform_t xf_mul(xform_t a, xform_t b); /* a then... returns a*b (b applied first) */

/* frame */
bool gfx_init(const char* font_dir);
void gfx_begin(int fb_w, int fb_h);
void gfx_end(void);
void gfx_set_perspective(float origin_x, float origin_y, float distance);
void gfx_push_xform(xform_t x);
void gfx_pop_xform(void);
void gfx_set_alpha(float a); /* global alpha multiplier for everything drawn next */
float gfx_get_alpha(void);
void gfx_clip(float x, float y, float w, float h); /* scissor in virtual px */
void gfx_unclip(void);

/* shapes */
void gfx_rect(float x, float y, float w, float h, rgba c);
void gfx_rect_vgrad(float x, float y, float w, float h, rgba top, rgba bottom);
void gfx_rect_hgrad(float x, float y, float w, float h, rgba left, rgba right);
void gfx_quad_grad(float x, float y, float w, float h, rgba tl, rgba tr, rgba br, rgba bl);
void gfx_rrect(float x, float y, float w, float h, float r, rgba c);
void gfx_rrect_line(float x, float y, float w, float h, float r, float t, rgba c);
void gfx_glow(float cx, float cy, float rx, float ry, rgba c); /* soft radial falloff */
void gfx_circle(float cx, float cy, float r, rgba c);
void gfx_ring(float cx, float cy, float r, float t, rgba c);

/* text. y is the baseline. tracking is letter spacing in em. */
enum {
    F_DISPLAY,   /* Inter Tight 640 */
    F_MEDIUM,    /* Inter Tight 560 */
    F_BODY,      /* Inter Tight 400 */
    F_MONO,      /* JetBrains Mono 400 */
    F_MONO_MED,  /* JetBrains Mono 500 */
    F_COUNT
};
typedef struct {
    int font;
    float size;
    float tracking;
    bool upper;
} tstyle;
float gfx_text(tstyle s, float x, float y, const char* str, rgba c);
float gfx_text_w(tstyle s, const char* str);
float gfx_text_right(tstyle s, float right_x, float y, const char* str, rgba c);
float gfx_text_center(tstyle s, float cx, float y, const char* str, rgba c);
/* draws at most max_w wide, ending with an ellipsis when cut; returns drawn width */
float gfx_text_fit(tstyle s, float x, float y, float max_w, const char* str, rgba c);
/* word wrap; returns number of lines drawn (or that would be drawn when c.a == 0) */
int gfx_text_wrap(tstyle s, float x, float y, float max_w, float line_h, int max_lines, const char* str, rgba c);
float gfx_ascent(tstyle s);

/* images */
typedef struct {
    GLuint tex;
    int w, h;
} image_t;
bool gfx_image_from_rgba(image_t* out, const uint8_t* rgba_px, int w, int h);
void gfx_image_free(image_t* img);
/* draws a textured quad given four corners (tl, tr, br, bl) in 3D, after the current xform */
void gfx_image_quad(const image_t* img, const float corners[4][3], float alpha);
void gfx_image(const image_t* img, float x, float y, float w, float h, float alpha);

void gfx_flush(void);
