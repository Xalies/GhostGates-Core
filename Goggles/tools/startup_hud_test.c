/* An AR startup with a saved course and lap record must wait for an explicit choice to show race data.
   From Goggles: cc -std=c11 -D_GNU_SOURCE -O2 -Isrc tools/startup_hud_test.c -lm -pthread -o /tmp/startup_hud_test
   Run in a writable directory. No goggles or display needed. */
#include <unistd.h>
#include "../src/ghostgates_core.c"

static uint32_t pixels[W * H];
static int fails;
#define CHECK(c, what) do { if (!(c)) { fprintf(stderr, "FAIL: %s\n", what); fails++; } } while (0)

/* Inspect the text passed to the renderer during the last core_frame. */
static int shows(const char *prefix) {
    for (const char *s = g_chars; s < g_chars + g_nchars; s += strlen(s) + 1)
        if (!strncmp(s, prefix, strlen(prefix))) return 1;
    return 0;
}

/* The level camera keeps the gates clear of this point inside the footer panel. */
static int footer_visible(void) {
    return pixels[(HUD_FOOT_Y + 6) * W + W / 2] != 0;
}

static void frame(double t, double north) {
    const float q[4] = {1, 0, 0, 0};
    const int16_t v[7] = {100, 0, 0, 0, 0, 0, 0};
    core_gimbal(t, -1, q);
    core_fc(t, -1, -0.5 + north / EARTH_R, 2.5, v);
    core_frame(t, pixels);
}

static void press(double t, int key) {
    core_key(t, key, 1);
    core_key(t + 0.05, key, 0);
}

static int free_course_shown(void) {
    return shows("1  20 M") && shows("GATE 1/3") && shows("BEST ") && footer_visible();
}

/* The phone can distinguish the initial view from an explicit choice of Free Fly. */
static char status[sizeof(g_sb.s)];
static void capture(const char *path, const char *data, size_t n) {
    (void)path;
    if (n >= sizeof(status)) return;
    memcpy(status, data, n);
    status[n] = 0;
}

static void phone_status(double t) {
    g_status_path = "unused";
    core_write = capture;
    status[0] = 0;
    core_status(t);
}

static int free_status(double t, int instruments_only) {
    phone_status(t);
    if (!strstr(status, "\nM free ")) return 0;
    if (instruments_only)
        return strstr(status, "\nI 1\n") && !strstr(status, "\nG ") && !strstr(status, "\nK ");
    return !strstr(status, "\nI 1\n") && strstr(status, "\nG 1 ");
}

static char track[] = "startup-gps-XXXXXX";
static int library(char names[][CORE_COURSE_NAME], char paths[][CORE_COURSE_PATH], int max) {
    if (max < 1) return 0;
    strcpy(names[0], "Park");
    strcpy(paths[0], track);
    return 1;
}

