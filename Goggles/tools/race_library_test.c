/* Standalone host test: cc -std=c11 -D_GNU_SOURCE -O2 tools/race_library_test.c -o /tmp/race_library_test */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "../src/ghostgates_core.h"

static char g_lib_name[CORE_MAXCOURSES][CORE_COURSE_NAME], g_lib_path[CORE_MAXCOURSES][CORE_COURSE_PATH];
static int g_lib_n;
#include "../src/race_library.h"

static int add(const char *name, const char *tag) {
    int i = g_lib_n++;
    assert(i < CORE_MAXCOURSES && strlen(name) < CORE_COURSE_NAME);
    strcpy(g_lib_name[i], name);
    strcpy(g_lib_path[i], "/tmp/gg-race-header-XXXXXX");
    int fd = mkstemp(g_lib_path[i]);
    assert(fd >= 0);
    dprintf(fd, "# name: %s\n", name);
    if (tag) dprintf(fd, "# race: %s\n", tag);
    dprintf(fd, "N 0 0 10 90 4\n# race: 3 fake\n");
    close(fd);
    return i;
}
static void clear(void) {
    for (int i = 0; i < g_lib_n; i++) unlink(g_lib_path[i]);
    g_lib_n = 0;
}
static void separate(int i) {
    assert(race_library_root(i) == i && race_library_level(i) == 0);
    assert(race_library_variant(i, 0) == i && race_library_variant(i, 1) == -1);
}
static void member(int i, int root, int level) {
    assert(race_library_root(i) == root && race_library_level(i) == level);
    assert(race_library_variant(i, 0) == root && race_library_variant(root, level) == i);
}
int main(void) {
    race_library_build();
    assert(race_library_variant(0, 0) == -1);
    int ace = add("Expert edit", "3 set-b");
    int older = add("Easy - Park Circuit", "solo");
    int orphan = add("Normal - Park Circuit", "2 set-a");
    int easy = add("Wide practice", "1 set-b");
    int root = add("Park renamed", "0 set-b");
    int malformed = add("Broken", "2 set-b garbage");
    race_library_build();
    member(easy, root, 1);
    member(ace, root, 3);
    assert(race_library_variant(root, 2) == -1);
    separate(orphan);
    separate(older);
    separate(malformed);
    add("Another practice", "1 set-b");
    race_library_build();
    for (int i = 0; i < g_lib_n; i++) separate(i);
    clear();

    int normal = add("Normal - Park Circuit", NULL);
    root = add("Park Circuit", NULL);
    easy = add("Easy - Park Circuit", NULL);
    race_library_build();
    separate(easy);
    separate(normal);
    ace = add("Ace - Park Circuit", NULL);
    race_library_build();
    member(easy, root, 1);
    member(normal, root, 2);
    member(ace, root, 3);
    int ace2 = add("Ace 2 - Park Circuit", NULL);
    int easy2 = add("Easy 2 - Park Circuit", NULL);
    int normal2 = add("Normal 2 - Park Circuit", NULL);
    race_library_build();
    member(easy2, root, 1);
    member(normal2, root, 2);
    member(ace2, root, 3);
    separate(easy);
    separate(ace);
    separate(normal);
    add("park circuit", NULL);
    race_library_build();
    for (int i = 0; i < g_lib_n; i++) separate(i);
    clear();
    puts("race_library_test: passed");
}
