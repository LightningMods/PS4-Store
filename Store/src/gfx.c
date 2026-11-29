/*
 * gfx.c - see gfx.h for the design.
 */
#include "gfx.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fonts_embed.h"
#include "log.h"
#include "plat.h"
#include "utf8.h"

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

/* ------------------------------------------------------------------------------------------ programs */

#if defined(__ORBIS__)
/* precompiled for Piglet; the same sources are spelled out below for the desktop build */
#include "shaders/font_vs.essl.h"
#include "shaders/font_fs.essl.h"
#include "shaders/coverflow_vs.essl.h"
#include "shaders/coverflow_fs.essl.h"
#else
static const char* mask_vs_src =
    "uniform mat4 model; uniform mat4 view; uniform mat4 projection;\n"
    "attribute vec3 vertex; attribute vec2 tex_coord; attribute vec4 color;\n"
    "varying vec2 vTexCoord; varying vec4 fragColor;\n"
    "void main() { vTexCoord = tex_coord; fragColor = color;\n"
    "  gl_Position = projection*(view*(model*vec4(vertex,1.0))); }\n";
static const char* mask_fs_src =
    "uniform sampler2D texture; varying vec2 vTexCoord; varying vec4 fragColor;\n"
    "void main() { float a = texture2D(texture, vTexCoord).a;\n"
    "  gl_FragColor = vec4(fragColor.rgb, fragColor.a*a); }\n";
static const char* image_vs_src =
    "uniform mat4 model; uniform mat4 view; uniform mat4 projection; uniform vec4 Color;\n"
    "attribute vec3 vertex; attribute vec2 tex_coord; attribute vec4 color;\n"
    "varying vec2 vTexCoord; varying vec4 fragColor;\n"
    "void main() { vTexCoord = tex_coord; fragColor = Color;\n"
    "  gl_Position = projection*(view*(model*vec4(vertex,1.0))); }\n";
static const char* image_fs_src =
    "uniform sampler2D texture; varying vec2 vTexCoord; varying vec4 fragColor;\n"
    "void main() { gl_FragColor = texture2D(texture, vTexCoord); gl_FragColor.a *= fragColor.a; }\n";
#endif

static GLuint compile_shader(GLenum type, const char* src, int binary_size) {
    GLuint h = glCreateShader(type);
    if (!h) return 0;
#if defined(__ORBIS__)
    glShaderBinary(1, &h, 0, (const GLvoid*)src, binary_size);
#else
    (void)binary_size;
    glShaderSource(h, 1, &src, NULL);
    glCompileShader(h);
#endif
    GLint ok = 0;
    glGetShaderiv(h, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char msg[512] = {0};
        glGetShaderInfoLog(h, sizeof msg, NULL, msg);
        log_error("[gfx] shader compile failed: %s", msg);
        glDeleteShader(h);
        return 0;
    }
    return h;
}

