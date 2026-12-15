/*
 * ghostgateshook.so: LD_PRELOAD into a manually started dji_glasses to tap drone telemetry for ghostgates.
 *
 * dji_glasses receives DJI's internal bus as datagrams through libc recvfrom(). Each frame starts with
 * the magic 21 12 ad de and a 24-byte header (u16 cmd_id at +16, u16 cmd_set at +18). This wrapper
 * copies the frames ghostgates uses to the abstract unix datagram socket "\0ghostgates", non-blocking, and never
 * changes what dji_glasses receives:
 *   03/43 flight controller OSD general (10 Hz)   04/05 gimbal quaternion (10 Hz)
 *   06/05 FPV Remote 3 buttons (on change; byte 12 = 0x80 while start/stop is held; ghostgates only logs it)
 *   01/02 RC state (100 Hz; on the RC Motion 3, byte 12 bit 0 while shutter/record is held)
 *
 * It also holds back DJI's own Real View (passthrough: the RC Motion 3's dial pressed twice, the goggles tapped twice).
 * DJI's switch hides its whole HUD and then waits for dji_arhome, which ghostgates has stopped: it never finishes and the
 * HUD stays gone until the goggles restart (2026-12-13). vst_set_vst_state() (libapp_util.so) is where it starts, before
 * anything is hidden; ghostgates is told instead (message 0x4747/1) and opens its own passthrough (the goggles camera full
 * screen, see g3vidhook.c), or in the full version whatever its add-on decides.
 * Add-ons (src/addons/shutterhook.c, the full version) are built in at the end when they are there.
 * Runtime only: restarting the dji_glasses service without LD_PRELOAD removes it.
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>
#include "idle_wallpaper.h"

static ssize_t (*real_recvfrom)(int, void *, size_t, int, struct sockaddr *, socklen_t *);
static int g_sock = -1;
static struct sockaddr_un g_addr;
static socklen_t g_addrlen;

static void tell(const uint8_t *b, size_t n) {
    if (g_sock < 0) {
        g_sock = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        memset(&g_addr, 0, sizeof(g_addr));
        g_addr.sun_family = AF_UNIX;
        memcpy(g_addr.sun_path, "\0ghostgates", 11);
        g_addrlen = offsetof(struct sockaddr_un, sun_path) + 11;
    }
    if (g_sock >= 0) sendto(g_sock, b, n, MSG_DONTWAIT, (struct sockaddr *)&g_addr, g_addrlen);
}

long vst_set_vst_state(int on) {
    (void)on; /* DJI only ever sees "off", so it always asks for "on": each time is one press */
    static const uint8_t m[24] = {0x21, 0x12, 0xad, 0xde, [16] = 1, [18] = 0x47, [19] = 0x47};
    int e = errno;
    tell(m, sizeof(m));
    errno = e;
    return 0;
}

static void tap(const uint8_t *b, ssize_t n) {
    if (n < 24 || b[0] != 0x21 || b[1] != 0x12 || b[2] != 0xad || b[3] != 0xde) return;
    uint16_t id = b[16] | b[17] << 8, set = b[18] | b[19] << 8;
    if (!((set == 3 && id == 0x43) || (set == 4 && id == 5) || (set == 6 && id == 5) ||
          (set == 1 && id == 2 && b[8] == 0x03 && b[9] == 0x0e))) return;
    tell(b, (size_t)n);
}

ssize_t recvfrom(int fd, void *buf, size_t len, int flags, struct sockaddr *src, socklen_t *alen) {
    if (!real_recvfrom) real_recvfrom = dlsym(RTLD_NEXT, "recvfrom");
    ssize_t n = real_recvfrom(fd, buf, len, flags, src, alen);
    if (n > 0) {
        int e = errno;
        tap(buf, n);
        errno = e;
    }
    return n;
}

#if defined(__has_include)
#if __has_include("addons/shutterhook.c")
#define GG_ADDONS 1
#include "addons/shutterhook.c"
#endif
#endif
