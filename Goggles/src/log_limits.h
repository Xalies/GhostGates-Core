#pragma once

/* Called by a background writer. Keep the inode: the pipe consumer, video logger and
   display receiver can all have append descriptors open for the entire session. */
#include <errno.h>
#include <fcntl.h>
#include <linux/falloc.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static inline int gg_log_regular(const struct stat *s) {
    return S_ISREG(s->st_mode) && s->st_nlink == 1;
}

static inline int gg_log_matches(int dir, const char *name, const struct stat *open_file) {
    struct stat named;
    return gg_log_regular(open_file) && !fstatat(dir, name, &named, AT_SYMLINK_NOFOLLOW) &&
           gg_log_regular(&named) && named.st_dev == open_file->st_dev && named.st_ino == open_file->st_ino;
}

/* Filesystems without range collapse: copy the tail over the old prefix in bounded
   chunks. The source and destination never overlap. If a writer appends during
   the copy, leave the original tail intact and retry on the next maintenance tick. */
static inline void gg_copy_log_tail(int dir, const char *name, int fd, off_t size, off_t keep) {
    char buf[8192];
    off_t pos = 0;
    while (pos < keep) {
        size_t chunk = keep - pos < (off_t)sizeof(buf) ? (size_t)(keep - pos) : sizeof(buf);
        ssize_t n = pread(fd, buf, chunk, size - keep + pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        for (ssize_t written = 0; written < n;) {
            ssize_t m = pwrite(fd, buf + written, (size_t)(n - written), pos + written);
            if (m < 0 && errno == EINTR) continue;
            if (m <= 0) return;
            written += m;
        }
        pos += n;
    }
    struct stat after;
    if (!fstat(fd, &after) && after.st_size == size && gg_log_matches(dir, name, &after)) {
        if (ftruncate(fd, keep)) return; /* Retry on a future tick; never delete the log. */
    }
}

static inline void gg_limit_log_at(int dir, const char *name, off_t limit) {
    struct stat s;
    if (fstatat(dir, name, &s, AT_SYMLINK_NOFOLLOW) || !gg_log_regular(&s) || s.st_size <= limit) return;
    int fd = openat(dir, name, O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return;
    if (!flock(fd, LOCK_EX | LOCK_NB) && !fstat(fd, &s) && s.st_size > limit && gg_log_matches(dir, name, &s)) {
        off_t keep = limit / 2;
        /* Dropping whole blocks atomically preserves concurrent appends and
           needs no extra disk space. A partial block stays with the tail. */
        off_t block = s.st_blksize > 0 ? s.st_blksize : 4096;
        off_t drop = (s.st_size - keep) / block * block;
        if (drop == 0 || (fallocate(fd, FALLOC_FL_COLLAPSE_RANGE, 0, drop) &&
            (errno == EOPNOTSUPP || errno == EINVAL || errno == ENOSYS)))
            gg_copy_log_tail(dir, name, fd, s.st_size, keep);
    }
    close(fd);
}

static inline void gg_limit_logs(const char *directory) {
    int saved = errno;
    int dir = open(directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir >= 0) {
        gg_limit_log_at(dir, "ghostgates.log", 2 * 1024 * 1024);
        gg_limit_log_at(dir, "hook.log", 512 * 1024);
        gg_limit_log_at(dir, "g3vid.log", 512 * 1024);
        gg_limit_log_at(dir, "g3display.log", 512 * 1024);
        close(dir);
    }
    errno = saved;
}

/* The PC starts g3display with > log 2>&1. Avoid a sparse hole on the first
   write after a trim. Leave pipes, terminals and other log destinations alone. */
static inline void gg_display_log_append(const char *directory) {
    int saved = errno;
    int dir = open(directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir >= 0) {
        struct stat s;
        if (!fstat(STDERR_FILENO, &s) && gg_log_matches(dir, "g3display.log", &s)) {
            int flags = fcntl(STDERR_FILENO, F_GETFL);
            if (flags >= 0) (void)fcntl(STDERR_FILENO, F_SETFL, flags | O_APPEND);
        }
        close(dir);
    }
    errno = saved;
}
