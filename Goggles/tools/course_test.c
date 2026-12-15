/* course_test: is there always a gate to see when the pilot expects one? Gates wait for a course or mode choice,
 * and a dropped gate is in view. It includes the core, like update_test (built and run the same way):
 *   aarch64-linux-android28-clang -O2 -std=c11 -D_GNU_SOURCE -I../src -o course_test course_test.c -lm
 */
#include "../src/ghostgates_core.c"

static double T;
static int fails, nlib = 1;
static uint32_t *px;
#define CHECK(c, what) do { int ok_ = (c); printf("  %s %s\n", ok_ ? "ok  " : "FAIL", what); fails += !ok_; } while (0)
static int lib(char nm[][CORE_COURSE_NAME], char pt[][CORE_COURSE_PATH], int max) {
    (void)max;
    strcpy(nm[0], "Oval"), strcpy(pt[0], "./oval.txt");
    if (nlib > 1) strcpy(nm[1], "Park"), strcpy(pt[1], "./park2.txt");
    return nlib;
}
static void write_file(const char *path, const char *s) { FILE *f = fopen(path, "w"); fputs(s, f); fclose(f); }
#define LA (-0.5)
#define LO (2.5)
static void fly(double s, float h) {
    for (int i = 0; i < s * 50; i++) {
        T += 0.02;
        if (i % 5 == 0) {
            float q[4] = {1, 0, 0, 0};
            int16_t v[7] = {(int16_t)(h * 10), 0, 0, 0, 0, 0, 0};
            core_gimbal(T, -1, q);
            core_fc(T, -1, LA, LO, v);
        }
        core_frame(T, px);
    }
}
static void key(int k) { fly(0.3, 0), core_key(T, k, 1), fly(0.1, 0), core_key(T, k, 0); }
static void open_menu(void) { key(K_BACK), key(K_BACK); }
static int mock_pip(int set) { static int mode; if (set >= 0) mode = set; return mode; }
static void restart(void) { g_menu = 0, g_mode = MODE_FREE, g_run = RUN_IDLE; core_init("./course.txt", 0, 1, 814, 0.08); core_cmd(T, "refresh"); }
static void wipe(void) { remove("./course.txt"), remove("./course.txt.best"), remove("./course.txt.chal"); }

#define OVAL "# name: Oval\n# gps: -28.6478898 143.2394488\nN 20 0 10 0 4\nN 40 25 10 90 4\nN 20 50 10 180 4\n"
#define PARK "# name: Park\nN 15 0 10 0 4\nN 40 25 10 90 4\n"

