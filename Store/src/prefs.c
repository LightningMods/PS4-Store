#include "prefs.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "log.h"
#include "plat.h"

prefs_t prefs;

static void prefs_path(char* out, size_t n) {
    snprintf(out, n, "%s/ui_prefs.txt", plat_data_dir());
}

void prefs_load(void) {
    char p[600], line[320];
    memset(&prefs, 0, sizeof prefs);
    prefs.music = true; /* on until someone turns it off */
    prefs_path(p, sizeof p);
    FILE* f = fopen(p, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "view=", 5)) prefs.grid = !strncmp(line + 5, "grid", 4);
        else if (!strncmp(line, "music=", 6)) prefs.music = line[6] == '1';
        else if (!strncmp(line, "source=", 7) && prefs.nsrc < MAX_SOURCES && line[7] && line[8] == ' ') {
            pref_source_t* s = &prefs.src[prefs.nsrc];
            snprintf(s->url, sizeof s->url, "%s", line + 9);
            s->on = line[7] == '1';
            if (!prefs_check_source(s->url)) prefs.nsrc++;
        }
    }
    fclose(f);
}

void prefs_save(void) {
    char p[600];
    prefs_path(p, sizeof p);
    FILE* f = fopen(p, "w");
    if (!f) {
        log_warn("[prefs] could not save %s", p);
        return;
    }
    fprintf(f, "view=%s\nmusic=%d\n", prefs.grid ? "grid" : "rail", prefs.music ? 1 : 0);
    for (int i = 0; i < prefs.nsrc; i++) fprintf(f, "source=%d %s\n", prefs.src[i].on ? 1 : 0, prefs.src[i].url);
    fclose(f);
}

const char* prefs_check_source(char* url) {
    /* trim */
    char* s = url;
    while (isspace((unsigned char)*s)) s++;
    memmove(url, s, strlen(s) + 1);
    size_t n = strlen(url);
    while (n && isspace((unsigned char)url[n - 1])) url[--n] = 0;
    if (!n) return "Type an address first";
    for (size_t i = 0; i < n; i++)
        if (isspace((unsigned char)url[i])) return "An address can't contain spaces";
    if (!strstr(url, "://")) {
        if (n + 8 >= 256) return "That address is too long";
        memmove(url + 8, url, n + 1);
        memcpy(url, "https://", 8);
        n += 8;
    }
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) return "Use an http:// or https:// address";
    /* a pasted link to the catalog itself means its folder */
    if (n > 9 && !strcmp(url + n - 9, "/store.db")) url[n -= 9] = 0;
    while (n && url[n - 1] == '/') url[--n] = 0;
    const char* host = strstr(url, "://") + 3;
    if (!strchr(host, '.') && strncmp(host, "localhost", 9)) return "That doesn't look like a web address";
    /* hosts the original Store refused as hostile */
    if (strstr(url, "ps4h3x") || strstr(url, "rooted.gq")) return "This host is blocked";
    return NULL;
}
