/* Linux/WSL, from Goggles:
   cc -std=c11 -O2 -Wall tools/wallpaper_test.c -ldl -pthread -o /tmp/gg-wallpaper && /tmp/gg-wallpaper
   The display asks for the actual DJI names. Only the final filesystem calls use local fixtures. */
#define _GNU_SOURCE
#undef _FORTIFY_SOURCE /* exercise the four exported names directly, without glibc's inline aliases */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../src/idle_wallpaper.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
static const char *const stock[] = {
    "/system/etc/extern_bitmap/background_disconnect.jpg", "/etc/extern_bitmap/background_disconnect.jpg"
};
static const char *const picture = "wallpapers/ghostgates-avata-2.jpg";
static const char *candidate;
static int fixtures;
static int (*host_openat)(int, const char *, int, ...);

/* Keep the real artwork read-only. Differentiate the two stock files from nearby names. */
static int fixture(int dir, const char *name, int flags, va_list args) {
    mode_t mode = flags & O_CREAT ? va_arg(args, mode_t) : 0;
    if (!strcmp(name, "/data/local/tmp/ghostgates/ghostgates-avata-2.jpg")) {
        CHECK(!(flags & (O_ACCMODE | O_CREAT | O_TRUNC | O_APPEND)));
        return host_openat(candidate == picture ? AT_FDCWD : fixtures, candidate, flags);
    }
    if (*name == '/') {
        dir = fixtures;
        name = !strcmp(name, stock[0]) ? "stock0" : !strcmp(name, stock[1]) ? "stock1" : "other";
    }
    return host_openat(dir, name, flags, mode);
}
static int local_open(const char *name, int flags, ...) {
    va_list args;
    va_start(args, flags);
    int fd = fixture(AT_FDCWD, name, flags, args);
    va_end(args);
    return fd;
}
static int local_openat(int dir, const char *name, int flags, ...) {
    va_list args;
    va_start(args, flags);
    int fd = fixture(dir, name, flags, args);
    va_end(args);
    return fd;
}

static void expect(int fd, const char *file) {
    struct stat a, b;
    CHECK(fd >= 0 && fstat(fd, &a) == 0);
    CHECK(fstatat(file == picture ? AT_FDCWD : fixtures, file, &b, 0) == 0);
    CHECK(a.st_dev == b.st_dev && a.st_ino == b.st_ino);
    CHECK(lseek(fd, 0, SEEK_CUR) == 0 && (fcntl(fd, F_GETFD) & FD_CLOEXEC));
    CHECK(close(fd) == 0);
}

static void check_picture(const char *image) {
    candidate = image;
    int flags = O_RDONLY | O_CLOEXEC;
    for (int i = 0; i < 2; i++) {
        const char *wanted = image == picture ? picture : i ? "stock1" : "stock0";
        expect(open(stock[i], flags), wanted);
        expect(open64(stock[i], flags), wanted);
        expect(openat(AT_FDCWD, stock[i], flags), wanted);
        expect(openat64(AT_FDCWD, stock[i], flags), wanted);
    }
}

int main(void) {
    char scratch[] = "/tmp/gg-wallpaper-XXXXXX";
    CHECK(mkdtemp(scratch));
    fixtures = open(scratch, O_RDONLY | O_DIRECTORY);
    CHECK(fixtures >= 0 && ui_open && ui_openat);
    host_openat = ui_openat;
    ui_open = local_open;
    ui_openat = local_openat;
    umask(0);
    candidate = picture;
    const char *names[] = {"stock0", "stock1", "other", "short"};
    for (int i = 0; i < 4; i++) {
        mode_t mode = 0600 | i;
        int flags = O_WRONLY | O_CREAT | O_EXCL;
        int fd = i < 2 ? open(stock[i], flags, mode) : openat(fixtures, names[i], flags, mode);
        struct stat st;
        CHECK(fd >= 0 && fstat(fd, &st) == 0 && (st.st_mode & 0777) == mode);
        if (i == 3) CHECK(write(fd, "\xff\xd8short", 7) == 7);
        CHECK(close(fd) == 0);
    }
    check_picture("missing");
    check_picture("short");
    check_picture(picture);
    expect(open(stock[0], O_WRONLY | O_CLOEXEC), "stock0");
    expect(openat(AT_FDCWD, stock[1], O_RDWR | O_CLOEXEC), "stock1");
    expect(open("/etc/extern_bitmap/screenprotector_1.jpg", O_RDONLY | O_CLOEXEC), "other");
    expect(open("/elsewhere/background_disconnect.jpg", O_RDONLY | O_CLOEXEC), "other");
    expect(openat(fixtures, "other", O_RDONLY | O_CLOEXEC), "other");
    for (int i = 0; i < 4; i++) CHECK(unlinkat(fixtures, names[i], 0) == 0);
    CHECK(close(fixtures) == 0 && rmdir(scratch) == 0);
    puts("wallpaper_test: passed");
    return 0;
}
