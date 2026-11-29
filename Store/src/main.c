#include <stdio.h>
#include "app.h"
#include "gfx.h"
#include "log.h"
#include "net.h"
#include "plat.h"

int main(int argc, char** argv) {
    if (!plat_init(argc, argv)) plat_fatal("Platform init failed");
    net_init();
    char fonts[600];
    snprintf(fonts, sizeof fonts, "%s/fonts", plat_asset_dir());
    log_info("[main] gfx_init (fonts in %s)", fonts);
    if (!gfx_init(fonts)) plat_fatal("Renderer init failed (fonts in %s?)", fonts);
    log_info("[main] app_init");
    app_init();
    log_info("[main] entering the frame loop");
    double last = plat_now();
    /* frame timing, logged every 5 s: build = CPU time to build and submit a frame, swap = waiting on
       the GPU / vsync. Slow + high build means CPU-bound; slow + high swap means GPU-bound. */
    double stat_t0 = last, build_sum = 0, swap_sum = 0, worst = 0;
    int frames = 0;
    while (plat_running()) {
        pad_state_t pad;
        plat_poll(&pad);
        double now = plat_now(), dt = now - last;
        last = now;
        int w, h;
        plat_begin_frame(&w, &h);
        gfx_begin(w, h);
        app_frame(&pad, now, dt);
        gfx_end();
        double t_swap = plat_now();
        plat_swap();
        double t_end = plat_now();
        build_sum += t_swap - now;
        swap_sum += t_end - t_swap;
        if (dt > worst) worst = dt;
        frames++;
        if (t_end - stat_t0 >= 5) {
            log_info("[perf] %.1f fps, build %.1f ms, swap %.1f ms, worst frame %.0f ms", frames / (t_end - stat_t0),
                     build_sum * 1000 / frames, swap_sum * 1000 / frames, worst * 1000);
            stat_t0 = t_end, build_sum = swap_sum = worst = 0, frames = 0;
        }
    }
    app_shutdown();
    plat_shutdown();
    plat_exit(0);
}