int main(void) {
    char path[] = "startup-hud-XXXXXX", best[64], records[64];
    int fd = mkstemp(path);
    if (fd < 0) return 2;
    for (int i = 0; i < 3; i++) dprintf(fd, "%.12f 2.5 10 0 4\n", -0.5 + 40 * i / EARTH_R);
    close(fd);
    snprintf(best, sizeof(best), "%s.best", path);
    snprintf(records, sizeof(records), "%s.chal", path);
    FILE *f = fopen(best, "wx");
    if (!f) { remove(path); return 2; }
    fputs("best 12.3 gates 3\n", f);
    fclose(f);

    core_init(path, 0, 0, 814, 0);
    core_cmd(10, "refresh");
    frame(10, -20);
    CHECK(!g_ng && !g_best && !g_lap_on, "stored course and record unloaded until explicitly selected");
    CHECK(free_status(10, 1), "phone sees M free and I 1 without gates at startup");
    CHECK(shows("0 KMH") && shows("33 FT"), "flight instruments still visible");
    CHECK(!footer_visible() && !shows("LAP ") && !shows("GATE ") && !shows("-:--.-"), "no race footer at startup");
    CHECK(!shows("BEST ") && !shows("1  20 M"), "no saved best or course markers at startup");
    press(10.1, K_BACK);
    press(10.3, K_BACK);
    CHECK(core_menu_open(), "menu opens before any course selection");
    press(10.5, K_BACK);
    frame(11, -20);
    CHECK(!core_menu_open() && !g_ng && !shows("1  20 M") && !footer_visible(), "dismissing menu stays in flight view");
    frame(12, 39);
    frame(12.2, 41);
    CHECK(!shows("MISSED GATE"), "crossing an inactive gate gives no missed gate warning");
    frame(13, -1);
    frame(13.2, 1);
    CHECK(!g_lap_on && !g_next && !shows("GO"), "crossing inactive gate 1 does not start a lap");

    core_cmd(14, "mode free");
    frame(14, -20);
    CHECK(free_course_shown(), "explicit Free Fly shows saved gates and course HUD");
    CHECK(free_status(14, 0), "choosing Free Fly clears I 1 on the phone");
    frame(15, -1);
    frame(15.2, 1);
    CHECK(g_lap_on && g_next == 1, "crossing gate 1 starts a timed Free Fly lap");
    CHECK(footer_visible() && shows("LAP 1") && shows("GATE 2/3") && shows("BEST "), "timed Free Fly HUD");

    core_init(path, 0, 0, 814, 0);
    frame(15.8, -20);
    CHECK(!g_ng && !g_best && !g_lap_on && !footer_visible(), "a new AR session forgets the active lap");
    core_cmd(15.85, "mode rings");
    core_cmd(15.9, "refresh");
    frame(15.9, -20);
    phone_status(15.9);
    CHECK(strstr(status, "\nM rings ") && !strstr(status, "\nI 1\n"), "phone sees Rings as selected");
    CHECK(!g_ng && !g_best && !strstr(status, "\nG ") && !shows("1  20 M"), "Rings keeps the course unloaded after refresh");
    core_cmd(16, "mode train");
    frame(16, -20);
    CHECK(shows("TRAINING") && shows("GATE 1/3") && shows("BEST "), "Training course HUD");
    core_init(path, 0, 0, 814, 0);
    core_cmd(17, "mode race 3");
    frame(17, -20);
    CHECK(shows("RACE 3 LAPS") && shows("3 GATES   3 LAPS"), "Race course HUD");
    core_cmd(18, "mode free");
    frame(18, -20);
    CHECK(free_course_shown(), "choosing Free Fly again keeps the course visible");

    core_init(path, 0, 0, 814, 0);
    frame(22, -20);
    CHECK(!g_ng && !g_best && !shows("1  20 M") && !footer_visible(), "a new AR session starts cleanly");
    press(22.1, K_BACK);
    press(22.3, K_BACK);
    press(22.5, K_ENTER);
    frame(23, -20);
    CHECK(!core_menu_open() && free_course_shown(), "choosing Free Fly in the goggles shows the course");
    CHECK(free_status(23, 0), "goggles menu selection clears I 1 on the phone");

    core_init(path, 0, 0, 814, 0);
    frame(24, -20);
    core_cmd(24.1, "drop 10");
    CHECK(g_ng == 4 && free_status(24.1, 0), "a direct drop appends a gate to the saved course");
    core_init(path, 0, 0, 814, 0);
    core_cmd(25, "mode free");
    frame(25, -20);
    CHECK(g_ng == 4 && shows("1  20 M") && shows("GATE 1/4"), "original gates and appended gate persist");

    remove(records);
    remove(best);
    remove(path);
    core_init(path, 0, 0, 814, 0);
    frame(27, -20);
    CHECK(!g_ng && shows("33 FT") && !shows("DROP OR LOAD GATES"), "blank startup also shows only instruments");

    fd = mkstemp(track);
    if (fd < 0) return 2;
    dprintf(fd, "# name: Park\n# gps: -28.6478898 143.2394488\nN 0 0 10 0 4\n");
    close(fd);
    core_courses = library;
    core_cmd(28, "refresh");
    frame(28, -20);
    CHECK(!g_ng && !shows("TRACK ") && !footer_visible(), "refresh leaves a sole GPS course unselected");
    CHECK(free_status(28, 1), "refresh keeps the initial phone status");
    CHECK(access(path, F_OK) != 0 && access(records, F_OK) != 0, "refresh wrote no course or record files");
    char command[64];
    snprintf(command, sizeof(command), "place %s", track);
    core_cmd(29, command);
    frame(29, -20);
    CHECK(g_ng == 1 && shows("1  20 M") && footer_visible(), "explicit phone placement shows the GPS course");
    CHECK(free_status(29, 0), "explicit placement clears I 1 on the phone");
    f = fopen(best, "wx");
    if (!f) return 2;
    fputs("best 12.3 gates 1\n", f);
    fclose(f);
    core_init(path, 0, 0, 814, 0);
    core_cmd(30, command);
    CHECK(g_ng == 1 && g_best == 12.3 && access(best, F_OK) == 0, "reopening the same GPS course first keeps the lap record");
    remove(best);
    remove(track);
    remove(path);
    remove(records);
    puts(fails ? "startup_hud_test: FAILED" : "startup_hud_test: passed");
    return fails != 0;
}