static GLuint build_program(const char* vs, int vs_n, const char* fs, int fs_n) {
    GLuint v = compile_shader(GL_VERTEX_SHADER, vs, vs_n), f = compile_shader(GL_FRAGMENT_SHADER, fs, fs_n);
    if (!v || !f) return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        log_error("[gfx] program link failed");
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

typedef struct {
    GLuint id;
    GLint a_vertex, a_uv, a_color;
    GLint u_model, u_view, u_proj, u_tex, u_color;
} program_t;

static void program_locate(program_t* p) {
    p->a_vertex = glGetAttribLocation(p->id, "vertex");
    p->a_uv = glGetAttribLocation(p->id, "tex_coord");
    p->a_color = glGetAttribLocation(p->id, "color");
    p->u_model = glGetUniformLocation(p->id, "model");
    p->u_view = glGetUniformLocation(p->id, "view");
    p->u_proj = glGetUniformLocation(p->id, "projection");
    p->u_tex = glGetUniformLocation(p->id, "texture");
    p->u_color = glGetUniformLocation(p->id, "Color");
}

/* ------------------------------------------------------------------------------------------ state */

#define ATLAS 2048
#define MAX_VERTS (6 * 12000)

typedef struct {
    float x, y, z, u, v, r, g, b, a;
} vert_t;

static struct {
    program_t mask, image;
    program_t* current;
    vert_t* verts;
    int nverts;
    GLuint atlas_tex;
    uint8_t* atlas;
    int dirty_y0, dirty_y1;
    /* shelf packer */
    int shelf_x, shelf_y, shelf_h;
    float white_u, white_v;
    int glow_x, glow_y;
    float proj[16];
    int fb_w, fb_h;
    xform_t xf[16];
    int nxf;
    float alpha;
    GLuint bound_tex;
} G;

/* ------------------------------------------------------------------------------------------ colors & transforms */

rgba hsl(float h, float s, float l, float a) {
    h = fmodf(h, 360.f);
    if (h < 0) h += 360.f;
    float c = (1 - fabsf(2 * l - 1)) * s, x = c * (1 - fabsf(fmodf(h / 60.f, 2) - 1)), m = l - c / 2;
    float r = 0, g = 0, b = 0;
    if (h < 60) r = c, g = x;
    else if (h < 120) r = x, g = c;
    else if (h < 180) g = c, b = x;
    else if (h < 240) g = x, b = c;
    else if (h < 300) r = x, b = c;
    else r = c, b = x;
    return (rgba){r + m, g + m, b + m, a};
}

xform_t xf_identity(void) {
    return (xform_t){{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}};
}
xform_t xf_translate(float x, float y, float z) {
    return (xform_t){{1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z}};
}
/* CSS rotateY: positive angles turn the right edge away from the viewer (z toward the viewer) */
xform_t xf_rot_y(float a) {
    float c = cosf(a), s = sinf(a);
    return (xform_t){{c, 0, s, 0, 0, 1, 0, 0, -s, 0, c, 0}};
}
xform_t xf_scale(float s) {
    return (xform_t){{s, 0, 0, 0, 0, s, 0, 0, 0, 0, s, 0}};
}
xform_t xf_mul(xform_t a, xform_t b) {
    xform_t r;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 4; j++) {
            float v = a.m[i * 4 + 0] * b.m[0 * 4 + j] + a.m[i * 4 + 1] * b.m[1 * 4 + j] + a.m[i * 4 + 2] * b.m[2 * 4 + j];
            if (j == 3) v += a.m[i * 4 + 3];
            r.m[i * 4 + j] = v;
        }
    }
    return r;
}

static inline void xf_apply(const xform_t* t, float x, float y, float z, float* o) {
    o[0] = t->m[0] * x + t->m[1] * y + t->m[2] * z + t->m[3];
    o[1] = t->m[4] * x + t->m[5] * y + t->m[6] * z + t->m[7];
    o[2] = t->m[8] * x + t->m[9] * y + t->m[10] * z + t->m[11];
}

void gfx_push_xform(xform_t x) {
    if (G.nxf < 15) {
        G.xf[G.nxf + 1] = xf_mul(G.xf[G.nxf], x);
        G.nxf++;
    }
}
void gfx_pop_xform(void) {
    if (G.nxf > 0) G.nxf--;
}
void gfx_set_alpha(float a) {
    G.alpha = a < 0 ? 0 : a > 1 ? 1 : a;
}
float gfx_get_alpha(void) {
    return G.alpha;
}

/* ------------------------------------------------------------------------------------------ atlas */

static void atlas_mark(int y0, int y1) {
    if (y0 < G.dirty_y0) G.dirty_y0 = y0;
    if (y1 > G.dirty_y1) G.dirty_y1 = y1;
}

static void glyphs_reset(void);
static void masks_reset(void);
static void atlas_bootstrap(void);

/* returns false when the atlas is full (the caller resets it) */
static bool atlas_alloc(int w, int h, int* ox, int* oy) {
    w += 2, h += 2; /* 1px transparent gutter so bilinear filtering never bleeds */
    if (w > ATLAS) return false;
    if (G.shelf_x + w > ATLAS) {
        G.shelf_y += G.shelf_h;
        G.shelf_x = 0;
        G.shelf_h = 0;
    }
    if (G.shelf_y + h > ATLAS) return false;
    *ox = G.shelf_x + 1;
    *oy = G.shelf_y + 1;
    G.shelf_x += w;
    if (h > G.shelf_h) G.shelf_h = h;
    return true;
}

static void atlas_reset(void) {
    gfx_flush(); /* whatever is batched still points at the old contents */
    memset(G.atlas, 0, ATLAS * ATLAS);
    G.shelf_x = G.shelf_y = G.shelf_h = 0;
    atlas_mark(0, ATLAS);
    glyphs_reset();
    masks_reset();
    atlas_bootstrap();
    log_info("[gfx] atlas reset");
}

static bool alloc_or_reset(int w, int h, int* ox, int* oy) {
    if (atlas_alloc(w, h, ox, oy)) return true;
    atlas_reset();
    return atlas_alloc(w, h, ox, oy);
}

