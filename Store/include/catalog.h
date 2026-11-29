/*
 * The catalog: every app in store.db, loaded once at boot. Search narrows it into a list of indices.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { CAT_OTHER, CAT_GAME, CAT_EMULATOR, CAT_UTILITY, CAT_MEDIA, CAT_PLUGIN, CAT_COUNT } category_t;

typedef struct {
    char* tid;
    char* name;
    char* author;
    char* desc; /* desc, desc_1 and desc_2 joined with newlines */
    char* category_label;
    category_t category;
    char* image_url;   /* cover */
    char* package_url; /* download.php?tid=..., the server picks PS4/PS5 by user agent */
    char* cover_path;  /* local cache path for the cover (picpath), shared with older Store builds */
    char* version;
    char* size;
    char* fw;      /* "5.05+" */
    char* updated; /* "2024-04-01" */
    char* ps5_version;
    char* ps5_size;
    char* ps5_fw;
    long long downloads;
    int source; /* index into boot_sources(); 0 is the main store */
    bool has_ps4, has_ps5;
    float hue; /* fallback cover colour, same hash as the website */
    char initials[8];
    char search_hay[512]; /* lowercased "name tid author category" */
} app_t;

typedef struct {
    app_t* apps;
    int count;
} catalog_t;

extern catalog_t catalog;

bool catalog_load(const char* db_path);
void catalog_free(void);
/* merging several stores: start empty, then add each store.db in priority order. A title ID that is already
   in the catalog is skipped, so earlier sources win. Returns the apps added, or -1 if the file can't be read. */
void catalog_begin(void);
int catalog_add(const char* db_path, int source);
/* the same for a FPKGi content list (GAMES.json and friends); `category` labels its apps ("games", "apps"...) */
int catalog_add_json(const char* path, int source, const char* category);

/* filters by a free-text query (name, title ID, author, category); writes indices, returns the count */
int catalog_search(const char* query, int* out, int max);

/* "1.2M", "48K", "312" */
void format_count(long long n, char* out, int size);
