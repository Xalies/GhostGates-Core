/* cc -std=c11 -D_GNU_SOURCE -O2 -Isrc tools/race_menu_test.c -lm -pthread -o /tmp/race_menu
   Run in a fresh temporary directory. Optional argument: write the 1920x1080 BGRA menu plane. */
#include "../src/ghostgates_core.c"
#include <assert.h>

static uint32_t pixels[W * H];
static double now = 10;
static const char *titles[] = {"Ace - Park Circuit", "Easy - Park Circuit", "My custom normal", "Park Circuit", "Hill"};
static int count = 5;
static int library(char names[][CORE_COURSE_NAME], char paths[][CORE_COURSE_PATH], int max) {
    assert(max >= count);
    for (int i = 0; i < count; i++) {
        strcpy(names[i], titles[i]);
        snprintf(paths[i], CORE_COURSE_PATH, "map%d.txt", i);
    }
    return count;
}
static void map(int i, int level, int gps, int width) {
    char path[64];
    snprintf(path, sizeof(path), "map%d.txt", i);
    FILE *f = fopen(path, "w");
    assert(f);
    if (level >= 0) fprintf(f, "# race: %d family1\n", level);
    fprintf(f, "# name: %s\n", titles[i]);
    if (gps) fprintf(f, "# gps: -28.6478898 143.2394488\n");
    fprintf(f, "N 15 0 11 0 %d #FFA090\nN 30 20 10 90 5 ring\nN 0 25 9 180 4\n", width);
    fclose(f);
}
static void key(int k) {
    now += 0.16;
    core_key(now, k, 1);
    core_key(now + 0.04, k, 0);
}
static void menu(void) {
    now += 1;
    key(K_BACK); key(K_BACK);
    assert(g_menu);
}
static void level_row(void) {
    assert(g_menu_sel == MI_MODE);
    key(K_DOWN); assert(g_menu_sel == MI_RACE_COURSE);
    key(K_DOWN); assert(g_menu_sel == MI_OPT);
    key(K_DOWN); assert(g_menu_sel == MI_DIFFICULTY);
}
static void frame(void) {
    const float q[4] = {1, 0, 0, 0};
    const int16_t v[7] = {100};
    core_gimbal(now, -1, q);
    core_fc(now, -1, -0.5, 2.5, v);
    core_frame(now, pixels);
}
static void set_record(double lap, float race) {
    g_best = lap;
    best_save();
    *chal_pb() = race;
    chal_save();
}
static void boot(void) {
    core_init("track.txt", 0, 0, 814, 0);
    frame();
    assert(!g_ng && !g_best && !g_difficulty);
}
int main(int argc, char **argv) {
    core_courses = library;
    map(0,3,1,3); map(1,1,1,10); map(2,2,1,6); map(3,0,1,8); map(4,-1,0,4);
    boot();
    menu(); key(K_RIGHT); key(K_RIGHT); key(K_DOWN);
    key(K_RIGHT); assert(!strcmp(g_lib_name[g_lib_sel], "Hill"));
    key(K_LEFT); assert(!strcmp(g_lib_name[g_lib_sel], "Park Circuit"));
    key(K_UP); level_row(); key(K_RIGHT); key(K_RIGHT);
    frame();
    const char *expected[] = {"MODE","< RACE >","COURSE","< PARK CIRCUIT >","LAPS","< 3 >","DIFFICULTY","< NORMAL >"};
    int matched = 0;
    for (const char *s = g_chars; s < g_chars + g_nchars && matched < 8; s += strlen(s) + 1)
        if (!strcmp(s, expected[matched])) matched++;
    assert(matched == 8 && !g_ng);
    const race_preview_t *map_view = race_preview();
    assert(map_view->count == 3 && map_view->metres == 85 && !map_view->route);
    assert(map_view->root == 3 && map_view->level == 2 && !preview_best(map_view));
    assert(g_course_pending && !g_ng && !g_from.hash && !g_difficulty);
    int white = 0;
    for (int i = 0; i < g_nops; i++) if (g_ops[i].kind == OP_TEXT) {
        const char *s = g_chars + g_ops[i].ref;
        assert(strcmp(s, "USE SAVED VARIANT") && strcmp(s, "ADAPT GATES TO THE COURSE") && strcmp(s, "AS DESIGNED"));
        if (!strcmp(s, "< RACE >") || !strcmp(s, "< PARK CIRCUIT >")) {
            assert(g_ops[i].c == 0xffffffffu);
            white++;
        }
    }
    assert(white == 2);
    if (argc > 1) {
        FILE *f = fopen(argv[1], "wb");
        assert(f && fwrite(pixels, 1, sizeof(pixels), f) == sizeof(pixels));
        fclose(f);
    }
    key(K_BACK); assert(g_mode == MODE_FREE && !g_ng);
    menu(); key(K_RIGHT); key(K_RIGHT); key(K_ENTER);
    assert(g_mode == MODE_RACE && g_run == RUN_IDLE && g_ng == 3 && g_gates[0].half == 4);
    set_record(18, 54);
    menu(); level_row(); key(K_RIGHT); key(K_RIGHT); key(K_ENTER);
    assert(g_difficulty == 2 && race_custom && g_gates[0].half == 3 && !g_best && !*chal_pb());
    set_record(20, 60);
    menu(); level_row(); key(K_RIGHT); key(K_ENTER);
    assert(g_difficulty == 3 && g_gates[0].half == 1.5 && !g_best && !*chal_pb());
    set_record(22, 66);
    menu(); level_row();
    assert(preview_best(race_preview()) == 66);
    key(K_LEFT);
    assert(preview_best(race_preview()) == 60); /* race time, not the 20 second lap */
    key(K_UP); key(K_LEFT);
    assert(!preview_best(race_preview()));
    key(K_RIGHT); key(K_UP); key(K_RIGHT);
    assert(!preview_best(race_preview())); /* Hill has no record */
    key(K_LEFT);
    assert(preview_best(race_preview()) == 60);
    key(K_BACK);
    assert(g_difficulty == 3 && g_best == 22);
    menu(); level_row(); key(K_LEFT); key(K_ENTER);
    assert(g_difficulty == 2 && g_best == 20 && *chal_pb() == 60);
    key(K_ENTER); assert(g_run == RUN_COUNT && g_difficulty == 2);
    core_cmd(now, "abort");
    core_cmd(now, "mode free");
    assert(!g_difficulty && g_gates[0].half == 4 && g_best == 18);
    boot();
    menu(); key(K_RIGHT); key(K_RIGHT); level_row(); key(K_RIGHT); key(K_RIGHT);
    assert(g_course_pending && !g_ng && preview_best(race_preview()) == 60);
    key(K_ENTER);
    assert(g_difficulty == 2 && g_best == 20 && *chal_pb() == 60);
    map(2,2,1,7);
    menu(); assert(!preview_best(race_preview())); key(K_BACK);
    assert(*chal_pb() == 60 && g_gates[0].half == 3);
    core_cmd(now, "refresh");
    assert(g_gates[0].half == 3.5 && !g_best && !*chal_pb());
    menu(); level_row(); key(K_RIGHT); key(K_ENTER);
    assert(g_difficulty == 3 && g_best == 22 && *chal_pb() == 66);
    menu(); level_row(); key(K_RIGHT); key(K_ENTER);
    assert(!g_difficulty && g_best == 18 && *chal_pb() == 54);
    menu(); key(K_DOWN); key(K_RIGHT); key(K_DOWN); key(K_DOWN); key(K_RIGHT); key(K_ENTER);
    assert(g_start_difficulty == 1 && g_start_course[0] && g_run == RUN_IDLE);
    frame(); key(K_ENTER);
    assert(g_run == RUN_COUNT && !race_custom && g_difficulty == 1 && g_gates[0].half >= 3.5);
    core_cmd(now, "mode free");
    assert(g_gates[0].half == 2);
    count = 0;
    core_cmd(now, "clear");
    core_add_gate_ned(0, 0, 10, 0, 4); core_add_gate_ned(25, 15, 10, 0, 4);
    menu(); key(K_RIGHT); key(K_RIGHT); level_row(); key(K_LEFT);
    assert(race_preview()->count == 2 && race_preview()->metres == 58);
    assert(!strcmp(race_preview()->name, "MY GATES"));
    key(K_ENTER);
    assert(g_difficulty == 3 && !race_custom && g_ng == 2);
    set_record(9, 27);
    menu(); assert(preview_best(race_preview()) == 27); key(K_BACK);
    core_cmd(now, "mode free"); assert(g_gates[0].half == 2 && g_gates[1].half == 2);
    course_save();
    count = 5;
    boot();
    menu(); key(K_RIGHT); key(K_RIGHT); key(K_DOWN);
    assert(race_preview()->count == 2 && !strcmp(race_preview()->name, "MY GATES"));
    key(K_ENTER);
    assert(g_ng == 2 && !g_from.hash && !g_start_course[0]);
    puts("race_menu_test: passed");
}