static void atlas_bootstrap(void) {
    int x, y;
    atlas_alloc(4, 4, &x, &y);
    for (int j = 0; j < 4; j++) memset(&G.atlas[(y + j) * ATLAS + x], 255, 4);
    G.white_u = (x + 2.f) / ATLAS;
    G.white_v = (y + 2.f) / ATLAS;
    /* soft radial glow, 128 px: smooth falloff that reaches exactly 0 at the rim */
    atlas_alloc(128, 128, &G.glow_x, &G.glow_y);
    for (int j = 0; j < 128; j++) {
        for (int i = 0; i < 128; i++) {
            float dx = (i + 0.5f - 64) / 64, dy = (j + 0.5f - 64) / 64, d2 = dx * dx + dy * dy;
            float a = d2 >= 1 ? 0 : (expf(-d2 * 3.2f) - expf(-3.2f)) / (1 - expf(-3.2f));
            G.atlas[(G.glow_y + j) * ATLAS + G.glow_x + i] = (uint8_t)(a * 255 + 0.5f);
        }
    }
    atlas_mark(0, G.shelf_y + G.shelf_h + 1);
}

/* circle / ring masks for rounded rectangles, keyed by radius and stroke */
typedef struct {
    int R, t4, x, y;
} mask_t;
static mask_t masks[96];
static int nmasks;
static void masks_reset(void) {
    nmasks = 0;
}

static const mask_t* get_mask(int R, float t) {
    int t4 = (int)(t * 4 + 0.5f);
    for (int i = 0; i < nmasks; i++)
        if (masks[i].R == R && masks[i].t4 == t4) return &masks[i];
    int n = 2 * R + 2, x, y;
    if (nmasks == (int)(sizeof masks / sizeof masks[0])) nmasks = 0;
    if (!alloc_or_reset(n, n, &x, &y)) return NULL;
    float c = R + 1.f;
    for (int j = 0; j < n; j++) {
        for (int i = 0; i < n; i++) {
            float dx = i + 0.5f - c, dy = j + 0.5f - c, d = sqrtf(dx * dx + dy * dy);
            float a = R - d + 0.5f;
            a = a < 0 ? 0 : a > 1 ? 1 : a;
            if (t4 > 0) {
                float in = d - (R - t4 / 4.f) + 0.5f;
                in = in < 0 ? 0 : in > 1 ? 1 : in;
                a *= in;
            }
            G.atlas[(y + j) * ATLAS + x + i] = (uint8_t)(a * 255 + 0.5f);
        }
    }
    atlas_mark(y, y + n);
    mask_t* m = &masks[nmasks++];
    *m = (mask_t){R, t4, x, y};
    return m;
}

/* ------------------------------------------------------------------------------------------ batching */

