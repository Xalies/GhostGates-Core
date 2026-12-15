/* update_test: does an edited course reach the one laid out on the goggles, and only when it should?
 * It includes the core, so it can look at the course directly. Build for an arm64 Android phone with the NDK
 * and run it in an empty folder there:
 *   aarch64-linux-android28-clang -O2 -std=c11 -D_GNU_SOURCE -I../src -o update_test update_test.c -lm
 */
#include "../src/ghostgates_core.c"

static double T;
static int fails;
static uint32_t *px;
#define CHECK(c, what) do { int ok_ = (c); printf("  %s %s\n", ok_ ? "ok  " : "FAIL", what); fails += !ok_; } while (0)

static int g_list = 2; /* the goggles' courses: 0 none, 1 only Park, 2 Other and Park, 3 a full list without it */
static const char *g_park = "Park";
static int lib(char nm[][CORE_COURSE_NAME], char pt[][CORE_COURSE_PATH], int max) {
    if (g_list == 1) { strcpy(nm[0], "Park"), strcpy(pt[0], "./park.txt"); return 1; }
    if (g_list == 3) { for (int i = 0; i < max; i++) sprintf(nm[i], "Other %d", i), strcpy(pt[i], "./other.txt"); return max; }
    if (!g_list) return 0;
    strcpy(nm[0], "Other"), strcpy(pt[0], "./other.txt");
    strcpy(nm[1], g_park), strcpy(pt[1], "./park.txt");
    return 2;
}
static void write_file(const char *path, const char *s) { FILE *f = fopen(path, "w"); fputs(s, f); fclose(f); }
static int exists(const char *p) { FILE *f = fopen(p, "r"); if (f) fclose(f); return f != 0; }
#define LA (-32.8262132 * M_PI / 180)
#define LO (151.3581243 * M_PI / 180)
/* hover n, e metres from the spot, 10 m up, facing yaw, for s seconds */
static void fly(double s, float n, float e, float yaw) {
    for (int i = 0; i < s * 50; i++) {
        T += 0.02;
        if (i % 5 == 0) {
            float q[4] = {cosf(yaw / 2), 0, 0, sinf(yaw / 2)};
            int16_t v[7] = {100, 0, 0, 0, 0, 0, (int16_t)lrintf(yaw * 1800 / (float)M_PI)};
            core_gimbal(T, -1, q);
            core_fc(T, -1, LA + n / EARTH_R, LO + e / (EARTH_R * cos(LA)), v);
        }
        core_frame(T, px);
    }
}
static void restart(void) {
    core_init("./course.txt", 0, 1, 814, 0.08);
    core_cmd(T, "refresh");
    CHECK(!g_ng && !g_from.hash && !g_course_name[0] && !g_p2p, "restart and sync leave the course unloaded");
    core_cmd(T, "mode free");
}
static void lap(void) { write_file("./course.txt.best", "x\n"); }        /* stands for a best lap: there or removed */
static float north(int i) { return (float)((g_gates[i].lat - LA) * EARTH_R); }
static float east(int i) { return (float)((g_gates[i].lon - LO) * EARTH_R * cos(LA)); }

#define HEAD "# name: Park\n# gps: -32.8262132 151.3581243\n"
#define PLAIN HEAD "N 5.51 15.34 10.0 0.0 4.0\nN -8.63 35.18 3.0 125.5 4.0 ring\nN 45.31 49.33 10.0 25.5 4.0\n"
#define COLOURED HEAD "N 5.51 15.34 10.0 0.0 4.0\nN -8.63 35.18 3.0 125.5 4.0 ring #FF4040\nN 45.31 49.33 10.0 25.5 4.0 #20D0FF\n"
#define MOVED HEAD "N 5.51 15.34 10.0 0.0 4.0\nN -8.63 45.18 3.0 125.5 4.0 ring #FF4040\nN 45.31 49.33 10.0 25.5 4.0 #20D0FF\n"

