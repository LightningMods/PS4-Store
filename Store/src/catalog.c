#include "catalog.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "log.h"
#include "sqlite3.h"
#include "utf8.h"

catalog_t catalog;

static char* dup_col(sqlite3_stmt* st, int i) {
    const unsigned char* t = sqlite3_column_text(st, i);
    char* s = strdup(t ? (const char*)t : "");
    /* trim */
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    char* p = s;
    while (isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    return s;
}

/* store.db holds firmware either as JSON ('["5.05+"]') or as "5.05+, 9.00+"; show "5.05+" style */
static char* clean_fw(char* s) {
    char* o = s;
    for (char* p = s; *p; p++)
        if (*p != '[' && *p != ']' && *p != '"') *o++ = *p;
    *o = 0;
    if (!strcmp(s, "-//-")) s[0] = 0;
    return s;
}

static category_t classify(const char* label) {
    char l[64];
    int i = 0;
    for (; label[i] && i < 63; i++) l[i] = (char)tolower((unsigned char)label[i]);
    l[i] = 0;
    if (strstr(l, "emu")) return CAT_EMULATOR;
    if (strstr(l, "game")) return CAT_GAME;
    if (strstr(l, "util") || strstr(l, "dev") || strstr(l, "tool")) return CAT_UTILITY;
    if (strstr(l, "media") || strstr(l, "video") || strstr(l, "music")) return CAT_MEDIA;
    if (strstr(l, "plugin") || strstr(l, "mod") || strstr(l, "theme")) return CAT_PLUGIN;
    return CAT_OTHER;
}

/* matches the website's Cover fallback: two initials and a hue hashed from the name */
static void derive_cover_fallback(app_t* a) {
    int h = 7;
    const char* p = a->name;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        h = (int)((h * 31 + (cp & 0xFFFF)) % 360);
    }
    a->hue = (float)h;
    int n = 0;
    bool word = false;
    for (const char* q = a->name; *q && n < 2; q++) {
        unsigned char c = (unsigned char)*q;
        if (isalnum(c)) {
            if (!word) a->initials[n++] = (char)toupper(c);
            word = true;
        } else if (c == ' ') word = false;
    }
    if (!n) a->initials[n++] = '?';
    a->initials[n] = 0;
}

static const char* nice_category(const char* raw, category_t c) {
    switch (c) {
        case CAT_GAME: return "Game";
        case CAT_EMULATOR: return strstr(raw, "add") ? "Emulator add-on" : "Emulator";
        case CAT_UTILITY: return "Utility";
        case CAT_MEDIA: return "Media";
        case CAT_PLUGIN: return "Plugin";
        default: return raw[0] ? raw : "App";
    }
}

static void lower_ascii(char* s) {
    for (; *s; s++) *s = (char)tolower((unsigned char)*s);
}

bool catalog_load(const char* db_path) {
    catalog_begin();
    return catalog_add(db_path, 0) > 0;
}

void catalog_begin(void) {
    catalog_free();
}

/* a zeroed app_t at catalog.apps[catalog.count] (the caller bumps count once it is filled), NULL when out
   of memory */
static int cap;
static app_t* next_slot(void) {
    if (!catalog.apps) cap = 0;
    if (catalog.count == cap) {
        int ncap = cap ? cap * 2 : 256;
        app_t* grown = realloc(catalog.apps, ncap * sizeof(app_t));
        if (!grown) return NULL;
        catalog.apps = grown;
        memset(catalog.apps + cap, 0, (ncap - cap) * sizeof(app_t));
        cap = ncap;
    }
    return &catalog.apps[catalog.count];
}

static bool have_tid(const char* tid) {
    for (int i = 0; i < catalog.count; i++)
        if (!strcmp(catalog.apps[i].tid, tid)) return true;
    return false;
}