static void use_program(program_t* p) {
    if (G.current == p) return;
    G.current = p;
    glUseProgram(p->id);
    static const float I[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (p->u_model >= 0) glUniformMatrix4fv(p->u_model, 1, GL_FALSE, I);
    if (p->u_view >= 0) glUniformMatrix4fv(p->u_view, 1, GL_FALSE, I);
    if (p->u_proj >= 0) glUniformMatrix4fv(p->u_proj, 1, GL_FALSE, G.proj);
    if (p->u_tex >= 0) glUniform1i(p->u_tex, 0);
}

/* Client-side vertex arrays, as the previous Store used: on Piglet a glBufferData per draw stalls the GPU
   and churns the small video memory pool that textures also live in. */
static void bind_attribs(program_t* p, const vert_t* v) {
    const GLsizei st = sizeof(vert_t);
    const float* base = (const float*)v;
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    if (p->a_vertex >= 0) {
        glEnableVertexAttribArray(p->a_vertex);
        glVertexAttribPointer(p->a_vertex, 3, GL_FLOAT, GL_FALSE, st, base);
    }
    if (p->a_uv >= 0) {
        glEnableVertexAttribArray(p->a_uv);
        glVertexAttribPointer(p->a_uv, 2, GL_FLOAT, GL_FALSE, st, base + 3);
    }
    if (p->a_color >= 0) {
        glEnableVertexAttribArray(p->a_color);
        glVertexAttribPointer(p->a_color, 4, GL_FLOAT, GL_FALSE, st, base + 5);
    }
}

static void bind_tex(GLuint t) {
    if (G.bound_tex == t) return;
    G.bound_tex = t;
    glBindTexture(GL_TEXTURE_2D, t);
}

static void upload_atlas(void) {
    if (G.dirty_y1 <= G.dirty_y0) return;
    bind_tex(G.atlas_tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, G.dirty_y0, ATLAS, G.dirty_y1 - G.dirty_y0, GL_ALPHA, GL_UNSIGNED_BYTE,
                    G.atlas + G.dirty_y0 * ATLAS);
    G.dirty_y0 = ATLAS;
    G.dirty_y1 = 0;
}

void gfx_flush(void) {
    if (!G.nverts) return;
    use_program(&G.mask);
    upload_atlas();
    bind_tex(G.atlas_tex);
    bind_attribs(&G.mask, G.verts);
    glDrawArrays(GL_TRIANGLES, 0, G.nverts);
    G.nverts = 0;
}

static inline void push_v(float x, float y, float u, float v, rgba c) {
    vert_t* o = &G.verts[G.nverts++];
    float p[3];
    xf_apply(&G.xf[G.nxf], x, y, 0, p);
    o->x = p[0], o->y = p[1], o->z = p[2];
    o->u = u, o->v = v;
    o->r = c.r, o->g = c.g, o->b = c.b, o->a = c.a * G.alpha;
}

/* quad with per-corner colors: tl, tr, br, bl */
static void quad4(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, rgba tl, rgba tr, rgba br,
                  rgba bl) {
    if (G.nverts + 6 > MAX_VERTS) gfx_flush();
    push_v(x0, y0, u0, v0, tl);
    push_v(x1, y0, u1, v0, tr);
    push_v(x1, y1, u1, v1, br);
    push_v(x0, y0, u0, v0, tl);
    push_v(x1, y1, u1, v1, br);
    push_v(x0, y1, u0, v1, bl);
}
static inline void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, rgba c) {
    quad4(x0, y0, x1, y1, u0, v0, u1, v1, c, c, c, c);
}

/* ------------------------------------------------------------------------------------------ shapes */

void gfx_rect(float x, float y, float w, float h, rgba c) {
    if (w <= 0 || h <= 0 || c.a <= 0) return;
    quad(x, y, x + w, y + h, G.white_u, G.white_v, G.white_u, G.white_v, c);
}
void gfx_quad_grad(float x, float y, float w, float h, rgba tl, rgba tr, rgba br, rgba bl) {
    if (w <= 0 || h <= 0) return;
    quad4(x, y, x + w, y + h, G.white_u, G.white_v, G.white_u, G.white_v, tl, tr, br, bl);
}
void gfx_rect_vgrad(float x, float y, float w, float h, rgba top, rgba bottom) {
    gfx_quad_grad(x, y, w, h, top, top, bottom, bottom);
}
void gfx_rect_hgrad(float x, float y, float w, float h, rgba left, rgba right) {
    gfx_quad_grad(x, y, w, h, left, right, right, left);
}

static void nine_slice(float x, float y, float w, float h, float r, float t, rgba c) {
    if (w <= 0 || h <= 0 || c.a <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r < 0.75f) {
        if (t <= 0) gfx_rect(x, y, w, h, c);
        else {
            gfx_rect(x, y, w, t, c);
            gfx_rect(x, y + h - t, w, t, c);
            gfx_rect(x, y + t, t, h - 2 * t, c);
            gfx_rect(x + w - t, y + t, t, h - 2 * t, c);
        }
        return;
    }
    int R = (int)ceilf(r);
    if (R > 64) R = 64;
    /* the mask stroke is in mask pixels; scale it so the drawn stroke is t screen pixels */
    const mask_t* m = get_mask(R, t > 0 ? t * R / r : 0);
    if (!m) return;
    const float A = ATLAS;
    float u0 = (m->x + 1) / A, uc = (m->x + 1 + R) / A, u1 = (m->x + 1 + 2 * R) / A;
    float v0 = (m->y + 1) / A, vc = (m->y + 1 + R) / A, v1 = (m->y + 1 + 2 * R) / A;
    float xa = x + r, xb = x + w - r, ya = y + r, yb = y + h - r;
    /* corners */
    quad(x, y, xa, ya, u0, v0, uc, vc, c);
    quad(xb, y, x + w, ya, uc, v0, u1, vc, c);
    quad(xb, yb, x + w, y + h, uc, vc, u1, v1, c);
    quad(x, yb, xa, y + h, u0, vc, uc, v1, c);
    /* edges */
    if (xb > xa) {
        quad(xa, y, xb, ya, uc, v0, uc, vc, c);
        quad(xa, yb, xb, y + h, uc, vc, uc, v1, c);
    }
    if (yb > ya) {
        quad(x, ya, xa, yb, u0, vc, uc, vc, c);
        quad(xb, ya, x + w, yb, uc, vc, u1, vc, c);
    }
    /* centre (strokes leave it empty) */
    if (t <= 0 && xb > xa && yb > ya) quad(xa, ya, xb, yb, G.white_u, G.white_v, G.white_u, G.white_v, c);
}