int main(void) {
    setvbuf(stdout, 0, _IONBF, 0);
    px = malloc((size_t)W * H * 4);
    core_courses = lib;
    remove("./course.txt"), remove("./course.txt.best"), remove("./course.txt.chal");
    write_file("./park.txt", PLAIN);
    core_init("./course.txt", 0, 1, 814, 0.08);
    core_cmd(T, "refresh");
    CHECK(g_ng == 0, "nothing laid out: nothing happens");
    core_set_origin(LA, LO);
    fly(2, 0, 0, 0);

    puts("colours edited, sent while AR runs");
    core_cmd(T, "place ./park.txt"), lap();
    core_cmd(T, "refresh");
    CHECK(g_gates[1].rgb == GATE_RGB && exists("./course.txt.best"), "an unchanged course stays as it is");
    write_file("./park.txt", COLOURED), core_cmd(T, "refresh");
    CHECK(g_gates[1].rgb == 0xFF4040 && g_gates[2].rgb == 0x20D0FF && g_gates[0].rgb == GATE_RGB, "the new colours are on");
    CHECK(exists("./course.txt.best"), "the best lap is kept");
    restart();
    CHECK(g_gates[1].rgb == 0xFF4040 && g_from.hash, "the colours return when Free Fly is selected");

    puts("a gate moved, sent before AR starts");
    write_file("./park.txt", MOVED);
    core_init("./course.txt", 0, 1, 814, 0.08);
    core_cmd(T, "refresh");
    CHECK(!g_ng && exists("./course.txt.best"), "the edit waits for selection before it can clear the best lap");
    core_cmd(T, "mode free");
    CHECK(fabsf(east(1) - 45.18f) < 0.05f && fabsf(north(1) + 8.63f) < 0.05f, "the gate is at its new place");
    CHECK(!exists("./course.txt.best"), "the best lap is cleared");

    puts("a gate dropped on the goggles, then the course edited");
    core_cmd(T, "place ./park.txt"), fly(1, 0, 0, 0), core_cmd(T, "drop 15"), lap();
    write_file("./park.txt", COLOURED), core_cmd(T, "refresh");
    CHECK(g_ng == 4 && fabsf(east(1) - 45.18f) < 0.05f && exists("./course.txt.best"), "the pilot's own course is left alone");
    restart();
    CHECK(g_ng == 4 && exists("./course.txt.best"), "also when Free Fly is selected again");

    puts("laid out by an older ghostgates (no \"# from:\" line), colours sent since");
    write_file("./park.txt", PLAIN), core_cmd(T, "place ./park.txt");
    g_from.hash = 0, course_save(), lap();
    write_file("./park.txt", COLOURED), restart();
    CHECK(g_gates[1].rgb == 0xFF4040 && g_from.hash && exists("./course.txt.best"), "it gets the colours, best lap kept");
    g_from.hash = 0, course_save();
    write_file("./park.txt", MOVED), restart();
    CHECK(fabsf(east(1) - 35.18f) < 0.05f && exists("./course.txt.best"), "moved gates are not guessed at: left alone");

    puts("edited during a race");
    write_file("./park.txt", PLAIN), core_cmd(T, "place ./park.txt");
    core_cmd(T, "mode race 3"), core_cmd(T, "start"), fly(6, 0, 0, 0);
    CHECK(run_on(), "a race is on");
    write_file("./park.txt", COLOURED), core_cmd(T, "refresh");
    CHECK(run_on() && g_gates[1].rgb == 0xFF4040, "colours go on at once, the race goes on");
    write_file("./park.txt", MOVED), core_cmd(T, "refresh"), fly(10, 0, 0, 0);
    CHECK(run_on() && fabsf(east(1) - 35.18f) < 0.05f, "no gate moves during the race");
    core_cmd(T, "abort"), fly(4, 0, 0, 0);
    CHECK(fabsf(east(1) - 35.18f) < 0.05f, "nor right after it");
    fly(6, 0, 0, 0);
    CHECK(fabsf(east(1) - 45.18f) < 0.05f, "then the edited course is laid out");
    core_cmd(T, "mode free");

    puts("a course without GPS, laid out facing east from 20 m north");
    write_file("./park.txt", "# name: Park\nN 15 0 10 0 4\nN 40 25 10 90 4\n");
    fly(30, 20, 0, (float)M_PI / 2); /* long enough for the position filter to follow the jump */
    core_cmd(T, "place ./park.txt");
    float n0 = north(0), e0 = east(0);
    printf("  gate 1 at n %.1f e %.1f\n", n0, e0);
    CHECK(fabsf(n0 - 20) < 0.3f && fabsf(e0 - 15) < 0.3f, "its north is the camera's east");
    fly(30, -60, 30, 0); /* somewhere else, facing north */
    write_file("./park.txt", "# name: Park\nN 25 0 10 0 4\nN 40 25 10 90 4\n");
    core_cmd(T, "refresh");
    CHECK(fabsf(east(0) - e0 - 10) < 0.2f && fabsf(north(0) - n0) < 0.5f, "gate 1 moves 10 m on in the course's own direction, not the drone's");
    restart();
    write_file("./park.txt", "# name: Park\nN 15 0 10 0 4\nN 40 25 10 90 4\n"), core_cmd(T, "refresh");
    CHECK(fabsf(east(0) - e0) < 0.2f && fabsf(north(0) - n0) < 0.2f, "and back after a restart");

    puts("a loop made a point-to-point course, and the other way round");
    CHECK(!g_p2p, "it starts as a loop");
    write_file("./park.txt", "# name: Park\n# route: point\nN 15 0 10 0 4\nN 40 25 10 90 4\n"), core_cmd(T, "refresh");
    CHECK(g_p2p && g_ng == 2 && fabsf(east(0) - e0) < 0.2f, "flown from A to B now, its gates where they were");
    restart();
    CHECK(g_p2p, "also when Free Fly is selected again");
    write_file("./park.txt", "# name: Park\nN 15 0 10 0 4\nN 40 25 10 90 4\n"), core_cmd(T, "refresh");
    CHECK(!g_p2p, "and a loop again");

    puts("taken off the goggles by a sync");
    write_file("./other.txt", "# name: Other\nN 99 0 10 0 4\n");
    lap(), g_park = "Garden", core_cmd(T, "refresh");
    CHECK(g_ng == 2 && !strcmp(g_course_name, "Garden") && exists("./course.txt.best"), "another title only: it stays, with its best lap");
    restart();
    CHECK(g_ng == 2 && !strcmp(g_course_name, "Garden"), "also when Free Fly is selected again");
    g_list = 3, core_cmd(T, "refresh");
    CHECK(g_ng == 2, "a full list may not show it: it stays");
    core_cmd(T, "mode race 3"), core_cmd(T, "start"), fly(6, 0, 0, 0);
    g_list = 0, core_cmd(T, "refresh"), fly(10, 0, 0, 0);
    CHECK(run_on() && g_ng == 2, "nothing goes during a race");
    core_cmd(T, "abort"), fly(10, 0, 0, 0);
    CHECK(g_ng == 0 && !g_course_name[0] && !exists("./course.txt.best"), "its gates go after it");
    core_cmd(T, "mode free"), restart();
    CHECK(g_ng == 0, "and stay gone when Free Fly is selected again");
    g_list = 1, write_file("./park.txt", PLAIN), core_cmd(T, "refresh");
    CHECK(g_ng == 3 && !strcmp(g_course_name, "Park"), "sent again as the only one, with GPS: laid out by itself");
    g_list = 0, restart();
    CHECK(g_ng == 0, "taken off before AR starts: no gates");
    g_list = 1, restart(), core_cmd(T, "drop 15"), g_list = 0, core_cmd(T, "refresh"), restart();
    CHECK(g_ng == 4, "with a gate dropped on the goggles it is the pilot's own: it stays");
    g_list = 2, g_park = "Park";
    core_cmd(T, "clear"), restart();
    CHECK(g_ng == 0, "a cleared course stays cleared");

    printf("update_test: %s (%d failed)\n", fails ? "FAILED" : "all passed", fails);
    return fails != 0;
}
