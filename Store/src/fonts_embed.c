/* The Store UI's own faces are linked into homebrew.elf. The CDN self-update replaces only the elf, so a
   console still on an older pkg has none of these files in app0 and the renderer could not start.
   The script fallbacks (HelveticaWorld, Noto) stay in the pkg: every Store pkg ships them under the same names. */
#include <string.h>
#include "fonts_embed.h"

#if defined(__ORBIS__)

/* .incbin paths are relative to the directory make runs in (store/) */
#define EMBED(sym, path)                                                                                       \
    __asm__(".section .rodata\n.balign 16\n.global " #sym "\n.hidden " #sym "\n" #sym ":\n.incbin \"" path    \
            "\"\n.global " #sym "_end\n.hidden " #sym "_end\n" #sym "_end:\n.previous\n");                      \
    extern const uint8_t sym[], sym##_end[];

EMBED(font_inter_640, "assets/fonts/InterTight-640.ttf")
EMBED(font_inter_560, "assets/fonts/InterTight-560.ttf")
EMBED(font_inter_400, "assets/fonts/InterTight-400.ttf")
EMBED(font_mono_regular, "assets/fonts/JetBrainsMono-Regular.ttf")
EMBED(font_mono_medium, "assets/fonts/JetBrainsMono-Medium.ttf")

static const struct {
    const char* file;
    const uint8_t *start, *end;
} embedded[] = {
    {"InterTight-640.ttf", font_inter_640, font_inter_640_end},
    {"InterTight-560.ttf", font_inter_560, font_inter_560_end},
    {"InterTight-400.ttf", font_inter_400, font_inter_400_end},
    {"JetBrainsMono-Regular.ttf", font_mono_regular, font_mono_regular_end},
    {"JetBrainsMono-Medium.ttf", font_mono_medium, font_mono_medium_end},
};

const uint8_t* fonts_embedded(const char* file, size_t* len) {
    for (size_t i = 0; i < sizeof embedded / sizeof embedded[0]; i++)
        if (strcmp(embedded[i].file, file) == 0) {
            *len = (size_t)(embedded[i].end - embedded[i].start);
            return embedded[i].start;
        }
    return NULL;
}

#else /* desktop preview: assets/ sits next to the binary */

const uint8_t* fonts_embedded(const char* file, size_t* len) {
    (void)file;
    *len = 0;
    return NULL;
}

#endif
