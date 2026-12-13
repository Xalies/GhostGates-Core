/*
 * ghostgates_probe: spike for AR mode. Draws on graphics plane 6 (gfx1, between the live video on
 * plane 4 and DJI's UI on plane 5) WITHOUT stopping DJI's UI, then lets go.
 *
 *   ghostgates_probe [seconds] [order]
 *
 * Safety: never touches display port 7 (DJI's own picture runs on it) and never stops a
 * DJI service. On exit it pushes one fully transparent frame and releases the plane.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "g3hal.h"  /* copy of g3view/src/g3hal.h */

#define W 1920
#define H 1080
#define NBUF 3

static volatile sig_atomic_t g_stop;
static void on_signal(int s) { (void)s; g_stop = 1; }

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static duss_hal_device_desc_t g_devs[] = {
    {"/dev/dji_display", duss_hal_attach_disp, duss_hal_detach_disp, 0},
    {"/dev/ion", duss_hal_attach_ion_mem, duss_hal_detach_ion_mem, 0},
    {0, 0, 0, 0},
};

/* BGRA in memory -> 0xAARRGGBB as a u32 on little endian. */
static void rect(uint32_t *p, int x0, int y0, int x1, int y1, int t, uint32_t c) {
    for (int y = y0; y < y1; y++) {
        if (y < 0 || y >= H) continue;
        for (int x = x0; x < x1; x++) {
            if (x < 0 || x >= W) continue;
            if (y < y0 + t || y >= y1 - t || x < x0 + t || x >= x1 - t) p[y * W + x] = c;
        }
    }
}

int main(int argc, char **argv) {
    double secs = argc > 1 ? atof(argv[1]) : 15;
    int order = argc > 2 ? atoi(argv[2]) : 1;
    setvbuf(stdout, 0, _IONBF, 0);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);

    duss_hal_obj_handle_t dev = 0;
    duss_disp_instance_handle_t *inst = 0;
    uint64_t unknown = 0;
    int8_t plane = 6;
    duss_result_t r;

    printf("init...\n");
    if ((r = duss_hal_initialize(g_devs))) { printf("FAIL initialize %d\n", r); return 1; }
    printf("init ok, device_open...\n");
    if ((r = duss_hal_device_open("/dev/dji_display", &unknown, &dev))) { printf("FAIL device_open %d\n", r); return 1; }
    printf("device ok, display_open...\n");
    if ((r = duss_hal_display_open(dev, &inst, 0))) { printf("FAIL display_open %d\n", r); return 1; }
    printf("display ok, aquire...\n");
    r = duss_hal_display_aquire_plane(inst, 6, &plane);
    printf("aquire_plane(type 6, want 6) = %d, got plane %d\n", r, plane);
    if (r) { duss_hal_device_close(dev); return 2; }
    if (plane != 6) { printf("got a different plane, releasing and stopping\n"); goto out; }

    duss_disp_plane_blending_t b;
    memset(&b, 0, sizeof(b));
    b.is_enable = 1;
    b.glb_alpha_en = 0; /* per-pixel alpha */
    b.glb_alpha_val = 255;
    b.order = (int8_t)order;
    r = duss_hal_display_plane_blending_set(inst, plane, &b);
    printf("blending_set(order %d, pixel alpha) = %d\n", order, r);

    if ((r = fb_mem_init())) { printf("FAIL fb_mem_init %d\n", r); goto out; }
    void *fb[NBUF];
    uint32_t *px[NBUF];
    for (int i = 0; i < NBUF; i++) {
        fb[i] = calloc(1, G3_FB_STRUCT_SIZE);
        px[i] = fb_mem_alloc_with_info(0, W, H, G3_PIXFMT_BGRA, 0x100, 1, 0, fb[i]);
        if (!px[i]) { printf("FAIL fb alloc %d\n", i); goto out; }
        memset(px[i], 0, W * H * 4);
    }

    double t0 = now_s(), last = t0;
    int cur = 0, frames = 0, n = 0, errs = 0;
    while (!g_stop && now_s() - t0 < secs) {
        uint32_t *p = px[cur];
        memset(p, 0, W * H * 4);
        /* a "gate": green square outline, drifting left-right so motion is obvious */
        int cx = W / 2 + (int)(300 * __builtin_sin(n * 0.03));
        rect(p, cx - 200, 340, cx + 200, 740, 14, 0xFF00FF40u);
        /* half-transparent label bar to check per-pixel alpha */
        rect(p, 60, 60, 560, 130, 35, 0x80FF8000u);
        duss_hal_mem_sync(G3_FB_MEM_HANDLE(fb[cur]), 0);
        r = duss_hal_display_push_frame(inst, plane, fb[cur]);
        if (r && errs++ < 5) printf("push_frame = %d\n", r);
        cur = (cur + 1) % NBUF;
        frames++, n++;
        double t = now_s();
        if (t - last >= 1.0) { printf("probe: %.1f fps\n", frames / (t - last)); frames = 0; last = t; }
        usleep(8000);
    }
    /* leave nothing on screen */
    memset(px[cur], 0, W * H * 4);
    duss_hal_mem_sync(G3_FB_MEM_HANDLE(fb[cur]), 0);
    duss_hal_display_push_frame(inst, plane, fb[cur]);
    usleep(100000);
out:
    duss_hal_display_release_plane(inst, plane);
    /* real signature (msp-osd): duss_hal_display_close(dev, &inst); g3hal.h's one-arg form crashes */
    ((duss_result_t(*)(duss_hal_obj_handle_t, duss_disp_instance_handle_t **))duss_hal_display_close)(dev, &inst);
    duss_hal_device_close(dev);
    printf("released plane %d, done\n", plane);
    return 0;
}
