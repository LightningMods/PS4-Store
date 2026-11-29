#include "thread.h"
#include "boot.h"
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "catalog.h"
#include "ini.h"
#include "log.h"
#include "md5.h"
#include "net.h"
#include "plat.h"
#include "prefs.h"
#include <sys/stat.h>

settings_t settings;

static volatile boot_state_t state = BOOT_RUNNING;
static char status[128] = "Starting";
static volatile bool offline;
static double synced_at;
static pthread_t th;

static void set_status(const char* s) {
    snprintf(status, sizeof status, "%s", s);
    log_info("[boot] %s", s);
}

static int on_ini(void* user, const char* section, const char* name, const char* value, int lineno) {
    (void)user, (void)section, (void)lineno;
    if (!strcasecmp(name, "CDN") && value[0]) snprintf(settings.cdn, sizeof settings.cdn, "%s", value);
    else if (!strcasecmp(name, "temppath") && value[0]) snprintf(settings.temp_path, sizeof settings.temp_path, "%s", value);
    return 1;
}

static void load_settings(void) {
    snprintf(settings.cdn, sizeof settings.cdn, "https://api.pkg-zone.com");
    settings.temp_path[0] = 0;
    char path[600];
    /* a settings.ini on a USB stick wins, as in every earlier Store build */
    for (int u = 0; u < 8; u++) {
        snprintf(path, sizeof path, "/mnt/usb%d/settings.ini", u);
        if (access(path, R_OK) == 0) {
            ini_parse(path, on_ini, NULL);
            goto done;
        }
    }
    snprintf(path, sizeof path, "%s/settings.ini", plat_data_dir());
    if (access(path, R_OK) == 0) ini_parse(path, on_ini, NULL);
done:;
    const char* env = getenv("STORE_CDN");
    if (env) snprintf(settings.cdn, sizeof settings.cdn, "%s", env);
    size_t n = strlen(settings.cdn);
    while (n && settings.cdn[n - 1] == '/') settings.cdn[--n] = 0;
    log_info("[boot] CDN %s", settings.cdn);
}

static bool md5_file_hex(const char* path, char out[33]) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    MD5_CTX ctx;
    MD5_Init(&ctx);
    unsigned char buf[16384], dig[16];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) MD5_Update(&ctx, buf, n);
    fclose(f);
    MD5_Final(dig, &ctx);
    for (int i = 0; i < 16; i++) sprintf(out + i * 2, "%02x", dig[i]);
    return true;
}

/* {"hash":"<md5>"} */
static bool remote_hash(const char* base, char out[33]) {
    char url[400];
    snprintf(url, sizeof url, "%s/api.php?db_check_hash=true", base);
    char* body = net_get_text(url, 4096);
    if (!body) return false;
    char* h = strstr(body, "\"hash\"");
    bool ok = false;
    if (h && (h = strchr(h + 6, '"'))) {
        h++;
        int i = 0;
        while (h[i] && h[i] != '"' && i < 32) out[i] = h[i], i++;
        out[i] = 0;
        ok = i == 32;
    }
    free(body);
    return ok;
}

static source_status_t sources[1 + MAX_SOURCES];
static int nsources;

/* a link to a FPKGi-style content list (GAMES.json, APPS.json...) rather than a PKG-Zone host */
static bool is_json_source(const char* url) {
    const char* q = strchr(url, '?');
    size_t n = q ? (size_t)(q - url) : strlen(url);
    return n > 5 && !strncasecmp(url + n - 5, ".json", 5);
}

/* "https://host/lists/GAMES.json" -> "games": labels that list's apps */
static void json_category(const char* url, char* out, size_t n) {
    const char* q = strchr(url, '?');
    const char* end = q ? q : url + strlen(url);
    const char* b = end;
    while (b > url && b[-1] != '/') b--;
    size_t len = (size_t)(end - b) > 5 ? (size_t)(end - b) - 5 : 0; /* drop ".json" */
    if (len >= n) len = n - 1;
    for (size_t k = 0; k < len; k++) out[k] = (char)tolower((unsigned char)b[k]);
    out[len] = 0;
}

/* each extra source caches its catalog under a name derived from its address */
static void source_db_path(int i, char* out, size_t n) {
    const char* env_db = getenv("STORE_DB");
    if (i == 0) {
        if (env_db) snprintf(out, n, "%s", env_db);
        else snprintf(out, n, "%s/store.db", plat_data_dir());
        return;
    }
    MD5_CTX ctx;
    unsigned char dig[16];
    MD5_Init(&ctx);
    MD5_Update(&ctx, sources[i].url, (unsigned long)strlen(sources[i].url));
    MD5_Final(dig, &ctx);
    snprintf(out, n, "%s/sources/%02x%02x%02x%02x%02x%02x.%s", plat_data_dir(), dig[0], dig[1], dig[2], dig[3], dig[4], dig[5],
             is_json_source(sources[i].url) ? "json" : "db");
}

