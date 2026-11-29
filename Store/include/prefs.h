/*
 * The viewer's choices, kept across launches in <data dir>/ui_prefs.txt:
 *   view=grid|rail
 *   music=0|1
 *   source=1 https://example.com     (one line per extra store host; 1 on, 0 off)
 * The main store's address stays in settings.ini (CDN=), which the loader also reads for its updates.
 */
#pragma once
#include <stdbool.h>

#define MAX_SOURCES 8

typedef struct {
    char url[256];
    bool on;
} pref_source_t;

typedef struct {
    bool grid, music;
    pref_source_t src[MAX_SOURCES];
    int nsrc;
} prefs_t;

extern prefs_t prefs;

void prefs_load(void);
void prefs_save(void);

/* tidies a typed address in place ("example.com/" -> "https://example.com"); NULL when usable, else why not */
const char* prefs_check_source(char* url);
