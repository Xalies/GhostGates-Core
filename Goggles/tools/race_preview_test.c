/* Build like race_menu_test.c. Run from an empty directory. With an argument
   this saves the actual menu plane as 1920x1080 BGRA for visual inspection. */
#include "../src/ghostgates_core.c"
#include <assert.h>

static uint32_t pixels[W * H];
static const char *names[] = {"Park Circuit", "Sprint", "Local"};
static int tracks(char nm[][CORE_COURSE_NAME], char paths[][CORE_COURSE_PATH], int max) {
    assert(max >= 3);
    for (int i = 0; i < 3; i++) {
        strcpy(nm[i], names[i]);
        snprintf(paths[i], CORE_COURSE_PATH, "%d.txt", i);
    }
    return 3;
}
static int shown(const char *value) {
    for (int i = 0; i < g_nops; i++)
        if (g_ops[i].kind == OP_TEXT && !strcmp(g_chars + g_ops[i].ref, value)) return 1;
    return 0;
}
static void show(void) {
    const float q[4] = {1, 0, 0, 0};
    const int16_t v[7] = {100};
    core_gimbal(10, -1, q);
    core_fc(10, -1, -0.5, 2.5, v);
    core_frame(10, pixels);
}
int main(int argc, char **argv) {
    static const int xy[][2] = {
        {0,0},{48,0},{87,10},{109,44},{95,74},{67,65},
        {51,38},{28,38},{13,83},{-27,98},{-60,74},{-44,30}
    };
    FILE *f = fopen("0.txt", "w");
    assert(f);
    fprintf(f, "# name: Park Circuit\n# gps: -28.64 143.23\n# barrier floor 5 :\n");
    for (int i = 0; i < 12; i++) fprintf(f, "N %d %d 7 90 4\n", xy[i][1], xy[i][0]);
    fclose(f);
    f = fopen("1.txt", "w");
    assert(f);
    fprintf(f, "# name: Sprint\n# route: point\nN 10 0 8 0 5\nN 40 0 9 0 5\nN 40 40 12 90 5\n");
    fclose(f);
    f = fopen("2.txt", "w");
    assert(f);
    fprintf(f, "# name: Local\nN 0 0 7 0 4\nN 0 30 7 30 4\nN 0 60 9 90 6\n");
    fclose(f);
    core_courses = tracks;
    core_init("placed.txt", 0, 0, 814, 0);
    assert(place_track(1, "0.txt"));
    assert(race_apply_level(1, 2));
    g_pb_race[2][3] = 42.36f;
    chal_save();

    /* Launch without loading gates. Preview a generated variant with its
       saved record before selecting the course, even without a position. */
    core_init("placed.txt", 0, 0, 814, 0);
    assert(!g_ng && g_course_pending);
    g_menu = 1, g_menu_t = 10, g_menu_sel = MI_RACE_COURSE, g_menu_mode = MODE_RACE;
    menu_courses();
    g_menu_laps = 3, g_menu_difficulty = 2;
    const race_preview_t *p = race_preview();
    assert(p->count == 12 && p->matches && preview_best(p) == 42.36f);
    assert(p->x[1] > p->x[0] && p->y[1] == p->y[0] && p->y[2] < p->y[1]);
    for (int i = 0; i < p->count; i++) {
        assert(p->x[i] >= 54 && p->x[i] <= PREVIEW_W - 54);
        assert(p->y[i] >= 44 && p->y[i] <= PREVIEW_MAP_H - 44);
    }
    show();
    assert(!g_ng && g_course_pending && !g_from.hash);
    assert(shown("12 GATES") && shown("00:42.36"));
    assert(shown(g_naddon ? "V" GG_VERSION : "CORE V" GG_VERSION));
    if (argc > 1) {
        f = fopen(argv[1], "wb");
        assert(f && fwrite(pixels, 1, sizeof(pixels), f) == sizeof(pixels));
        fclose(f);
    }
    /* Cached geometry survives a file becoming unavailable while drawing.
       Reopening the menu has to notice the missing file. */
    assert(!rename("0.txt", "backup.txt"));
    g_menu_laps = 4;
    assert(race_preview()->count == 12 && !preview_best(race_preview()));
    menu_courses();
    assert(!race_preview()->count);
    assert(!rename("backup.txt", "0.txt"));
    menu_courses();
    g_lib_sel = 1;
    p = race_preview();
    assert(p->count == 3 && p->metres == (g_route ? 70 : 120));
    assert(menu_row(MI_OPT) == !g_route && !preview_best(p));
    g_lib_sel = 2;
    p = race_preview();
    assert(p->count == 3 && p->metres == 120 && !p->route && menu_row(MI_OPT));
    assert(p->x[0] < p->x[1] && p->x[1] < p->x[2] && p->y[0] == p->y[2]);
    assert(!g_ng && g_course_pending && !g_difficulty);
    puts("race_preview_test: passed");
}
