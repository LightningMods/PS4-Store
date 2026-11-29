/*
 * Startup: read settings.ini, bring store.db up to date (hash check, download when it changed) and load the
 * catalog. Runs on a thread so the UI can animate its loading state meanwhile.
 */
#pragma once
#include <stdbool.h>

typedef enum { BOOT_RUNNING, BOOT_READY, BOOT_FAILED } boot_state_t;

typedef struct {
    char cdn[256];      /* e.g. https://api.pkg-zone.com */
    char temp_path[256];
} settings_t;

extern settings_t settings;

/* every store host this boot used: [0] is the main store (settings.ini CDN=), then prefs' extra sources */
typedef enum { SRC_PENDING, SRC_OK, SRC_CACHED, SRC_FAILED, SRC_OFF } src_state_t;
typedef struct {
    char url[256];
    src_state_t state;
    int apps; /* added to the catalog (duplicates of an earlier source don't count) */
} source_status_t;

/* reads settings.ini and the extra sources, then syncs and loads every catalog on a thread; call again to
   reload (the UI must not touch the catalog until boot_state() is BOOT_READY) */
void boot_start(void);
int boot_sources(const source_status_t** out);
boot_state_t boot_state(void);
const char* boot_status(void); /* what it is doing / why it failed */
bool boot_offline(void);       /* catalog came from the cached store.db */
double boot_synced_at(void);   /* plat_now() when the catalog was confirmed fresh */