int catalog_add(const char* db_path, int source) {
    int before = catalog.count, dupes = 0;
    sqlite3* db = NULL;
    char uri[600];
    /* immutable: no locking, the file is replaced wholesale when the store updates it */
    snprintf(uri, sizeof uri, "file:%s?immutable=1", db_path);
    if (sqlite3_open_v2(uri, &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, NULL) != SQLITE_OK) {
        log_error("[catalog] open %s: %s", db_path, db ? sqlite3_errmsg(db) : "?");
        if (db) sqlite3_close(db);
        return -1;
    }
    /* ps5_* columns only exist in v2 databases; fall back gracefully */
    const char* q_v2 =
        "SELECT id, name, Author, desc, desc_1, desc_2, apptype, image, package, picpath, version, Size, pv, releaseddate,"
        " number_downloads, ps5_version, ps5_Size, ps5_pv FROM homebrews ORDER BY releaseddate DESC, pid DESC";
    const char* q_v1 =
        "SELECT id, name, Author, desc, desc_1, desc_2, apptype, image, package, picpath, version, Size, pv, releaseddate,"
        " number_downloads, NULL, NULL, NULL FROM homebrews ORDER BY releaseddate DESC, pid DESC";
    sqlite3_stmt* st = NULL;
    if (sqlite3_prepare_v2(db, q_v2, -1, &st, NULL) != SQLITE_OK && sqlite3_prepare_v2(db, q_v1, -1, &st, NULL) != SQLITE_OK) {
        log_error("[catalog] query: %s", sqlite3_errmsg(db));
        sqlite3_close(db);
        return -1;
    }
    while (sqlite3_step(st) == SQLITE_ROW) {
        app_t* a = next_slot();
        if (!a) break;
        a->tid = dup_col(st, 0);
        if (!a->tid[0] || (source > 0 && have_tid(a->tid))) {
            dupes += a->tid[0] != 0;
            free(a->tid);
            a->tid = NULL;
            continue;
        }
        a->source = source;
        a->name = dup_col(st, 1);
        a->author = dup_col(st, 2);
        if (!strcmp(a->author, "-//-")) a->author[0] = 0;
        char *d0 = dup_col(st, 3), *d1 = dup_col(st, 4), *d2 = dup_col(st, 5);
        size_t dn = strlen(d0) + strlen(d1) + strlen(d2) + 4;
        a->desc = malloc(dn);
        snprintf(a->desc, dn, "%s%s%s%s%s", d0, d1[0] ? "\n" : "", d1, d2[0] ? "\n" : "", d2);
        free(d0), free(d1), free(d2);
        char* raw = dup_col(st, 6);
        a->category = classify(raw);
        a->category_label = strdup(nice_category(raw, a->category));
        free(raw);
        a->image_url = dup_col(st, 7);
        a->package_url = dup_col(st, 8);
        a->cover_path = dup_col(st, 9);
        a->version = dup_col(st, 10);
        a->size = dup_col(st, 11);
        a->fw = clean_fw(dup_col(st, 12));
        a->updated = dup_col(st, 13);
        a->downloads = sqlite3_column_int64(st, 14);
        a->ps5_version = dup_col(st, 15);
        a->ps5_size = dup_col(st, 16);
        a->ps5_fw = clean_fw(dup_col(st, 17));
        /* store.db only says which build is the main one: a PS5-only app repeats its PS5 build there */
        a->has_ps5 = a->ps5_version[0] != 0;
        a->has_ps4 = !a->has_ps5 || strcmp(a->version, a->ps5_version) || strcmp(a->size, a->ps5_size);
        derive_cover_fallback(a);
        snprintf(a->search_hay, sizeof a->search_hay, "%s %s %s %s", a->name, a->tid, a->author, a->category_label);
        lower_ascii(a->search_hay);
        catalog.count++;
    }
    sqlite3_finalize(st);
    sqlite3_close(db);
    int added = catalog.count - before;
    if (dupes) log_info("[catalog] %d apps from %s (%d already listed by an earlier source)", added, db_path, dupes);
    else log_info("[catalog] %d apps from %s", added, db_path);
    return added;
}

/* ------------------------------------------------------------------ FPKGi content lists (GAMES.json etc.) */

/*
 * The format FPKGi reads, one file per category:
 *   {"DATA": {"https://host/Some.Game.pkg": {"region": "USA", "name": "Some Game", "version": "1.00",
 *             "release": "11-15-2014", "size": 1000000000, "min_fw": null, "cover_url": "https://host/c.png"}}}
 * The key is a direct link to the pkg. There is no title ID: it is taken from the link when the file name
 * carries one (CUSA12345), else a stable placeholder is made from the link. Installing reads the real ID
 * from the pkg itself, so the placeholder only names the download and the cover cache.
 */

typedef struct {
    const char *p, *end;
    int depth;
    bool err;
} jr_t;

static void j_ws(jr_t* j) {
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r')) j->p++;
}

static bool j_eat(jr_t* j, char c) {
    j_ws(j);
    if (j->p < j->end && *j->p == c) {
        j->p++;
        return true;
    }
    return false;
}

