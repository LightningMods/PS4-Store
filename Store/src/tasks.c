#include "thread.h"
#include "tasks.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "catalog.h"
#include "log.h"
#include "net.h"
#include "plat.h"

#define MAX_PARALLEL 3

typedef struct {
    volatile tstate_t state;
    volatile float progress;
    volatile uint64_t done, total;
    volatile float speed;
    volatile int cancel;
    double finished_at;
    double last_t;
    uint64_t last_bytes;
    char error[96];
    int installed; /* -1 unknown, 0, 1 */
    pthread_t th;
    bool joinable;
} task_t;

static task_t* tasks;
static int ntasks;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;

void tasks_init(int n) {
    tasks = calloc(n, sizeof(task_t));
    ntasks = n;
    for (int i = 0; i < n; i++) tasks[i].installed = -1;
    mkdir(plat_temp_dir(), 0777);
}

static void on_dl(void* user, uint64_t done, uint64_t total) {
    task_t* t = user;
    double now = plat_now();
    t->done = done;
    t->total = total;
    t->progress = total ? (float)((double)done / total) : 0;
    if (t->last_t == 0) t->last_t = now, t->last_bytes = done;
    double dt = now - t->last_t;
    if (dt >= 0.5) {
        float inst = (float)((done - t->last_bytes) / dt);
        t->speed = t->speed ? t->speed * 0.7f + inst * 0.3f : inst;
        t->last_t = now;
        t->last_bytes = done;
    }
}

static void on_install(void* user, uint64_t done, uint64_t total) {
    task_t* t = user;
    t->progress = total ? (float)((double)done / total) : 0;
}

static void* job(void* arg) {
    int i = (int)(intptr_t)arg;
    task_t* t = &tasks[i];
    const app_t* a = &catalog.apps[i];
    char dst[700];
    snprintf(dst, sizeof dst, "%s/%s.pkg", plat_temp_dir(), a->tid);

    t->state = T_DOWNLOADING;
    t->last_t = 0;
    log_info("[task] %s: downloading %s", a->tid, a->package_url);
    int r;
#if !defined(__ORBIS__)
    /* the preview build fakes the transfer unless asked to really download */
    if (!getenv("STORE_REAL_DOWNLOADS")) {
        uint64_t total = 48ull << 20;
        for (uint64_t d = 0; d <= total && !t->cancel; d += total / 120) {
            on_dl(t, d, total);
            usleep(25000);
        }
        r = t->cancel ? -42 : 0;
        if (!r) {
            FILE* f = fopen(dst, "wb");
            if (f) fclose(f);
        }
    } else
#endif
        r = net_get_file(a->package_url, dst, on_dl, t, &t->cancel);

    if (t->cancel) {
        unlink(dst);
        t->state = T_CANCELLED;
        t->finished_at = plat_now();
        return NULL;
    }
    if (r != 0) {
        snprintf(t->error, sizeof t->error, r > 0 ? "Server answered HTTP %d" : "Network error (%d)", r > 0 ? r : -r);
        t->state = T_FAILED;
        t->finished_at = plat_now();
        return NULL;
    }

    t->state = T_INSTALLING;
    t->progress = 0;
    log_info("[task] %s: installing", a->tid);
    r = plat_install_pkg(dst, a->tid, a->name, on_install, t);
    if (r != 0) {
        const char* why = plat_error_text(r);
        if (why) snprintf(t->error, sizeof t->error, "%s", why);
        else snprintf(t->error, sizeof t->error, "Install failed (0x%08X)", (unsigned)r);
        t->state = T_FAILED;
    } else {
        t->installed = 1;
        t->progress = 1;
        t->state = T_DONE;
    }
    t->finished_at = plat_now();
    return NULL;
}

void tasks_start(int i) {
    if (i < 0 || i >= ntasks) return;
    task_t* t = &tasks[i];
    if (t->state == T_QUEUED || t->state == T_DOWNLOADING || t->state == T_INSTALLING) return;
    if (t->joinable) {
        pthread_join(t->th, NULL);
        t->joinable = false;
    }
    pthread_mutex_lock(&mu);
    t->cancel = 0;
    t->progress = 0;
    t->done = t->total = 0;
    t->speed = 0;
    t->error[0] = 0;
    t->state = T_QUEUED;
    pthread_mutex_unlock(&mu);
}

void tasks_cancel(int i) {
    if (i < 0 || i >= ntasks) return;
    task_t* t = &tasks[i];
    if (t->state == T_QUEUED) t->state = T_CANCELLED, t->finished_at = plat_now();
    else if (t->state == T_DOWNLOADING) t->cancel = 1;
}

task_view_t tasks_get(int i) {
    task_view_t v = {0};
    if (i < 0 || i >= ntasks) return v;
    task_t* t = &tasks[i];
    v.state = t->state;
    v.progress = t->progress;
    v.done = t->done;
    v.total = t->total;
    v.speed = t->speed;
    v.finished_at = t->finished_at;
    memcpy(v.error, t->error, sizeof v.error);
    return v;
}

int tasks_active(void) {
    int n = 0;
    for (int i = 0; i < ntasks; i++)
        if (tasks[i].state == T_DOWNLOADING || tasks[i].state == T_INSTALLING || tasks[i].state == T_QUEUED) n++;
    return n;
}

bool tasks_installed(int i) {
    if (i < 0 || i >= ntasks) return false;
    if (tasks[i].installed < 0) tasks[i].installed = plat_app_installed(catalog.apps[i].tid) ? 1 : 0;
    return tasks[i].installed == 1;
}

void tasks_update(double now) {
    (void)now;
    int running = 0;
    for (int i = 0; i < ntasks; i++)
        if (tasks[i].state == T_DOWNLOADING || tasks[i].state == T_INSTALLING) running++;
    for (int i = 0; i < ntasks && running < MAX_PARALLEL; i++) {
        task_t* t = &tasks[i];
        if (t->state != T_QUEUED) continue;
        t->state = T_DOWNLOADING;
        if (thread_start(&t->th, job, (void*)(intptr_t)i) == 0) {
            t->joinable = true;
            running++;
        } else {
            snprintf(t->error, sizeof t->error, "Could not start the download");
            t->state = T_FAILED;
            t->finished_at = now;
        }
    }
}

void tasks_shutdown(void) {
    for (int i = 0; i < ntasks; i++) tasks[i].cancel = 1;
    for (int i = 0; i < ntasks; i++)
        if (tasks[i].joinable && tasks[i].state != T_INSTALLING) pthread_join(tasks[i].th, NULL);
    free(tasks);
    tasks = NULL;
    ntasks = 0;
}
