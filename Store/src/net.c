#include "net.h"
#include <arpa/inet.h>
#include <curl/curl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "log.h"

void net_init(void) {
    curl_global_init(CURL_GLOBAL_ALL);
}

/* ------------------------------------------------------------------ DNS
 * The console's curl is built with its threaded resolver (and HAVE_GETADDRINFO_THREADSAFE forced on), so every
 * transfer starts a resolver thread with the small default stack, and parallel cover downloads resolve at the
 * same moment. That crashed the console. Hosts are resolved here instead, one at a time on the caller's
 * (large-stack) thread, cached for the session, and handed to curl with CURLOPT_RESOLVE so it never resolves. */

static pthread_mutex_t dns_mu = PTHREAD_MUTEX_INITIALIZER;
static struct {
    char host[256], ip[64];
} dns_cache[16];
static int dns_n;

static bool url_host_port(const char* url, char* host, size_t hn, int* port) {
    const char* p = strstr(url, "://");
    if (!p) return false;
    int def = strncmp(url, "https", 5) == 0 ? 443 : 80;
    p += 3;
    size_t n = strcspn(p, ":/?#");
    if (!n || n >= hn) return false;
    memcpy(host, p, n);
    host[n] = 0;
    *port = p[n] == ':' ? atoi(p + n + 1) : def;
    return *port > 0;
}

static bool resolve(const char* host, char* ip, size_t n) {
    bool ok = false;
    pthread_mutex_lock(&dns_mu);
    for (int i = 0; i < dns_n && !ok; i++)
        if (!strcmp(dns_cache[i].host, host)) ok = snprintf(ip, n, "%s", dns_cache[i].ip) > 0;
    if (!ok) {
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_INET; /* curl here has no IPv6 */
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host, NULL, &hints, &res) == 0 && res) {
            ok = inet_ntop(AF_INET, &((struct sockaddr_in*)res->ai_addr)->sin_addr, ip, (socklen_t)n) != NULL;
            freeaddrinfo(res);
        }
        if (ok && dns_n < (int)(sizeof dns_cache / sizeof dns_cache[0])) {
            snprintf(dns_cache[dns_n].host, sizeof dns_cache[0].host, "%s", host);
            snprintf(dns_cache[dns_n].ip, sizeof dns_cache[0].ip, "%s", ip);
            dns_n++;
            log_info("[net] %s -> %s", host, ip);
        } else if (!ok) log_warn("[net] cannot resolve %s", host);
    }
    pthread_mutex_unlock(&dns_mu);
    return ok;
}

/* the CURLOPT_RESOLVE list for url's host (NULL when it cannot be resolved; curl then fails or resolves itself) */
static struct curl_slist* pin_host(CURL* c, const char* url) {
    char host[256], ip[64], entry[400];
    int port;
    if (!url_host_port(url, host, sizeof host, &port) || !resolve(host, ip, sizeof ip)) return NULL;
    snprintf(entry, sizeof entry, "%s:%d:%s", host, port, ip);
    struct curl_slist* l = curl_slist_append(NULL, entry);
    if (l) curl_easy_setopt(c, CURLOPT_RESOLVE, l);
    return l;
}

static CURL* make(const char* url, struct curl_slist** pinned) {
    CURL* c = curl_easy_init();
    *pinned = NULL;
    if (!c) return NULL;
    *pinned = pin_host(c, url);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_USERAGENT, plat_user_agent());
    /* the console has no CA bundle; same as every earlier Store build */
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    /* give up on a stalled transfer (under 1 KB/s for 30 s) */
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    return c;
}

typedef struct {
    progress_fn cb;
    void* user;
    volatile int* cancel;
} prog_t;

static int xferinfo(void* p, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow) {
    (void)ultotal, (void)ulnow;
    prog_t* pr = p;
    if (pr->cancel && *pr->cancel) return 1;
    if (pr->cb) pr->cb(pr->user, (uint64_t)dlnow, (uint64_t)dltotal);
    return 0;
}

int net_get_file(const char* url, const char* dst, progress_fn cb, void* user, volatile int* cancel) {
    char part[1024];
    snprintf(part, sizeof part, "%s.part", dst);
    FILE* fp = fopen(part, "wb");
    if (!fp) {
        log_error("[net] cannot write %s", part);
        return -1000;
    }
    struct curl_slist* pinned;
    CURL* c = make(url, &pinned);
    if (!c) {
        fclose(fp);
        return -1001;
    }
    prog_t pr = {cb, user, cancel};
    curl_easy_setopt(c, CURLOPT_WRITEDATA, fp);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, xferinfo);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &pr);
    curl_easy_setopt(c, CURLOPT_BUFFERSIZE, 256L * 1024L);
    CURLcode res = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    curl_slist_free_all(pinned);
    fclose(fp);
    if (res != CURLE_OK || code < 200 || code > 299) {
        unlink(part);
        log_warn("[net] GET %s -> curl %d, http %ld", url, (int)res, code);
        return res != CURLE_OK ? -(int)res : (int)code;
    }
    unlink(dst);
    if (rename(part, dst) != 0) {
        unlink(part);
        return -1002;
    }
    return 0;
}

typedef struct {
    char* buf;
    size_t n, max;
} membuf_t;

static size_t mem_write(void* ptr, size_t sz, size_t nm, void* ud) {
    membuf_t* m = ud;
    size_t add = sz * nm;
    if (m->n + add > m->max) return 0;
    char* nb = realloc(m->buf, m->n + add + 1);
    if (!nb) return 0;
    m->buf = nb;
    memcpy(m->buf + m->n, ptr, add);
    m->n += add;
    m->buf[m->n] = 0;
    return add;
}

char* net_get_text(const char* url, size_t max_bytes) {
    struct curl_slist* pinned;
    CURL* c = make(url, &pinned);
    if (!c) return NULL;
    membuf_t m = {NULL, 0, max_bytes};
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, mem_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &m);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
    CURLcode res = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    curl_slist_free_all(pinned);
    if (res != CURLE_OK || code < 200 || code > 299) {
        free(m.buf);
        return NULL;
    }
    if (!m.buf) m.buf = calloc(1, 1);
    return m.buf;
}
