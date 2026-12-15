/* Regression test for the 2026-12-12 crash: drawing that ends just off the screen must never mark a row's
   dirty range (the part ghostgates.c copies to the display) outside the screen. Includes the drawing code itself.
   Build for the goggles and run there (no display use):
     clang (NDK, aarch64-linux-android28) -O2 -std=c11 -D_GNU_SOURCE -I..\src -o dirty_test dirty_test.c -lm */
#include "ghostgates_core.c"

static uint32_t buf[W * H];
static int check(const char *what) {
    draw_all();
    for (int y = 0; y < H; y++)
        if (g_dx0[y] <= g_dx1[y] && (g_dx0[y] < 0 || g_dx1[y] > W - 1)) {
            printf("FAIL %s: row %d range %d..%d is off the screen\n", what, y, g_dx0[y], g_dx1[y]);
            return 1;
        }
    return 0;
}
static void reset(void) { g_px = buf; g_nops = g_nedges = g_nchars = 0; for (int y = 0; y < H; y++) g_dx0[y] = W, g_dx1[y] = -1; }

int main(void) {
    int fails = 0;
    reset(); linef(-20, 2, -4, 2, 6, 0xFFFFFFFFu);          fails += check("line left of the screen");
    reset(); linef(W + 4, 2, W + 20, 2, 6, 0xFFFFFFFFu);     fails += check("line right of the screen");
    reset(); linef(-30, -5, -6, H + 5, 8, 0xFFFFFFFFu);      fails += check("tall line left of the screen");
    reset(); panel(-60, 10, -8, 60, 6, 0, 0xFFFFFFFFu);      fails += check("box left of the screen");
    reset(); panel(W + 8, 10, W + 60, 60, 6, 0, 0xFFFFFFFFu); fails += check("box right of the screen");
    unsigned s = 12345; /* random lines and boxes in a band round the screen */
    for (int i = 0; i < 20000 && fails < 5; i++) {
        float v[5];
        for (int k = 0; k < 5; k++) { s = s * 1103515245u + 12345u; v[k] = (s >> 8) / 16777216.0f; }
        reset();
        if (i & 1) linef(v[0] * (W + 400) - 200, v[1] * (H + 400) - 200, v[2] * (W + 400) - 200, v[3] * (H + 400) - 200, 1 + v[4] * 12, 0xFFFFFFFFu);
        else { int x0 = (int)(v[0] * (W + 400)) - 200, y0 = (int)(v[1] * (H + 400)) - 200;
               panel(x0, y0, x0 + 4 + (int)(v[2] * 300), y0 + 4 + (int)(v[3] * 300), 2 + v[4] * 10, 0, 0xFFFFFFFFu); }
        fails += check(i & 1 ? "random line" : "random box");
    }
    printf("%s\n", fails ? "dirty_test: FAILED" : "dirty_test: all ranges stayed on the screen");
    return fails != 0;
}
