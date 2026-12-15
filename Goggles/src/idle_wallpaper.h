/* The disconnected screen is a JPEG painted by the DJI UI, above our AR plane. Provide
 * just that picture to the UI instance started by GhostGates. Its usual decoder still
 * draws the picture under the status icons and switches to video when the link comes up.
 * The normal UI instance after Quit AR reads the original file, which never changes.
 */
#include <pthread.h>
#include <stdarg.h>
#include <sys/stat.h>

#define GG_IDLE_PICTURE "/data/local/tmp/ghostgates/ghostgates-avata-2.jpg"

static int (*ui_open)(const char *, int, ...);
static int (*ui_openat)(int, const char *, int, ...);
static pthread_once_t ui_files_once = PTHREAD_ONCE_INIT;

static void ui_file_functions(void) {
    ui_open = dlsym(RTLD_NEXT, "open");
    ui_openat = dlsym(RTLD_NEXT, "openat");
}

static int idle_picture(const char *path, int flags) {
    if ((flags & (O_ACCMODE | O_CREAT | O_TRUNC | O_APPEND | O_DIRECTORY | O_PATH)) != O_RDONLY ||
        (strcmp(path, "/system/etc/extern_bitmap/background_disconnect.jpg") &&
         strcmp(path, "/etc/extern_bitmap/background_disconnect.jpg"))) return -1;

    /* Both apps stage and checksum the JPEG before installing it. If it is absent,
       unreadable or truncated, let the original request go through to DJI instead. */
    int saved = errno;
    int fd = ui_open(GG_IDLE_PICTURE, flags | O_NOFOLLOW);
    if (fd >= 0) {
        struct stat st;
        unsigned char first[2], last[2];
        if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 4 &&
            pread(fd, first, 2, 0) == 2 && first[0] == 0xff && first[1] == 0xd8 &&
            pread(fd, last, 2, st.st_size - 2) == 2 && last[0] == 0xff && last[1] == 0xd9) return fd;
        close(fd);
    }
    errno = saved;
    return -1;
}

/* Preserve the creation mode only on calls that actually supply one. */
static int ui_needs_mode(int flags) {
    return (flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE;
}

int open(const char *path, int flags, ...) {
    pthread_once(&ui_files_once, ui_file_functions);
    if (ui_needs_mode(flags)) {
        va_list args;
        va_start(args, flags);
        mode_t mode = va_arg(args, mode_t);
        va_end(args);
        return ui_open(path, flags, mode);
    }
    int fd = idle_picture(path, flags);
    return fd >= 0 ? fd : ui_open(path, flags);
}

int openat(int dir, const char *path, int flags, ...) {
    pthread_once(&ui_files_once, ui_file_functions);
    if (ui_needs_mode(flags)) {
        va_list args;
        va_start(args, flags);
        mode_t mode = va_arg(args, mode_t);
        va_end(args);
        return ui_openat(dir, path, flags, mode);
    }
    int fd = idle_picture(path, flags);
    return fd >= 0 ? fd : ui_openat(dir, path, flags);
}

#if defined(__LP64__)
int open64(const char *, int, ...) __attribute__((alias("open")));
int openat64(int, const char *, int, ...) __attribute__((alias("openat")));
#endif
