/* Host test, from Goggles/: cc -std=c11 -Wall tools/log_limits_test.c -o /tmp/gglog && /tmp/gglog */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#undef NDEBUG
#include "../src/log_limits.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char dir[] = "/tmp/gglogs-XXXXXX";
static int root;
static unsigned char data[3 * 1024 * 1024], actual[sizeof(data)];

static int new_file(const char *name, int flags) {
    int fd = openat(root, name, O_CREAT | O_EXCL | O_RDWR | flags, 0600);
    assert(fd >= 0);
    return fd;
}

static off_t bytes(int fd) {
    struct stat st;
    assert(fstat(fd, &st) == 0);
    return st.st_size;
}

static void verify(int fd, const unsigned char *expected, size_t size) {
    assert(bytes(fd) == (off_t)size);
    assert(pread(fd, actual, size, 0) == (ssize_t)size);
    assert(memcmp(actual, expected, size) == 0);
}

static void check_append_flag(int fd, int should_append) {
    int old = dup(STDERR_FILENO);
    assert(old >= 0 && dup2(fd, STDERR_FILENO) == STDERR_FILENO);
    gg_display_log_append(dir);
    assert(dup2(old, STDERR_FILENO) == STDERR_FILENO);
    close(old);
    assert(!!(fcntl(fd, F_GETFL) & O_APPEND) == should_append);
}

static void check_limit(const char *name, size_t limit, int display) {
    int fd = new_file(name, display ? 0 : O_APPEND);
    if (display) check_append_flag(fd, 1);
    assert(write(fd, data, limit) == (ssize_t)limit);
    gg_limit_logs(dir);
    verify(fd, data, limit); /* The exact limit must be left alone. */
    size_t total = limit;
    for (int pass = 0; pass < 3; pass++) {
        size_t extra = limit - total + 1 + pass * 173;
        assert(write(fd, data + total, extra) == (ssize_t)extra);
        total += extra;
        errno = EAGAIN;
        gg_limit_logs(dir);
        assert(errno == EAGAIN);
        size_t kept = (size_t)bytes(fd);
        assert(kept >= limit / 2 && kept < limit / 2 + 65536);
        verify(fd, data + total - kept, kept);
        /* The original descriptor must still append to the file at the original path. */
        int view = openat(root, name, O_RDONLY);
        assert(view >= 0 && write(fd, "end", 3) == 3);
        assert(bytes(view) == (off_t)kept + 3);
        assert(pread(view, actual, 3, (off_t)kept) == 3 && !memcmp(actual, "end", 3));
        close(view);
        /* Refill with a known pattern for the next pass. */
        assert(ftruncate(fd, 0) == 0);
        total = 0;
    }
    close(fd);
    assert(unlinkat(root, name, 0) == 0);
    printf("ok %s limit, retained tail, original append writer\n", name);
}

int main(void) {
    assert(mkdtemp(dir));
    root = open(dir, O_RDONLY | O_DIRECTORY);
    assert(root >= 0);
    for (size_t i = 0; i < sizeof(data); i++) data[i] = (unsigned char)(i * 19 + i / 257 + i / 65539);
    gg_limit_logs(dir);
    check_limit("ghostgates.log", 2 * 1024 * 1024, 0);
    check_limit("hook.log", 512 * 1024, 0);
    check_limit("g3vid.log", 512 * 1024, 0);
    check_limit("g3display.log", 512 * 1024, 1);

    int fd = new_file("other.log", 0);
    assert(write(fd, data, sizeof(data)) == (ssize_t)sizeof(data));
    assert(symlinkat("other.log", root, "g3display.log") == 0);
    assert(mkfifoat(root, "hook.log", 0600) == 0);
    assert(mkdirat(root, "ghostgates.log", 0700) == 0);
    check_append_flag(fd, 0);
    gg_limit_logs(dir);
    verify(fd, data, sizeof(data));
    assert(linkat(root, "other.log", root, "g3vid.log", 0) == 0);
    gg_limit_logs(dir);
    verify(fd, data, sizeof(data));
    assert(unlinkat(root, "g3display.log", 0) == 0 && unlinkat(root, "hook.log", 0) == 0);
    assert(unlinkat(root, "ghostgates.log", AT_REMOVEDIR) == 0 && unlinkat(root, "other.log", 0) == 0);
    assert(symlinkat(".", root, "alias") == 0);
    char alias[sizeof(dir) + 8];
    snprintf(alias, sizeof(alias), "%s/alias", dir);
    gg_limit_logs(alias);
    verify(fd, data, sizeof(data));
    assert(unlinkat(root, "alias", 0) == 0);
    assert(flock(fd, LOCK_EX | LOCK_NB) == 0);
    gg_limit_logs(dir);
    verify(fd, data, sizeof(data));
    assert(flock(fd, LOCK_UN) == 0);
    puts("ok unlisted files, symlinks, FIFO, directory, hard link, locked file");

    /* Exercise fallback even if the host supports range collapse. Simulate an append
       between measuring the log and finishing the copy, then a successful retry. */
    size_t keep = 256 * 1024;
    gg_copy_log_tail(root, "g3vid.log", fd, sizeof(data) - 1, keep);
    assert(bytes(fd) == (off_t)sizeof(data));
    assert(pread(fd, actual, keep, sizeof(data) - keep) == (ssize_t)keep);
    assert(!memcmp(actual, data + sizeof(data) - keep, keep));
    gg_copy_log_tail(root, "g3vid.log", fd, sizeof(data), keep);
    verify(fd, data + sizeof(data) - keep, keep);
    close(fd);
    assert(unlinkat(root, "g3vid.log", 0) == 0);
    close(root);
    assert(rmdir(dir) == 0);
    puts("ok copy fallback and concurrent size change");
    return 0;
}