static void put_utf8(char** s, size_t* n, size_t* cap, uint32_t cp) {
    if (*n + 5 >= *cap) *s = realloc(*s, *cap *= 2);
    char* o = *s + *n;
    if (cp < 0x80) o[0] = (char)cp, *n += 1;
    else if (cp < 0x800) o[0] = (char)(0xC0 | cp >> 6), o[1] = (char)(0x80 | (cp & 63)), *n += 2;
    else if (cp < 0x10000) o[0] = (char)(0xE0 | cp >> 12), o[1] = (char)(0x80 | ((cp >> 6) & 63)), o[2] = (char)(0x80 | (cp & 63)), *n += 3;
    else
        o[0] = (char)(0xF0 | cp >> 18), o[1] = (char)(0x80 | ((cp >> 12) & 63)), o[2] = (char)(0x80 | ((cp >> 6) & 63)),
        o[3] = (char)(0x80 | (cp & 63)), *n += 4;
}

static uint32_t j_hex4(jr_t* j) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        if (j->p >= j->end || !isxdigit((unsigned char)*j->p)) {
            j->err = true;
            return 0;
        }
        char c = *j->p++;
        v = v * 16 + (uint32_t)(isdigit((unsigned char)c) ? c - '0' : (tolower((unsigned char)c) - 'a' + 10));
    }
    return v;
}