void gfx_rrect(float x, float y, float w, float h, float r, rgba c) {
    nine_slice(x, y, w, h, r, 0, c);
}
void gfx_rrect_line(float x, float y, float w, float h, float r, float t, rgba c) {
    if (r < t) r = t;
    nine_slice(x, y, w, h, r, t, c);
}
void gfx_circle(float cx, float cy, float r, rgba c) {
    nine_slice(cx - r, cy - r, 2 * r, 2 * r, r, 0, c);
}
void gfx_ring(float cx, float cy, float r, float t, rgba c) {
    nine_slice(cx - r, cy - r, 2 * r, 2 * r, r, t, c);
}

void gfx_glow(float cx, float cy, float rx, float ry, rgba c) {
    if (c.a <= 0) return;
    const float A = ATLAS;
    quad(cx - rx, cy - ry, cx + rx, cy + ry, (G.glow_x + 0.5f) / A, (G.glow_y + 0.5f) / A, (G.glow_x + 127.5f) / A,
         (G.glow_y + 127.5f) / A, c);
}

/* ------------------------------------------------------------------------------------------ text */

typedef struct {
    uint8_t* data;
    stbtt_fontinfo info;
    bool ok, tried;
    const char* file;
} font_file_t;

/* primary faces, then lazily-loaded fallbacks for scripts Inter does not cover */
static font_file_t faces[F_COUNT] = {
    {.file = "InterTight-640.ttf"}, {.file = "InterTight-560.ttf"},       {.file = "InterTight-400.ttf"},
    {.file = "JetBrainsMono-Regular.ttf"}, {.file = "JetBrainsMono-Medium.ttf"},
};
static font_file_t fallbacks[] = {
    {.file = "HelveticaWorld-Multi.ttf"}, {.file = "NotoSansJP-Regular.ttf"}, {.file = "NotoSansSC-Regular.ttf"},
    {.file = "NotoSansKR-Regular.ttf"},   {.file = "NotoSansThai-Regular.ttf"},
};
static char font_dir[512];

static bool load_face(font_file_t* f) {
    if (f->tried) return f->ok;
    f->tried = true;
    size_t len;
    const uint8_t* embedded = fonts_embedded(f->file, &len);
    if (embedded && len) {
        f->ok = stbtt_InitFont(&f->info, embedded, stbtt_GetFontOffsetForIndex(embedded, 0)) != 0;
        if (!f->ok) log_warn("[gfx] bad embedded font: %s", f->file);
        return f->ok;
    }
    char path[700];
    snprintf(path, sizeof path, "%s/%s", font_dir, f->file);
    FILE* fp = fopen(path, "rb");
    if (!fp) {
        log_warn("[gfx] font missing: %s", path);
        return false;
    }
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    f->data = malloc(n);
    if (!f->data || fread(f->data, 1, n, fp) != (size_t)n) {
        fclose(fp);
        free(f->data);
        f->data = NULL;
        return false;
    }
    fclose(fp);
    f->ok = stbtt_InitFont(&f->info, f->data, stbtt_GetFontOffsetForIndex(f->data, 0)) != 0;
    if (!f->ok) log_warn("[gfx] bad font: %s", path);
    return f->ok;
}

typedef struct {
    uint32_t key_cp;
    uint16_t key_font, key_size; /* size in 1/4 px */
    int16_t x, y, w, h;          /* atlas rect */
    int16_t xoff, yoff;
    float adv;
    int8_t fb; /* -1 primary, else fallback index */
    bool used;
} glyph_t;

#define GLYPHS 8192
static glyph_t glyphs[GLYPHS];
static void glyphs_reset(void) {
    memset(glyphs, 0, sizeof glyphs);
}

