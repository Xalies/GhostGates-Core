/* gate_test: gates seen from 20000 random places, many of them right at or inside a gate, must never draw
   outside the screen, nor draw anything that is not marked as changed (it would stay on the display).
   Includes the drawing code itself. Build like dirty_test.c, for the goggles or an arm64 Android phone:
     clang (NDK, aarch64-linux-android28) -O2 -std=c11 -D_GNU_SOURCE -I..\src -o gate_test gate_test.c -lm */
#include "ghostgates_core.c"

static float rnd(float a) { return (rand() / (float)RAND_MAX - 0.5f) * a; }

int main(void) {
    int pad = W * 8, outside = 0, unmarked = 0, range = 0;
    uint32_t *m = malloc((size_t)(W * H + 2 * pad) * 4), *px = m + pad;
    for (int i = 0; i < pad; i++) m[i] = px[W * H + i] = 0xDEADBEEFu;
    memset(px, 0, (size_t)W * H * 4);
    core_init("/nonexistent/course", 0, 1, 814, 0.08);
    core_set_origin(-0.57, 2.64);
    srand(7);
    for (int i = 0; i < 12; i++) {
        core_add_gate_ned(rnd(40), rnd(40), 12 + rnd(16), rnd(360), 5 + rnd(6));
        g_gates[i].ring = i & 1, g_gates[i].rgb = (uint32_t)rand() & 0xFFFFFFu;
    }
    g_px = px;
    font_init();
    for (int k = 0; k < 20000; k++) {
        for (int y = 0; y < H; y++) {
            if (g_dx0[y] <= g_dx1[y]) {
                if (g_dx0[y] < 0 || g_dx1[y] >= W) { range++; break; }
                memset(px + y * W + g_dx0[y], 0, (size_t)(g_dx1[y] - g_dx0[y] + 1) * 4);
            }
            g_dx0[y] = W, g_dx1[y] = -1;
        }
        if (k % 200 == 0)
            for (int i = 0; i < W * H; i++) if (px[i]) { unmarked++; break; }
        float q[4], l = 0, c[3];
        for (int j = 0; j < 4; j++) q[j] = rnd(1), l += q[j] * q[j];
        for (int j = 0; j < 4; j++) q[j] /= sqrtf(l);
        quat_mat(q, g_R);
        gate_c(rand() % 12, c);
        for (int j = 0; j < 3; j++) g_pos[j] = c[j] + rnd(k & 1 ? 3 : 30);
        g_next = rand() % 12;
        int nd;
        draw_gates(1, &nd);
    }
    for (int i = 0; i < pad; i++) if (m[i] != 0xDEADBEEFu || px[W * H + i] != 0xDEADBEEFu) { outside++; break; }
    int bad = outside + unmarked + range;
    printf("gate_test: %s (outside the screen %d, bad row range %d, drawn but not marked %d)\n", bad ? "FAILED" : "passed", outside, range, unmarked);
    return bad != 0;
}