/* a JSON string as a malloc'd UTF-8 copy, NULL on a syntax error */
static char* j_string(jr_t* j) {
    if (!j_eat(j, '"')) {
        j->err = true;
        return NULL;
    }
    size_t cap = 64, n = 0;
    char* s = malloc(cap);
    while (j->p < j->end && *j->p != '"') {
        uint32_t c = (unsigned char)*j->p++;
        if (c == '\\' && j->p < j->end) {
            char e = *j->p++;
            switch (e) {
                case 'n': c = '\n'; break;
                case 't': c = '\t'; break;
                case 'r': c = '\r'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case 'u':
                    c = j_hex4(j);
                    if (c >= 0xD800 && c < 0xDC00 && j->p + 1 < j->end && j->p[0] == '\\' && j->p[1] == 'u') {
                        j->p += 2;
                        uint32_t lo = j_hex4(j);
                        c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    put_utf8(&s, &n, &cap, c);
                    continue;
                default: c = (unsigned char)e; /* \" \\ \/ */
            }
        }
        if (n + 2 >= cap) s = realloc(s, cap *= 2);
        s[n++] = (char)c;
    }
    if (j->p >= j->end || j->err) {
        j->err = true;
        free(s);
        return NULL;
    }
    j->p++;
    s[n] = 0;
    return s;
}

static void j_skip(jr_t* j);

/* a number, true/false, or a string as text; NULL for null, objects and arrays (they are skipped) */
static char* j_scalar(jr_t* j) {
    j_ws(j);
    if (j->p >= j->end) {
        j->err = true;
        return NULL;
    }
    if (*j->p == '"') return j_string(j);
    if (*j->p == '{' || *j->p == '[' || *j->p == 'n') {
        j_skip(j);
        return NULL;
    }
    const char* s = j->p;
    while (j->p < j->end && !strchr(",}] \t\r\n", *j->p)) j->p++;
    size_t n = (size_t)(j->p - s);
    char* out = malloc(n + 1);
    memcpy(out, s, n);
    out[n] = 0;
    return out;
}

static void j_skip(jr_t* j) {
    j_ws(j);
    if (j->p >= j->end || ++j->depth > 64) {
        j->err = true;
        return;
    }
    char c = *j->p;
    if (c == '"') free(j_string(j));
    else if (c == '{' || c == '[') {
        char close = c == '{' ? '}' : ']';
        j->p++;
        if (!j_eat(j, close)) {
            do {
                if (c == '{') {
                    free(j_string(j));
                    if (!j_eat(j, ':')) j->err = true;
                }
                j_skip(j);
            } while (!j->err && j_eat(j, ','));
            if (!j_eat(j, close)) j->err = true;
        }
    } else
        while (j->p < j->end && !strchr(",}] \t\r\n", *j->p)) j->p++;
    j->depth--;
}

static char* or_empty(char* s) {
    return s ? s : strdup("");
}

static char* bytes_text(const char* v) {
    double b = v ? strtod(v, NULL) : 0;
    char out[32] = "\xE2\x80\x93"; /* unknown */
    if (b >= 1073741824.0) snprintf(out, sizeof out, "%.2f GB", b / 1073741824.0);
    else if (b >= 1048576.0) snprintf(out, sizeof out, "%.1f MB", b / 1048576.0);
    else if (b > 0) snprintf(out, sizeof out, "%.0f KB", b / 1024.0);
    return strdup(out);
}

/* CUSA12345, PLJM00123... anywhere in the link */
static bool tid_from_url(const char* url, char out[10]) {
    for (const char* p = url; p[0]; p++) {
        int k = 0;
        while (k < 4 && p[k] >= 'A' && p[k] <= 'Z') k++;
        if (k < 4) continue;
        while (k < 9 && p[k] >= '0' && p[k] <= '9') k++;
        if (k == 9 && !(p[9] >= '0' && p[9] <= '9') && (p == url || !(p[-1] >= 'A' && p[-1] <= 'Z'))) {
            memcpy(out, p, 9);
            out[9] = 0;
            return true;
        }
    }
    return false;
}

/* one "url": {fields} entry */
static bool add_json_entry(jr_t* j, char* url, int source, const char* category, int* dupes) {
    char *name = NULL, *version = NULL, *release = NULL, *size = NULL, *fw = NULL, *cover = NULL, *region = NULL, *tid = NULL;
    if (!j_eat(j, '{')) {
        j_skip(j);
        free(url);
        return false;
    }
    if (!j_eat(j, '}')) {
        do {
            char* k = j_string(j);
            if (!k || !j_eat(j, ':')) {
                free(k);
                j->err = true;
                break;
            }
            char* v = j_scalar(j);
            char** slot = !strcmp(k, "name") ? &name : !strcmp(k, "version") ? &version : !strcmp(k, "release") ? &release
                        : !strcmp(k, "size") ? &size : !strcmp(k, "min_fw") ? &fw : !strcmp(k, "cover_url") ? &cover
                        : !strcmp(k, "region") ? &region : (!strcmp(k, "title_id") || !strcmp(k, "titleid")) ? &tid : NULL;
            if (slot && !*slot) *slot = v;
            else free(v);
            free(k);
        } while (!j->err && j_eat(j, ','));
        if (!j->err && !j_eat(j, '}')) j->err = true;
    }
    bool ok = !j->err;
    char id[16];
    if (ok) {
        if (tid && strlen(tid) == 9) snprintf(id, sizeof id, "%s", tid);
        else if (!tid_from_url(url, id)) {
            uint32_t h = 2166136261u; /* FNV-1a of the link */
            for (const char* p = url; *p; p++) h = (h ^ (unsigned char)*p) * 16777619u;
            snprintf(id, sizeof id, "J%08X", h);
        }
        if (have_tid(id)) ++*dupes, ok = false;
    }
    app_t* a = ok ? next_slot() : NULL;
    if (a) {
        a->tid = strdup(id);
        a->source = source;
        if (!name || !name[0]) {
            /* no name: the pkg's file name */
            free(name);
            const char* b = strrchr(url, '/');
            name = strdup(b ? b + 1 : url);
            char* q = strchr(name, '?');
            if (q) *q = 0;
            /* undo %20-style escapes, and read underscores as spaces */
            char* o = name;
            for (char* p = name; *p; p++) {
                if (p[0] == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
                    char hex[3] = {p[1], p[2], 0};
                    *o++ = (char)strtol(hex, NULL, 16);
                    p += 2;
                } else *o++ = *p == '_' ? ' ' : *p;
            }
            *o = 0;
            char* dot = strrchr(name, '.');
            if (dot && !strcasecmp(dot, ".pkg")) *dot = 0;
        }
        a->name = name, name = NULL;
        a->author = strdup("");
        char desc[96] = "";
        if (region && region[0]) snprintf(desc, sizeof desc, "Region: %s", region);
        a->desc = strdup(desc);
        a->category = classify(category);
        char label[48];
        snprintf(label, sizeof label, "%s", nice_category(category, a->category));
        label[0] = (char)toupper((unsigned char)label[0]);
        a->category_label = strdup(label);
        a->image_url = or_empty(cover), cover = NULL;
        a->package_url = url, url = NULL; /* a direct link */
        a->cover_path = strdup("");
        a->version = or_empty(version), version = NULL;
        a->size = bytes_text(size);
        a->fw = or_empty(fw), fw = NULL;
        a->updated = or_empty(release), release = NULL;
        a->ps5_version = strdup(""), a->ps5_size = strdup(""), a->ps5_fw = strdup("");
        a->downloads = -1;
        a->has_ps4 = true; /* fake pkgs are PS4 packages */
        derive_cover_fallback(a);
        snprintf(a->search_hay, sizeof a->search_hay, "%s %s %s %s", a->name, a->tid, region ? region : "", a->category_label);
        lower_ascii(a->search_hay);
        catalog.count++;
    }
    free(url), free(name), free(version), free(release), free(size), free(fw), free(cover), free(region), free(tid);
    return a != NULL;
}

int catalog_add_json(const char* path, int source, const char* category) {
    FILE* f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char* buf = n > 0 && n < (64l << 20) ? malloc((size_t)n) : NULL;
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(buf);
        return -1;
    }
    fclose(f);
    jr_t j = {buf, buf + n, 0, false};
    if (n >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF) j.p += 3; /* BOM */
    int before = catalog.count, dupes = 0;
    bool any_data = false;
    if (!j_eat(&j, '{')) j.err = true; /* not a JSON object at all (an HTML error page, say) */
    else if (!j_eat(&j, '}')) {
        do {
            char* k = j_string(&j);
            if (!k || !j_eat(&j, ':')) {
                free(k);
                j.err = true;
                break;
            }
            if (!strcmp(k, "DATA")) {
                /* the entries */
                any_data = true;
                free(k);
                if (!j_eat(&j, '{')) {
                    j.err = true;
                    break;
                }
                if (j_eat(&j, '}')) continue;
                do {
                    char* url = j_string(&j);
                    if (!url || !j_eat(&j, ':')) {
                        free(url);
                        j.err = true;
                        break;
                    }
                    add_json_entry(&j, url, source, category, &dupes);
                } while (!j.err && j_eat(&j, ','));
                if (!j.err && !j_eat(&j, '}')) j.err = true;
            } else if (!strncmp(k, "http", 4)) {
                /* tolerated: entries at the top level without the DATA wrapper */
                any_data = true;
                add_json_entry(&j, k, source, category, &dupes);
            } else {
                free(k);
                j_skip(&j);
            }
        } while (!j.err && j_eat(&j, ','));
        if (!j.err && !j_eat(&j, '}')) j.err = true;
    }
    long at = (long)(j.p - buf);
    free(buf);
    int added = catalog.count - before;
    if (j.err) log_warn("[catalog] %s: JSON syntax error near byte %ld (kept %d apps)", path, at, added);
    if (!any_data && !added) return j.err ? -1 : 0;
    if (dupes) log_info("[catalog] %d apps from %s (%d already listed by an earlier source)", added, path, dupes);
    else log_info("[catalog] %d apps from %s", added, path);
    return j.err && !added ? -1 : added;
}