/* a content list has no change check: fetch it every time, fall back to the saved copy */
static src_state_t sync_json(int i, const char* path) {
    int r = net_get_file(sources[i].url, path, NULL, NULL, NULL);
    if (r == 0) return SRC_OK;
    log_warn("[boot] %s download failed (%d)", sources[i].url, r);
    return access(path, R_OK) == 0 ? SRC_CACHED : SRC_FAILED;
}

/* brings one source's store.db up to date: OK when it matches the server, CACHED when only a saved copy is
   available, FAILED when there is nothing to show */
static src_state_t sync_source(int i, const char* db) {
    const char* base = sources[i].url;
    char remote[33] = {0}, local[33] = {0};
    bool have_local = md5_file_hex(db, local);
    bool have_remote = remote_hash(base, remote);
    bool fresh = have_remote && have_local && !strcasecmp(remote, local);
    /* hosts without the PKG-Zone hash API still serve store.db: fetch it every time instead */
    if ((have_remote && !fresh) || (!have_remote && i > 0)) {
        char url[400];
        snprintf(url, sizeof url, "%s/store.db", base);
        int r = net_get_file(url, db, NULL, NULL, NULL);
        if (r == 0) fresh = have_local = true;
        else log_warn("[boot] %s/store.db download failed (%d)", base, r);
    }
    if (fresh) return SRC_OK;
    return have_local || access(db, R_OK) == 0 ? SRC_CACHED : SRC_FAILED;
}

static void* run(void* arg) {
    (void)arg;
    char db[600];
    bool env_db = getenv("STORE_DB") != NULL;
    int on = 0;
    for (int i = 0; i < nsources; i++) on += sources[i].state != SRC_OFF;

    for (int i = 0; i < nsources; i++) {
        if (sources[i].state == SRC_OFF) continue;
        if (i == 0) set_status("Checking for new apps");
        else {
            char s[128];
            snprintf(s, sizeof s, "Checking source %d of %d", i + 1, on);
            set_status(s);
        }
        source_db_path(i, db, sizeof db);
        if (i == 0 && env_db) sources[i].state = SRC_OK;
        else sources[i].state = i > 0 && is_json_source(sources[i].url) ? sync_json(i, db) : sync_source(i, db);
    }
    offline = sources[0].state == SRC_CACHED;

    set_status("Loading apps");
    catalog_begin();
    for (int i = 0; i < nsources; i++) {
        if (sources[i].state != SRC_OK && sources[i].state != SRC_CACHED) continue;
        source_db_path(i, db, sizeof db);
        int n;
        if (i > 0 && is_json_source(sources[i].url)) {
            char cat[48];
            json_category(sources[i].url, cat, sizeof cat);
            n = catalog_add_json(db, i, cat);
        } else
            n = catalog_add(db, i);
        if (n < 0) {
            sources[i].state = SRC_FAILED;
            if (!(i == 0 && env_db)) unlink(db); /* unreadable: fetch a fresh one next time */
        } else sources[i].apps = n;
    }
    if (catalog.count == 0) {
        set_status(sources[0].state == SRC_FAILED ? "Can't reach the store. Check the console's connection." : "The catalog could not be read.");
        state = BOOT_FAILED;
        return NULL;
    }
    synced_at = plat_now();
    set_status(offline ? "Offline: showing the saved catalog" : "Up to date");
    state = BOOT_READY;
    return NULL;
}

void boot_start(void) {
    state = BOOT_RUNNING;
    offline = false;
    /* snapshot the source list here, on the UI thread, so the worker never reads prefs while it changes */
    load_settings();
    memset(sources, 0, sizeof sources);
    snprintf(sources[0].url, sizeof sources[0].url, "%s", settings.cdn);
    nsources = 1;
    for (int i = 0; i < prefs.nsrc; i++) {
        source_status_t* s = &sources[nsources++];
        snprintf(s->url, sizeof s->url, "%s", prefs.src[i].url);
        s->state = prefs.src[i].on ? SRC_PENDING : SRC_OFF;
    }
    char dir[600];
    snprintf(dir, sizeof dir, "%s/sources", plat_data_dir());
    mkdir(dir, 0777);
    thread_start(&th, run, NULL);
    pthread_detach(th);
}

int boot_sources(const source_status_t** out) {
    *out = sources;
    return nsources;
}

boot_state_t boot_state(void) {
    return state;
}
const char* boot_status(void) {
    return status;
}
bool boot_offline(void) {
    return offline;
}
double boot_synced_at(void) {
    return synced_at;
}