static font_file_t* face_for(int font, uint32_t cp, int* fb_out) {
    font_file_t* f = &faces[font];
    if (load_face(f) && stbtt_FindGlyphIndex(&f->info, cp)) {
        *fb_out = -1;
        return f;
    }
    for (int i = 0; i < (int)(sizeof fallbacks / sizeof fallbacks[0]); i++) {
        if (load_face(&fallbacks[i]) && stbtt_FindGlyphIndex(&fallbacks[i].info, cp)) {
            *fb_out = i;
            return &fallbacks[i];
        }
    }
    *fb_out = -1;
    return f->ok ? f : NULL;
}

static const glyph_t* get_glyph(int font, float size, uint32_t cp) {
    uint16_t qs = (uint16_t)(size * 4 + 0.5f);
    uint32_t hsh = (cp * 2654435761u) ^ (font * 40503u) ^ (qs * 2246822519u);
    for (int probe = 0; probe < 64; probe++) {
        glyph_t* g = &glyphs[(hsh + probe) & (GLYPHS - 1)];
        if (g->used && g->key_cp == cp && g->key_font == font && g->key_size == qs) return g;
        if (!g->used) {
            int fb;
            font_file_t* f = face_for(font, cp, &fb);
            if (!f) return NULL;
            float sc = stbtt_ScaleForMappingEmToPixels(&f->info, qs / 4.f);
            int adv, lsb, x0, y0, x1, y1;
            stbtt_GetCodepointHMetrics(&f->info, cp, &adv, &lsb);
            stbtt_GetCodepointBitmapBox(&f->info, cp, sc, sc, &x0, &y0, &x1, &y1);
            int w = x1 - x0, h = y1 - y0, ax = 0, ay = 0;
            if (w > 0 && h > 0) {
                /* a reset here also empties the glyph table; g is still the right (empty) slot */
                if (!alloc_or_reset(w, h, &ax, &ay)) return NULL;
                stbtt_MakeCodepointBitmap(&f->info, &G.atlas[ay * ATLAS + ax], w, h, ATLAS, sc, sc, cp);
                atlas_mark(ay, ay + h);
            }
            g->used = true;
            g->key_cp = cp;
            g->key_font = font;
            g->key_size = qs;
            g->x = ax, g->y = ay, g->w = w, g->h = h;
            g->xoff = x0, g->yoff = y0;
            g->adv = adv * sc;
            g->fb = fb;
            return g;
        }
    }
    /* table crowded: start fresh next time */
    glyphs_reset();
    return NULL;
}

static uint32_t upper_cp(uint32_t cp) {
    if (cp >= 'a' && cp <= 'z') return cp - 32;
    if (cp >= 0xE0 && cp <= 0xFE && cp != 0xF7) return cp - 32;
    return cp;
}

float gfx_ascent(tstyle s) {
    font_file_t* f = &faces[s.font];
    if (!load_face(f)) return s.size * 0.8f;
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&f->info, &asc, &desc, &gap);
    return asc * stbtt_ScaleForMappingEmToPixels(&f->info, s.size);
}

/* stbtt's kerning lookup (two cmap searches plus a GPOS walk per pair) is far too slow to repeat for every
   character every frame on the console's CPU, so pairs are cached in font units. */
#define KERN_CACHE 8192
static struct {
    uint32_t a, b;
    int16_t font, units;
} kcache[KERN_CACHE];

static float kern(int font, float size, uint32_t a, uint32_t b) {
    font_file_t* f = &faces[font];
    if (!f->ok || !a) return 0;
    uint32_t h = ((a * 2654435761u) ^ (b * 40503u) ^ ((uint32_t)font * 2246822519u)) & (KERN_CACHE - 1);
    if (kcache[h].a != a || kcache[h].b != b || kcache[h].font != font) {
        kcache[h].a = a;
        kcache[h].b = b;
        kcache[h].font = (int16_t)font;
        kcache[h].units = (int16_t)stbtt_GetCodepointKernAdvance(&f->info, a, b);
    }
    return kcache[h].units * stbtt_ScaleForMappingEmToPixels(&f->info, size);
}

