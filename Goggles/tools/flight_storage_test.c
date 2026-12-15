/* Host test: gcc -std=c11 -O2 -Wall -Wextra tools/flight_storage_test.c -o /tmp/flight_storage_test
   All files live in a new private directory under /tmp, including the targets of the links. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define GG_FLIGHT_LIMIT (64 * 1024)
#include "../src/flight_storage.h"

#define KIB 1024
#define CURRENT "20261215-170000.g3r"
static char data[GG_FLIGHT_LIMIT + 1];
static int failures;
#define CHECK(test, label) do { int ok = (test); printf("  %s %s\n", ok ? "ok  " : "FAIL", label); failures += !ok; } while (0)

static void require_setup(int ok, const char *what) {
    if (!ok) { perror(what); exit(2); }
}

/* Sparse files force the accounting to use logical length, not allocated blocks. */
static void fixture(const char *name, off_t size, time_t mtime) {
    int fd = open(name, O_WRONLY | O_CREAT | O_EXCL, 0600);
    struct timespec times[2] = {{mtime, 0}, {mtime, 0}};
    require_setup(fd >= 0 && ftruncate(fd, size) == 0 && futimens(fd, times) == 0 && close(fd) == 0, name);
}

static int absent(const char *name) {
    struct stat st;
    return lstat(name, &st) < 0 && errno == ENOENT;
}

static int regular(const char *name, off_t size) {
    struct stat st;
    return !lstat(name, &st) && S_ISREG(st.st_mode) && st.st_size == size;
}

static void test_rotation(void) {
    gg_flight_writer w = {0};
    require_setup(mkdir("runs", 0700) == 0, "runs");
    /* Deliberately reverse filename order. The oldest recording is a bench session. */
    const char *oldest = "runs/20261214-090000-bench.g3r";
    const char *middle = "runs/20260102-090000.g3r";
    const char *newest = "runs/20250101-090000.g3r";
    /* Simulate a clock reset. The active file will have an earlier mtime than all three. */
    time_t now = time(NULL);
    fixture(newest, 16 * KIB, now + 300);
    fixture(oldest, 4 * KIB, now + 100);
    fixture(middle, 8 * KIB, now + 200);
    require_setup(gg_flight_open(&w, "runs", CURRENT) == 0, "open recording");
    CHECK(gg_flight_write(&w, data, 36 * KIB) == 0 && regular(oldest, 4 * KIB),
          "exactly at the limit retains all recordings");
    CHECK(gg_flight_write(&w, data, 1) == 0 && absent(oldest) && regular(middle, 8 * KIB) && regular(newest, 16 * KIB),
          "one byte over removes only the oldest by mtime, including bench flights");
    CHECK(gg_flight_write(&w, data, 12 * KIB) == 0 && absent(middle) && absent(newest),
          "one write can reclaim several complete recordings");
    CHECK(gg_flight_write(&w, data, 16 * KIB - 1) == 0, "a single flight can use the full budget");
    CHECK(gg_flight_write(&w, data, 1) == -1, "the active recording cannot grow past the budget");
    gg_flight_close(&w);
    CHECK(regular("runs/" CURRENT, GG_FLIGHT_LIMIT), "overflow preserves all previously accepted bytes");
}

static void test_exclusions(void) {
    gg_flight_writer w = {0};
    const char *unmanaged[] = {"other/course.txt", "other/flight.g3r", "other/20261215-090000.g3r.tmp",
                              "other/2026XX15-090000.g3r", "other/20261215-090000-extra.g3r"};
    require_setup(mkdir("other", 0700) == 0, "other");
    for (size_t i = 0; i < sizeof(unmanaged) / sizeof(*unmanaged); i++) fixture(unmanaged[i], GG_FLIGHT_LIMIT, 1);
    fixture("original", GG_FLIGHT_LIMIT, 1);
    require_setup(link("original", "other/20261215-090001.g3r") == 0, "hard link");
    require_setup(symlink("../original", "other/20261215-090002.g3r") == 0, "symbolic link");
    require_setup(mkdir("other/20261215-090003.g3r", 0700) == 0, "directory");
    fixture("other/20261215-090004.g3r", GG_FLIGHT_LIMIT, 1700000000);
    require_setup(gg_flight_open(&w, "other", "20261215-090005-bench.g3r") == 0, "open bench recording");
    CHECK(gg_flight_write(&w, "ok", 2) == 0, "an active bench recording can reclaim space");
    gg_flight_close(&w);
    CHECK(absent("other/20261215-090004.g3r") && regular("other/20261215-090005-bench.g3r", 2),
          "only the managed old flight is removed");
    struct stat st;
    CHECK(!lstat("other/20261215-090001.g3r", &st) && st.st_nlink == 2 && regular("original", GG_FLIGHT_LIMIT),
          "hard-linked files and their other names survive");
    CHECK(!lstat("other/20261215-090002.g3r", &st) && S_ISLNK(st.st_mode), "a symbolic link survives");
    CHECK(!lstat("other/20261215-090003.g3r", &st) && S_ISDIR(st.st_mode), "a directory survives");
    for (size_t i = 0; i < sizeof(unmanaged) / sizeof(*unmanaged); i++)
        CHECK(regular(unmanaged[i], GG_FLIGHT_LIMIT), unmanaged[i]);
}

static void test_open(void) {
    gg_flight_writer w = {0};
    require_setup(mkdir("safe", 0700) == 0, "safe");
    fixture("safe/" CURRENT, 123, 1);
    CHECK(gg_flight_open(&w, "safe", CURRENT) == -1 && regular("safe/" CURRENT, 123),
          "a filename collision never truncates an existing flight");
    CHECK(gg_flight_open(&w, "safe", "../" CURRENT) == -1 && absent(CURRENT), "the basename cannot escape its folder");
    CHECK(gg_flight_open(&w, "safe", "course.txt") == -1 && absent("safe/course.txt"), "only recording names may be opened");
    require_setup(symlink("../missing", "safe/20261215-170001.g3r") == 0, "dangling link");
    CHECK(gg_flight_open(&w, "safe", "20261215-170001.g3r") == -1 && absent("missing"),
          "a dangling symlink cannot create a file elsewhere");
    require_setup(symlink("safe", "alias") == 0, "linked folder");
    CHECK(gg_flight_open(&w, "alias", "20261215-170002.g3r") == -1 && absent("safe/20261215-170002.g3r"),
          "a symlink cannot redirect the recording folder");
    require_setup(gg_flight_open(&w, "safe", "20261215-170003.g3r") == 0, "open after refusals");
    CHECK(gg_flight_write(&w, data, sizeof(data)) == -1, "a single oversized write fails");
    gg_flight_close(&w);
    CHECK(regular("safe/" CURRENT, 123), "an impossible write does not discard a valid earlier recording");
}

static int remove_fixture(const char *path, const struct stat *st, int type, struct FTW *info) {
    (void)st; (void)type; (void)info;
    return remove(path);
}

int main(void) {
    char root[] = "/tmp/gg-flight-storage-XXXXXX";
    require_setup(mkdtemp(root) && chdir(root) == 0, "temporary test directory");
    test_rotation();
    test_exclusions();
    test_open();
    require_setup(chdir("/") == 0 && nftw(root, remove_fixture, 8, FTW_DEPTH | FTW_PHYS) == 0, "fixture cleanup");
    printf("flight_storage_test: %d failed\n", failures);
    return failures != 0;
}