void catalog_free(void) {
    for (int i = 0; i < catalog.count; i++) {
        app_t* a = &catalog.apps[i];
        char** f[] = {&a->tid,     &a->name,       &a->author,      &a->desc, &a->category_label, &a->image_url,
                      &a->package_url, &a->cover_path, &a->version, &a->size, &a->fw,  &a->updated,
                      &a->ps5_version, &a->ps5_size, &a->ps5_fw};
        for (size_t k = 0; k < sizeof f / sizeof f[0]; k++) free(*f[k]);
    }
    free(catalog.apps);
    catalog.apps = NULL;
    catalog.count = 0;
}

int catalog_search(const char* query, int* out, int max) {
    char q[128];
    int n = 0;
    snprintf(q, sizeof q, "%s", query ? query : "");
    lower_ascii(q);
    /* every space-separated term must match */
    char* terms[8];
    int nt = 0;
    for (char* t = strtok(q, " "); t && nt < 8; t = strtok(NULL, " ")) terms[nt++] = t;
    for (int i = 0; i < catalog.count && n < max; i++) {
        bool ok = true;
        for (int t = 0; t < nt && ok; t++) ok = strstr(catalog.apps[i].search_hay, terms[t]) != NULL;
        if (ok) out[n++] = i;
    }
    return n;
}

void format_count(long long n, char* out, int size) {
    if (n < 0) snprintf(out, size, "\xE2\x80\x93");
    else if (n >= 1000000) snprintf(out, size, n >= 10000000 ? "%.0fM" : "%.1fM", n / 1e6);
    else if (n >= 1000) snprintf(out, size, n >= 10000 ? "%.0fK" : "%.1fK", n / 1e3);
    else snprintf(out, size, "%lld", n);
    /* "1.0M" -> "1M" like Intl compact */
    char* dot = strstr(out, ".0");
    if (dot && (dot[2] == 'M' || dot[2] == 'K')) memmove(dot, dot + 2, strlen(dot + 2) + 1);
}