/* lays out (and optionally draws) up to n bytes of str; returns the pen advance */
static float run(tstyle s, float x, float y, const char* str, int n, rgba c, bool draw) {
    float pen = x, track = s.tracking * s.size;
    uint32_t prev = 0;
    const char* p = str;
    const char* end = n < 0 ? NULL : str + n;
    while (*p && (!end || p < end)) {
        uint32_t cp = utf8_next(&p);
        if (s.upper) cp = upper_cp(cp);
        if (cp == '\n') continue;
        const glyph_t* g = get_glyph(s.font, s.size, cp);
        if (!g) continue;
        if (g->fb < 0) pen += kern(s.font, s.size, prev, cp);
        if (draw && g->w > 0 && c.a > 0) {
            /* snap flat text to whole pixels so it stays crisp */
            float gx = G.nxf ? pen + g->xoff : floorf(pen + 0.5f) + g->xoff;
            float gy = G.nxf ? y + g->yoff : floorf(y + 0.5f) + g->yoff;
            const float A = ATLAS;
            quad(gx, gy, gx + g->w, gy + g->h, g->x / A, g->y / A, (g->x + g->w) / A, (g->y + g->h) / A, c);
        }
        pen += g->adv + track;
        prev = cp;
    }
    if (pen > x) pen -= track; /* no trailing letter spacing */
    return pen - x;
}

float gfx_text(tstyle s, float x, float y, const char* str, rgba c) {
    return str ? run(s, x, y, str, -1, c, true) : 0;
}
float gfx_text_w(tstyle s, const char* str) {
    return str ? run(s, 0, 0, str, -1, (rgba){0}, false) : 0;
}
float gfx_text_right(tstyle s, float rx, float y, const char* str, rgba c) {
    float w = gfx_text_w(s, str);
    gfx_text(s, rx - w, y, str, c);
    return w;
}
float gfx_text_center(tstyle s, float cx, float y, const char* str, rgba c) {
    float w = gfx_text_w(s, str);
    gfx_text(s, cx - w / 2, y, str, c);
    return w;
}

float gfx_text_fit(tstyle s, float x, float y, float max_w, const char* str, rgba c) {
    if (!str) return 0;
    float w = gfx_text_w(s, str);
    if (w <= max_w) return gfx_text(s, x, y, str, c);
    float ell = gfx_text_w(s, "\xE2\x80\xA6");
    /* binary search the longest prefix that fits with the ellipsis */
    int lo = 0, hi = (int)strlen(str);
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        while (mid > 0 && (str[mid] & 0xC0) == 0x80) mid--; /* stay on a code point boundary */
        if (mid <= lo) break;
        if (run(s, 0, 0, str, mid, c, false) + ell <= max_w) lo = mid;
        else hi = mid - 1;
    }
    while (lo > 0 && str[lo - 1] == ' ') lo--;
    float dw = run(s, x, y, str, lo, c, true);
    return dw + gfx_text(s, x + dw, y, "\xE2\x80\xA6", c);
}

int gfx_text_wrap(tstyle s, float x, float y, float max_w, float line_h, int max_lines, const char* str, rgba c) {
    if (!str) return 0;
    int lines = 0;
    const char* p = str;
    while (*p && lines < max_lines) {
        /* explicit newlines end a line */
        const char* nl = strchr(p, '\n');
        int para = nl ? (int)(nl - p) : (int)strlen(p);
        /* longest run of words that fits */
        int best = 0, i = 0;
        while (i <= para) {
            if (i == para || p[i] == ' ') {
                if (run(s, 0, 0, p, i, c, false) <= max_w || best == 0) best = i;
                else break;
            }
            i++;
        }
        if (best == 0) best = para; /* a single long word */
        bool last = lines == max_lines - 1 && (best < para || nl);
        if (c.a > 0) {
            if (last) {
                char tmp[1024];
                int n = para < (int)sizeof tmp - 1 ? para : (int)sizeof tmp - 1;
                memcpy(tmp, p, n);
                tmp[n] = 0;
                gfx_text_fit(s, x, y + lines * line_h, max_w, tmp, c);
            } else {
                run(s, x, y + lines * line_h, p, best, c, true);
            }
        }
        lines++;
        p += best;
        while (*p == ' ') p++;
        if (*p == '\n') p++;
        if (last) break;
    }
    return lines;
}

/* ------------------------------------------------------------------------------------------ images */

bool gfx_image_from_rgba(image_t* out, const uint8_t* px, int w, int h) {
    GLuint t;
    glGenTextures(1, &t);
    if (!t) return false;
    glBindTexture(GL_TEXTURE_2D, t);
    G.bound_tex = t;
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    while (glGetError() != GL_NO_ERROR) {}
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    GLenum err = glGetError();
    if (err != GL_NO_ERROR) {
        /* typically GL_OUT_OF_MEMORY: do not leak the texture name */
        log_warn("[gfx] texture upload %dx%d failed: 0x%x", w, h, err);
        glDeleteTextures(1, &t);
        G.bound_tex = 0;
        out->tex = 0;
        return false;
    }
    out->tex = t;
    out->w = w;
    out->h = h;
    return true;
}

