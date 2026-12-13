/*
 * thread_test: the drawing threads (core_threads). Flies over a course of eight coloured gates and rings with the
 * HUD and, now and then, the menu up, with 1 to 4 threads, and draws every frame again on one: the pictures must
 * be the same to the bit. Prints what a frame costs, in time and in work (CPU ms over all threads).
 * Includes the core's source. Build with the NDK like pin_test.c, run on an arm64 Android device.
 */
#include "../src/ghostgates_core.c"
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static double cpu(void) {
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
    return u.ru_utime.tv_sec + u.ru_utime.tv_usec / 1e6 + u.ru_stime.tv_sec + u.ru_stime.tv_usec / 1e6;
}
static uint64_t hash(const uint32_t *p) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < (size_t)W * H; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

int main(void) {
    enum { N = 300 };
    uint32_t *px = malloc((size_t)W * H * 4);
    core_init("thread_course.txt", 0, 1, 814, 0.08);
    g_ng = 0;
    core_set_origin(0, 0);
    static const uint32_t COL[8] = {0x00FF40, 0x20D0FF, 0xFF8C1A, 0xFF4FD0, 0xFFE820, 0xFF4040, 0xA070FF, 0x5090FF};
    for (int i = 0; i < 8; i++) {
        core_add_gate_ned(12 + 13.f * i, 7 * sinf(i * 1.1f) + 0.5f * i, 10 + (i % 3) * 1.5f, 20 * cosf(i * 1.1f), 4);
        g_gates[i].rgb = COL[i], g_gates[i].ring = i % 3 == 2;
    }
    printf("%ld CPU cores\n", sysconf(_SC_NPROCESSORS_ONLN));
    int bad = 0;
    for (int n = 1; n <= 4; n++) {
        core_threads(n);
        core_pose_reset();
        race_reset(0);
        g_menu = 0, g_drawn_ok = 0, g_pos_ok = 0;
        double wall = 0, work = 0, worst = 0;
        for (int f = 0; f < N; f++) {
            double t = 10 + f * 0.0103 + (n - 1) * 1000.0;
            if (f % 10 == 0) {
                float y = 0.25f * sinf(f * 0.02f), q[4] = {cosf(y / 2), 0, 0, sinf(y / 2)};
                int16_t v[7] = {100, 50, 0, 0, 0, 0, (int16_t)lrintf(y * 1800 / (float)M_PI)};
                core_gimbal(t, -1, q);
                core_fc(t, -1, (-8 + f * 0.0515) / EARTH_R, 1e-8, v);
            }
            if (f == 200) g_menu = 1, g_menu_t = t;
            double a = now(), c = cpu();
            core_frame(t, px);
            double w = now() - a;
            wall += w, work += cpu() - c;
            if (f && w > worst) worst = w;
            uint64_t h = hash(px);
            for (int y = 0; y < H; y += STRIP) draw_strip(y, y + STRIP); /* the same frame again, on this thread alone */
            if (h != hash(px) && bad++ < 5) printf("FAIL frame %d differs with %d threads\n", f, n);
        }
        printf("%d thread%s: %.2f ms a frame (worst %.2f), %.2f ms of work\n", n, n > 1 ? "s" : " ", wall * 1000 / N, worst * 1000, work * 1000 / N);
    }
    printf("thread_test: %s\n", bad ? "FAILED" : "the same picture from 1 to 4 threads");
    return bad != 0;
}