int main(void) {
    setvbuf(stdout, 0, _IONBF, 0);
    px = malloc((size_t)W * H * 4);
    core_courses = lib;
    write_file("./oval.txt", OVAL), write_file("./park2.txt", PARK);

    puts("new goggles, one course sent");
    wipe(), restart();
    CHECK(!g_ng && !g_course_name[0], "startup and sync leave the only GPS course unloaded");
    core_set_origin(LA, LO), fly(2, 0);
    CHECK(!g_ng, "a GPS fix does not select a course");
    core_cmd(T, "mode free");
    CHECK(g_ng == 3 && !strcmp(g_course_name, "Oval"), "selecting Free Fly lays out the only GPS course");
    core_cmd(T, "clear"), restart(), core_cmd(T, "mode free");
    CHECK(g_ng == 0, "once cleared it stays cleared");
    wipe(), nlib = 2, restart(), core_cmd(T, "mode free");
    CHECK(g_ng == 0, "with two to choose from none is laid out");
    nlib = 1;

    puts("the flight of 2026-12-13: the COURSE row looked at, but not pressed");
    core_cmd(T, "clear"), fly(1, 0);
    open_menu(), key(K_RIGHT), key(K_DOWN), key(K_UP), key(K_ENTER);
    CHECK(g_mode == MODE_TRAIN && !g_menu && g_ng == 3, "picking TRAINING lays out its GPS course and closes the menu");
    CHECK(g_run == RUN_IDLE && !race_live() && !menu_row(MI_ACTION), "the mode choice leaves Training idle with no Start Run row");
    key(K_ENTER);
    CHECK(g_run == RUN_GO && race_live(), "a separate goggles 5D press starts Training");
    core_cmd(T, "clear"), core_cmd(T, "mode train"), core_cmd(T, "start");
    CHECK(g_run == RUN_IDLE, "training without a gate does not start");
    key(K_ENTER);
    CHECK(g_run == RUN_GO && g_ng == 3, "5D uses the course library if Training has no gates");
    open_menu();
    CHECK(g_menu_sel == MI_ACTION && menu_row(MI_ACTION), "the menu offers Stop Run while Training is active");
    key(K_ENTER);
    CHECK(g_run == RUN_IDLE && !race_live(), "Stop Run stops recording Training laps");

    puts("a course without GPS, laid out from where the drone stands");
    nlib = 2, core_cmd(T, "mode free"), core_cmd(T, "clear");
    open_menu(), key(K_DOWN), key(K_RIGHT), key(K_UP), key(K_RIGHT), key(K_RIGHT), key(K_ENTER);
    CHECK(g_mode == MODE_RACE && g_run == RUN_IDLE && g_ng == 0, "picking Race waits before placing the local course or starting");
    open_menu(), key(K_DOWN), key(K_DOWN), key(K_LEFT), key(K_BACK);
    key(K_ENTER);
    CHECK(g_run == RUN_COUNT && g_ng == 2 && !strcmp(g_course_name, "Park"), "5D places the confirmed local course and starts after discarding later menu edits");
    restart(), open_menu();
    CHECK(g_lib_sel == 1 && !g_ng && !g_course_name[0], "menu points to the saved course without activating it");
    key(K_BACK);

    puts("gates already out");
    core_cmd(T, "abort"), core_cmd(T, "mode free");
    core_cmd(T, "clear"), core_cmd(T, "drop 12"), core_cmd(T, "mode train");
    key(K_ENTER);
    CHECK(g_run == RUN_GO && g_ng == 1, "the pilot's own gate is not replaced");
    open_menu(), key(K_UP), key(K_RIGHT), key(K_DOWN), key(K_BACK);
    CHECK(g_ng == 1, "back changes nothing");

    puts("a gate dropped from the menu, standing on the ground");
    core_cmd(T, "abort"), core_cmd(T, "mode free"), core_cmd(T, "clear");
    open_menu(), key(K_DOWN), key(K_DOWN), key(K_ENTER), fly(0.2, 0);
    float c[3], u, v;
    CHECK(g_ng == 1, "there is one");
    gate_c(0, c);
    float p[3] = {c[0] - g_pos[0], c[1] - g_pos[1], c[2] - g_pos[2]};
    CHECK(projectf(p, &u, &v) && u > 0 && u < W && v > 0 && v < H, "and it is in view");
    printf("  %.0f m ahead, at %.0f %.0f of %d x %d\n", hypotf(p[0], p[1]), u, v, W, H);

    puts("gates far away, seen from the ground (a course 500 m off showed nothing, 2026-12-13)");
    static const float FAR_M[] = {50, 99, 101, 130, 250, 399, 401, 470};
    for (int i = 0; i < (int)(sizeof(FAR_M) / sizeof(*FAR_M)); i++) {
        core_cmd(T, "clear"), fly(3, 0); /* past the message */
        for (int k = 0; k < 3; k++) core_add_gate_ned(FAR_M[i] + 30 * k, 12.f * k * FAR_M[i] / 100, 10, 70.f * k, 4);
        fly(0.1, 0);
        float gp[3], wide = g_f * 4 / FAR_M[i] * 0.3f;
        gate_c(0, gp);
        for (int j = 0; j < 3; j++) gp[j] -= g_pos[j];
        projectf(gp, &u, &v);
        int n = 0, x0 = W, x1 = 0, half = 10 + (int)(g_f * 2.5f / FAR_M[i]); /* the first gate's own green, round where it is */
        half = half < 24 ? 24 : half;
        for (int y = (int)v - half; y <= (int)v + half; y++)
            for (int x = (int)u - half; x <= (int)u + half; x++) {
                uint32_t q = y >= 0 && y < H && x >= 0 && x < W ? px[y * W + x] : 0;
                if (q >> 24 > 150 && ((q >> 8) & 255) > 150) n++, x0 = x < x0 ? x : x0, x1 = x > x1 ? x : x1;
            }
        char what[80];
        snprintf(what, sizeof(what), "%4.0f m: %d bright px, %d wide", FAR_M[i], n, x1 - x0 + 1);
        CHECK(n > 60 && x1 - x0 + 1 >= (wide > 24 ? wide : 24), what);
    }

    puts("past 500 m: one marker for the whole course, no gates");
    core_cmd(T, "clear"), fly(3, 0);
    for (int k = 0; k < 3; k++) core_add_gate_ned(600 + 30 * k, 40.f * k, 10, 0, 4);
    static const struct { float back; int far; } AT[] = {{0, 1}, {101, 1}, {119, 1}, {121, 0}, {101, 0}, {99, 1}, {3000 * -1, 1}};
    for (int i = 0; i < (int)(sizeof(AT) / sizeof(*AT)); i++) { /* metres flown towards it */
        g_pos[0] = AT[i].back, g_pos[1] = 0, g_pos[2] = -10;
        int far = draw_far_course();
        char what[80];
        snprintf(what, sizeof(what), "%4.0f m: %s", 600 - AT[i].back, far ? "marker" : "gates");
        CHECK(far == AT[i].far, what);
    }

    if (!g_naddon) {
        puts("the single-click start and DJI double-click passthrough in Core");
        core_pip = mock_pip;
        core_cmd(T, "mode rings"), key(K_DIAL);
        CHECK(!core_dial_wanted() && g_run == RUN_IDLE, "a single dial tap leaves DJI the double-click window");
        fly(0.7, 0);
        CHECK(g_run == RUN_COUNT, "a single tap starts when that window ends");
        core_cmd(T, "abort"), key(K_DIAL), key(K_DIAL), core_passthrough(T, "test double tap"), fly(0.7, 0);
        CHECK(g_run == RUN_IDLE && mock_pip(-1) == 2, "a double tap opens passthrough and leaves the mode idle");
    }

    printf("course_test: %s (%d failed)\n", fails ? "FAILED" : "all passed", fails);
    return fails != 0;
}