void gfx_image_free(image_t* img) {
    if (img->tex) {
        if (G.bound_tex == img->tex) G.bound_tex = 0;
        glDeleteTextures(1, &img->tex);
    }
    img->tex = 0;
}

void gfx_image_quad(const image_t* img, const float c[4][3], float alpha) {
    if (!img || !img->tex || alpha * G.alpha <= 0.002f) return;
    gfx_flush();
    use_program(&G.image);
    if (G.image.u_color >= 0) glUniform4f(G.image.u_color, 1, 1, 1, alpha * G.alpha);
    static const float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    static const int order[6] = {0, 1, 2, 0, 2, 3};
    vert_t v[6];
    for (int i = 0; i < 6; i++) {
        int k = order[i];
        float p[3];
        xf_apply(&G.xf[G.nxf], c[k][0], c[k][1], c[k][2], p);
        v[i] = (vert_t){p[0], p[1], p[2], uv[k][0], uv[k][1], 1, 1, 1, 1};
    }
    bind_tex(img->tex);
    bind_attribs(&G.image, v);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

void gfx_image(const image_t* img, float x, float y, float w, float h, float alpha) {
    float c[4][3] = {{x, y, 0}, {x + w, y, 0}, {x + w, y + h, 0}, {x, y + h, 0}};
    gfx_image_quad(img, c, alpha);
}

/* ------------------------------------------------------------------------------------------ frame */

void gfx_set_perspective(float ox, float oy, float d) {
    gfx_flush();
    float W = VW, H = VH;
    float* P = G.proj; /* column-major */
    memset(P, 0, sizeof G.proj);
    P[0] = 2 / W;
    P[5] = -2 / H;
    P[8] = (1 - 2 * ox / W) / d;
    P[9] = -(1 - 2 * oy / H) / d;
    P[11] = -1 / d;
    P[12] = -1;
    P[13] = 1;
    P[15] = 1;
    G.current = NULL; /* use_program() uploads the new projection on the next draw */
}

void gfx_clip(float x, float y, float w, float h) {
    gfx_flush();
    float sx = (float)G.fb_w / VW, sy = (float)G.fb_h / VH;
    glEnable(GL_SCISSOR_TEST);
    glScissor((GLint)(x * sx), (GLint)(G.fb_h - (y + h) * sy), (GLsizei)(w * sx + 0.5f), (GLsizei)(h * sy + 0.5f));
}
void gfx_unclip(void) {
    gfx_flush();
    glDisable(GL_SCISSOR_TEST);
}

bool gfx_init(const char* dir) {
    snprintf(font_dir, sizeof font_dir, "%s", dir);
#if defined(__ORBIS__)
    G.mask.id = build_program(font_vs, font_vs_length, font_fs, font_fs_length);
    G.image.id = build_program(coverflow_vs1, coverflow_vs1_length, coverflow_fs1, coverflow_fs1_length);
#else
    G.mask.id = build_program(mask_vs_src, 0, mask_fs_src, 0);
    G.image.id = build_program(image_vs_src, 0, image_fs_src, 0);
#endif
    if (!G.mask.id || !G.image.id) return false;
    program_locate(&G.mask);
    program_locate(&G.image);

    G.verts = malloc(MAX_VERTS * sizeof(vert_t));
    G.atlas = calloc(ATLAS, ATLAS);
    if (!G.verts || !G.atlas) return false;
    glGenTextures(1, &G.atlas_tex);
    glBindTexture(GL_TEXTURE_2D, G.atlas_tex);
    G.bound_tex = G.atlas_tex;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, ATLAS, ATLAS, 0, GL_ALPHA, GL_UNSIGNED_BYTE, G.atlas);
    G.dirty_y0 = ATLAS;
    G.dirty_y1 = 0;
    atlas_bootstrap();
    G.xf[0] = xf_identity();
    G.alpha = 1;
    gfx_set_perspective(VW / 2.f, VH / 2.f, 1400);
    for (int i = 0; i < F_COUNT; i++) load_face(&faces[i]);
    return faces[F_BODY].ok;
}

void gfx_begin(int fb_w, int fb_h) {
    G.fb_w = fb_w;
    G.fb_h = fb_h;
    G.nxf = 0;
    G.alpha = 1;
    G.current = NULL;
    G.bound_tex = 0;
    glViewport(0, 0, fb_w, fb_h);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glActiveTexture(GL_TEXTURE0);
}

void gfx_end(void) {
    gfx_flush();
}
