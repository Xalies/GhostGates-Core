#pragma once

/* One writer per flights directory. Only the file thread makes room for writes.
   Never recycle the active file, including after a clock reset. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef GG_FLIGHT_LIMIT
#define GG_FLIGHT_LIMIT (24 * 1024 * 1024)
#endif

typedef struct {
    int dir, fd;
    size_t written, room;
} gg_flight_writer;

typedef struct {
    char name[sizeof("YYYYMMDD-HHMMSS-bench.g3r")];
    struct timespec mtime;
    ino_t ino;
    off_t bytes;
} gg_saved_flight;

static int gg_flight_name(const char *name) {
    return strspn(name, "0123456789") == 8 && name[8] == '-' &&
           strspn(name + 9, "0123456789") == 6 &&
           (!strcmp(name + 15, ".g3r") || !strcmp(name + 15, "-bench.g3r"));
}

static void gg_flight_close(gg_flight_writer *w) {
    if (w->fd >= 0) close(w->fd);
    if (w->dir >= 0) close(w->dir);
    w->fd = w->dir = -1;
}

static int gg_flight_open(gg_flight_writer *w, const char *folder, const char *name) {
    *w = (gg_flight_writer){.dir = -1, .fd = -1};
    if (!gg_flight_name(name)) { errno = EINVAL; return -1; }
    w->dir = open(folder, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (w->dir < 0) return -1;
    if (flock(w->dir, LOCK_EX | LOCK_NB) == 0)
        w->fd = openat(w->dir, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (w->fd >= 0) return 0;
    int error = errno;
    gg_flight_close(w);
    errno = error;
    return -1;
}

static int gg_oldest_first(const void *a, const void *b) {
    const gg_saved_flight *x = a, *y = b;
    if (x->mtime.tv_sec != y->mtime.tv_sec) return x->mtime.tv_sec < y->mtime.tv_sec ? -1 : 1;
    if (x->mtime.tv_nsec != y->mtime.tv_nsec) return x->mtime.tv_nsec < y->mtime.tv_nsec ? -1 : 1;
    return strcmp(x->name, y->name);
}

/* Scan on the first write, then only when the cached free budget runs out.
   Finish the inventory before removing anything. A failed scan stops recording. */
static int gg_flight_make_room(gg_flight_writer *w, size_t n) {
    struct stat active, s;
    if (fstat(w->fd, &active) || active.st_nlink != 1) return -1;
    int fd = openat(w->dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return -1; }
    gg_saved_flight *old = NULL;
    size_t count = 0, capacity = 0;
    uint64_t total = w->written;
    int result = -1;
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(dir);
        if (!e) { if (errno) goto done; break; }
        if (!gg_flight_name(e->d_name)) continue;
        if (fstatat(w->dir, e->d_name, &s, AT_SYMLINK_NOFOLLOW)) goto done;
        if (!S_ISREG(s.st_mode) || s.st_nlink != 1 || s.st_ino == active.st_ino || s.st_dev != active.st_dev) continue;
        if (count == capacity) {
            capacity = capacity ? capacity * 2 : 32;
            gg_saved_flight *more = realloc(old, capacity * sizeof(*old));
            if (!more) goto done;
            old = more;
        }
        gg_saved_flight *entry = &old[count++];
        strcpy(entry->name, e->d_name); /* exact name lengths checked above */
        entry->mtime = s.st_mtim;
        entry->ino = s.st_ino;
        entry->bytes = s.st_size;
        total += s.st_size;
    }
    if (total + n > GG_FLIGHT_LIMIT && count > 1) qsort(old, count, sizeof(*old), gg_oldest_first);
    for (size_t i = 0; total + n > GG_FLIGHT_LIMIT; ++i) {
        if (i == count) { errno = ENOSPC; goto done; }
        const gg_saved_flight *entry = &old[i];
        if (fstatat(w->dir, entry->name, &s, AT_SYMLINK_NOFOLLOW)) goto done;
        if (s.st_dev != active.st_dev || s.st_ino != entry->ino || s.st_nlink != 1 ||
            !S_ISREG(s.st_mode) || s.st_size != entry->bytes) { errno = EAGAIN; goto done; }
        if (unlinkat(w->dir, entry->name, 0)) goto done;
        total -= entry->bytes;
    }
    w->room = GG_FLIGHT_LIMIT - total;
    result = 0;
done:
    free(old);
    closedir(dir);
    return result;
}

static int gg_flight_write(gg_flight_writer *w, const char *data, size_t n) {
    if (w->fd < 0) { errno = EBADF; return -1; }
    if (n > GG_FLIGHT_LIMIT - w->written) { errno = EFBIG; return -1; }
    if (n > w->room && gg_flight_make_room(w, n)) return -1;
    while (n) {
        ssize_t bytes = write(w->fd, data, n);
        if (bytes < 0 && errno == EINTR) continue;
        if (!bytes) errno = EIO;
        if (bytes <= 0) return -1;
        data += bytes;
        n -= bytes;
        w->written += bytes;
        w->room -= bytes;
    }
    return 0;
}
