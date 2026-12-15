/*
 * ghostgates: AR gates, a lap timer and challenges over the live DJI feed, on graphics plane 6 (between the
 * video and DJI's UI). The logic and drawing live in ghostgates_core.c; this file is the goggles side.
 *
 *   ghostgates [seconds] [f_px_per_rad] [delay_ms]     run (ghostgates.sh does the DJI service handling)
 *   ghostgates cmd drop [metres_ahead]                  drop a gate (default: where the drone is)
 *   ghostgates cmd clear                                remove every gate
 *   ghostgates cmd place <file>                         replace the course with a ghostgates-pc track, laid out from where the
 *                                                 drone is, its north straight ahead of the camera; a GPS track
 *                                                 ("# gps: lat lon" line) goes to its places on the map instead
 *   ghostgates cmd refresh                              bring the laid-out course up to date with the library's (after a send)
 *   ghostgates cmd race                                 reset the lap (keeps the best)
 *   ghostgates cmd mode <name> [laps, or a choice from the mode's list]   pick a mode (see ghostgates_core.c)
 *   ghostgates cmd start | abort                        start (countdown) or stop a run; RC dial or goggles 5D also starts
 *   ghostgates cmd resetbest                            forget the best lap and every record
 *
 * Telemetry arrives from ghostgateshook.so (inside dji_glasses) on the abstract socket "\0ghostgates":
 *   04/05 gimbal quaternion, body-to-NED, w x y z floats at payload +24 (10 Hz): the camera's real
 *         pointing (its pitch is the gimbal's, its roll follows the body), yaw with an arbitrary zero
 *   03/43 FC OSD general (10 Hz): lon, lat (double, rad), height (int16, 0.1 m above take-off),
 *         vgx vgy vgz (int16, 0.1 m/s), pitch roll yaw (int16, 0.1 deg, yaw = compass heading); byte 40 counts
 *         at 50 Hz, 1 to 255 round and round. The gimbal's has its own ms clock (uint32 at +12)
 *   06/05 FPV Remote 3 buttons: byte 12 bit 7 while start/stop is held (logged only, never a trigger)
 *   01/02 RC Motion 3 state (100 Hz): byte 12 bit 0 while shutter/record is held
 *         In the full version, press it while holding the dial to toggle passthrough.
 *
 * Threads: one receives the drone's messages (so each has its true arrival time), one writes files, one to three
 * draw (tune_threads measures which is quickest); the main one does the rest. Safety: none touches DJI's.
 *
 * Runs record telemetry to flights/<date>-<time>.g3r (metres from the first fix, never
 * coordinates), so tools/ghostgates_replay can play the flight back on the PC. A status file (status.txt,
 * twice a second) feeds the spotter map in G3Link on the Thor.
 * Env: GHOSTGATES_BENCH=1 (indoors: made-up origin, bench_course.txt), GHOSTGATES_AUTODROP=<m>, GHOSTGATES_POSFILTER=0,
 * GHOSTGATES_BEEPS=0 (no pass beeps), GHOSTGATES_COURSE=<file>.
 * Safety: never touches display port 7 and never stops a DJI service.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <signal.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "g3hal.h"  /* copy of g3view/src/g3hal.h */
#include "ghostgates_core.h"
#include "flight_storage.h"
#include "log_limits.h"

/* add-ons (src/addons/goggles.c, the full version) hear about the RC's buttons; empty without them (end of this file) */
static void addon_dial(double t, int down);  /* the RC's dial pressed (1) or let go */
static void addon_dial_gone(void);           /* the RC went off */
static void addon_shutter(double t, int down); /* the RC Motion 3's shutter */
static int addon_real_view(double t);        /* DJI's Real View was asked for (see ghostgateshook.c): 1 if an add-on took it,
                                                else core_passthrough opens */
static void addon_msg(int id);               /* message 0x4747/id from an add-on's part of a hook */

#define NBUF 3
#define G3DIR "/data/local/tmp/ghostgates"

static volatile sig_atomic_t g_stop;
static void on_signal(int s) { (void)s; g_stop = 1; }

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* ---- goggles buttons. gpio_keys has back and the 5D press (KEY_BACK, KEY_ENTER); omc_keys the 5D directions
   (captured 2026-12-11). They are read non-blocking every frame. While the GhostGates menu is open they are grabbed
   (EVIOCGRAB) so DJI's UI does not act on them too; the grab ends when the menu closes, and the kernel ends it
   anyway if ghostgates exits or dies, so DJI always gets its buttons back.
   omc_keys is a virtual device that dji_glasses itself creates, and ghostgates.sh restarts dji_glasses, so at ghostgates'
   start it may not exist yet (or it is about to be replaced): look again every 2 s until all are open, and
   drop a device whose read fails (it was removed). wheel_keys is the RC's dial (RC Motion 3, seen 2026-12-13), there
   only once the RC is on: 0x14d down and up for a press, 0x14f and 0x150 a short blip for each click it is turned.
   A mode may use it (core_dial_wanted), and it is grabbed only then. */
#define NKEYDEV 3
#define KD_DIAL 2
#define DIAL_PRESS 0x14d
#define DIAL_TURN_LEFT 0x14f
#define DIAL_TURN_RIGHT 0x150
static const char *const KEYDEV[NKEYDEV] = {"gpio_keys", "omc_keys", "wheel_keys"};
static int g_kfd[NKEYDEV] = {-1, -1, -1}, g_kgrab, g_dgrab;
static double g_kscan_t = -10;

static void keys_scan(double t) {
    static int said[NKEYDEV];
    if (t - g_kscan_t < 2.0 || (g_kfd[0] >= 0 && g_kfd[1] >= 0 && g_kfd[2] >= 0)) return;
    g_kscan_t = t;
    for (int i = 0; i < 16; i++) {
        /* the name from /sys first: opening and closing a device only to ask held the picture for up to 0.3 s */
        char path[48], name[64] = "";
        snprintf(path, sizeof(path), "/sys/class/input/event%d/device/name", i);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, name, sizeof(name) - 1);
        close(fd);
        name[n > 0 ? n : 0] = 0;
        name[strcspn(name, "\n")] = 0;
        int d = 0;
        while (d < NKEYDEV && strcmp(name, KEYDEV[d])) d++;
        if (d == NKEYDEV || g_kfd[d] >= 0) continue;
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        if ((fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC)) < 0) continue;
        g_kfd[d] = fd, said[d] = 0;
        if ((d == KD_DIAL ? g_dgrab : g_kgrab) && ioctl(fd, EVIOCGRAB, (void *)1L)) printf("buttons: EVIOCGRAB 1 failed: %s\n", strerror(errno));
        printf("buttons: %s (%s) opened\n", path, name);
    }
    for (int d = 0; d < NKEYDEV; d++)
        if (g_kfd[d] < 0 && !said[d]++)
            printf("buttons: %s not there yet, looking again every 2 s%s\n", KEYDEV[d], d == KD_DIAL ? " (the dial: comes with the RC)" : "");
    core_dial(t, g_kfd[KD_DIAL] >= 0);
}

/* the dial alone, while a mode uses it */
static void dial_grab(int on) {
    if (on == g_dgrab) return;
    int bad = g_kfd[KD_DIAL] >= 0 && ioctl(g_kfd[KD_DIAL], EVIOCGRAB, (void *)(long)on);
    g_dgrab = on;
    if (bad) printf("buttons: dial: EVIOCGRAB %d failed: %s\n", on, strerror(errno));
    else printf("buttons: dial %s\n", on ? "taken for the mode" : "back to DJI");
}

static void keys_grab(int on) {
    if (on == g_kgrab) return;
    for (int d = 0; d < KD_DIAL; d++)
        if (g_kfd[d] >= 0 && ioctl(g_kfd[d], EVIOCGRAB, (void *)(long)on))
            printf("buttons: %s: EVIOCGRAB %d failed: %s\n", KEYDEV[d], on, strerror(errno));
    g_kgrab = on;
    printf("buttons: %s\n", on ? "taken for the GhostGates menu" : "back to DJI");
}

static void keys_poll(double t) {
    struct input_event ev[16];
    keys_scan(t);
    for (int i = 0; i < NKEYDEV; i++) {
        if (g_kfd[i] < 0) continue;
        ssize_t n;
        while ((n = read(g_kfd[i], ev, sizeof(ev))) != 0) {
            if (n < 0) {
                if (errno == EAGAIN || errno == EINTR) break;
                printf("buttons: %s: read failed (%s), opening it again\n", KEYDEV[i], strerror(errno));
                close(g_kfd[i]), g_kfd[i] = -1, g_kscan_t = -10;
                if (i == KD_DIAL) core_dial(t, 0), addon_dial_gone();
                break;
            }
            for (int k = 0; k < (int)(n / sizeof(ev[0])); k++) {
                if (ev[k].type != EV_KEY || ev[k].value == 2) continue; /* 2 = auto-repeat */
                if (i == KD_DIAL) {
                    if (ev[k].code == DIAL_PRESS) addon_dial(t, ev[k].value), core_key(t, K_DIAL, ev[k].value);
                    else if (ev[k].value == 1 && (ev[k].code == DIAL_TURN_LEFT || ev[k].code == DIAL_TURN_RIGHT))
                        core_key(t, ev[k].code == DIAL_TURN_LEFT ? K_DIAL_LEFT : K_DIAL_RIGHT, 1);
                    continue;
                }
                int key = ev[k].code == KEY_BACK ? K_BACK : ev[k].code == KEY_ENTER ? K_ENTER : ev[k].code == KEY_UP ? K_UP
                        : ev[k].code == KEY_DOWN ? K_DOWN : ev[k].code == KEY_LEFT ? K_LEFT : ev[k].code == KEY_RIGHT ? K_RIGHT : 0;
                if (key) core_key(t, key, ev[k].value);
                else printf("buttons: key %d %s ignored\n", ev[k].code, ev[k].value ? "down" : "up");
            }
        }
    }
    keys_grab(core_menu_open());
    dial_grab(core_dial_wanted());
}

static int bind_abstract(const char *name) {
    int s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    size_t n = strlen(name);
    memcpy(a.sun_path + 1, name, n);
    if (s < 0 || bind(s, (struct sockaddr *)&a, offsetof(struct sockaddr_un, sun_path) + 1 + n)) {
        fprintf(stderr, "bind @%s: %s\n", name, strerror(errno));
        return -1;
    }
    return s;
}

static int send_cmd(int argc, char **argv) {
    char msg[128] = "";
    for (int i = 2; i < argc; i++) {
        strncat(msg, argv[i], sizeof(msg) - strlen(msg) - 2);
        if (i + 1 < argc) strcat(msg, " ");
    }
    int s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, "\0ghostgatescmd", 14);
    if (sendto(s, msg, strlen(msg), 0, (struct sockaddr *)&a, offsetof(struct sockaddr_un, sun_path) + 14) < 0) {
        printf("ghostgates is not running (%s)\n", strerror(errno));
        return 1;
    }
    printf("sent: %s\n", msg);
    return 0;
}

/* 06/05 (the FPV Remote 3's start/stop or record button; the RC Motion 3 sends it for 10 ms with each shutter press)
   is NEVER a trigger: start/stop also works the motors, and a gate is not worth that risk (pilot's rule,
   2026-12-08). It is only logged. The RC Motion 3 shutter/record (01/02) also works the camera, so it does nothing here (an
   add-on may use it together with the dial). */
static int g_btn_0605, g_btn_0102;

/* The drone's messages are received on a thread of their own, so each gets the time it really arrived, not the time
   the next frame starts; the frame loop then takes them from here. */
#define TQ 256
typedef struct { double t; int n; uint8_t b[96]; } tmsg_t;
static tmsg_t g_tq[TQ];
static unsigned g_tq_in, g_tq_out, g_tq_lost;
static pthread_mutex_t g_tq_mu = PTHREAD_MUTEX_INITIALIZER;
static void *tele_thread(void *arg) {
    int s = (int)(intptr_t)arg;
    setpriority(PRIO_PROCESS, gettid(), -10); /* it sleeps nearly always; when a message comes, at once */
    while (!g_stop) {
        struct pollfd p = {s, POLLIN, 0};
        if (poll(&p, 1, 200) <= 0) continue;
        uint8_t b[512];
        ssize_t n;
        while ((n = recv(s, b, sizeof(b), MSG_DONTWAIT)) > 0) {
            double t = now_s();
            if (n < 24) continue;
            pthread_mutex_lock(&g_tq_mu);
            if (g_tq_in - g_tq_out < TQ) {
                tmsg_t *m = &g_tq[g_tq_in % TQ];
                m->t = t, m->n = n > (ssize_t)sizeof(m->b) ? (int)sizeof(m->b) : (int)n;
                memcpy(m->b, b, (size_t)m->n);
                g_tq_in++;
            } else g_tq_lost++;
            pthread_mutex_unlock(&g_tq_mu);
        }
    }
    return 0;
}

static void tele_poll(void) {
    for (;;) {
        tmsg_t msg;
        pthread_mutex_lock(&g_tq_mu);
        int have = g_tq_out != g_tq_in;
        if (have) msg = g_tq[g_tq_out++ % TQ];
        unsigned lost = g_tq_lost;
        g_tq_lost = 0;
        pthread_mutex_unlock(&g_tq_mu);
        if (lost) printf("ghostgates: %u drone messages dropped, the frame loop was busy\n", lost);
        if (!have) return;
        const uint8_t *b = msg.b;
        int n = msg.n;
        uint16_t id = b[16] | b[17] << 8, set = b[18] | b[19] << 8;
        uint32_t len;
        memcpy(&len, b + 20, 4);
        const uint8_t *p = b + 24;
        double t = msg.t;
        if (set == 4 && id == 5 && len >= 40 && n >= 24 + 40) {
            float q[4];
            memcpy(q, p + 24, 16);
            float m = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
            if (m < 0.9f || m > 1.1f) continue;
            for (int i = 0; i < 4; i++) q[i] /= m;
            uint32_t ms; /* the drone's own clock, 100 ms apart to the ms */
            memcpy(&ms, p + 12, 4);
            core_gimbal(t, ms ? (long long)ms : -1, q);
        } else if (set == 6 && id == 5 && len >= 13 && n >= 24 + 13) {
            int down = (p[12] & 0x80) != 0;
            if (down != g_btn_0605) printf("RC 06/05 button %s (start/stop: logged only, never a trigger)\n", down ? "down" : "up");
            g_btn_0605 = down;
        } else if (set == 1 && id == 2 && len == 13 && n >= 24 + 13 && b[8] == 0x03 && b[9] == 0x0e && p[11] == 0x80) {
            /* RC Motion 3 state (100 Hz from the RC, 030e0000): byte 12 bit 0 while shutter/record is held
               (13 bytes, byte 11 = 0x80, as captured on 2026-12-08); the mode button flips bits 2 and 3 */
            int down = (p[12] & 0x01) != 0;
            if (down != g_btn_0102) printf("RC Motion 3 shutter %s\n", down ? "down" : "up");
            addon_shutter(t, down);
            g_btn_0102 = down;
        } else if (set == 0x4747 && id == 1) {
            /* from our own hook in dji_glasses: the pilot asked DJI for its Real View (dial pressed twice, goggles tapped
               twice). DJI's own is held back there (see ghostgateshook.c); ours opens instead, unless an add-on takes it */
            if (!addon_real_view(t)) core_passthrough(t, "DJI's passthrough asked for: dial pressed twice or goggles tapped twice");
        } else if (set == 0x4747) { /* from an add-on's part of the same hook */
            addon_msg(id);
        } else if (set == 3 && id == 0x43 && len >= 30 && n >= 24 + 30) {
            double lon, lat;
            int16_t v[7];
            memcpy(&lon, p, 8);
            memcpy(&lat, p + 8, 8);
            memcpy(v, p + 16, 14);
            core_fc(t, len >= 41 && n >= 24 + 41 && p[40] ? p[40] : -1, lat, lon, v);
        }
    }
}

/* ---- writing files on a thread of its own: the status file twice a second and the flight recording, so a busy
   flash never holds up a frame */
typedef struct job { struct job *next; char *path; size_t n; char data[]; } job_t; /* path NULL: for the recording */
static job_t *g_job, **g_job_end = &g_job;
static pthread_mutex_t g_job_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_job_cv = PTHREAD_COND_INITIALIZER;
static int g_job_stop;
static gg_flight_writer g_flight;
static atomic_int g_rec_stopped;
static pthread_t g_job_th;
static void job_add(const char *path, const char *data, size_t n) {
    job_t *j = malloc(sizeof(*j) + n);
    if (!j) return;
    j->next = 0, j->path = path ? strdup(path) : 0, j->n = n;
    if (path && !j->path) { free(j); return; }
    memcpy(j->data, data, n);
    pthread_mutex_lock(&g_job_mu);
    *g_job_end = j, g_job_end = &j->next;
    pthread_cond_signal(&g_job_cv);
    pthread_mutex_unlock(&g_job_mu);
}
static void *job_thread(void *arg) {
    (void)arg;
    double next_trim = 0;
    for (;;) {
        double now = now_s();
        if (now >= next_trim) {
            gg_limit_logs(G3DIR);
            next_trim = now + 15;
        }
        pthread_mutex_lock(&g_job_mu);
        while (!g_job && !g_job_stop) pthread_cond_wait(&g_job_cv, &g_job_mu);
        job_t *j = g_job;
        if (j && !(g_job = j->next)) g_job_end = &g_job;
        pthread_mutex_unlock(&g_job_mu);
        if (!j) { gg_limit_logs(G3DIR); return 0; } /* told to stop, and nothing left */
        if (j->path) {
            char tmp[320];
            snprintf(tmp, sizeof(tmp), "%s.tmp", j->path);
            FILE *f = fopen(tmp, "w");
            if (f) { fwrite(j->data, 1, j->n, f), fclose(f), rename(tmp, j->path); }
        } else if (!atomic_load(&g_rec_stopped) && gg_flight_write(&g_flight, j->data, j->n)) {
            atomic_store(&g_rec_stopped, 1);
            fprintf(stderr, "ghostgates: stopped recording this session: %s\n", strerror(errno));
        }
        free(j->path), free(j);
    }
}
static void write_later(const char *path, const char *data, size_t n) { job_add(path, data, n); }
static int rec_write(void *c, const char *data, int n) {
    (void)c;
    if (n > 0 && !atomic_load(&g_rec_stopped)) job_add(0, data, (size_t)n);
    return n;
}

/* ---- how many threads draw: 1, 2 or 3, whichever is quickest here. Tried in turn, frame by frame, at the start and
   every minute, as how busy the goggles are changes. GHOSTGATES_THREADS=<n> fixes it. */
static void tune_threads(double ms) {
    enum { TRY = 120, AGAIN = 6000 };
    static double sum[4];
    static int cnt[4], k, now_on = 1, best = 3, fixed = -1;
    if (fixed < 0) { const char *e = getenv("GHOSTGATES_THREADS"); fixed = e ? atoi(e) : 0; if (fixed > 0) printf("ghostgates: drawing on %d thread(s), fixed\n", core_threads(fixed)); }
    if (fixed > 0) return;
    if (k < TRY) { if (k > 2) sum[now_on] += ms, cnt[now_on]++; now_on = core_threads(1 + k % 3); }
    else if (k == TRY) {
        double a[4] = {0};
        int was = best;
        for (int i = 1; i <= 3; i++) a[i] = cnt[i] ? sum[i] / cnt[i] : 1e9;
        best = 1;
        for (int i = 2; i <= 3; i++) if (a[i] < a[best] * 0.93) best = i; /* one more thread must be worth it */
        static int said;
        if (!said++ || best != was)
            printf("ghostgates: a frame takes %.1f / %.1f / %.1f ms to draw on 1 / 2 / 3 threads: using %d\n", a[1], a[2], a[3], best);
        now_on = core_threads(best);
        memset(sum, 0, sizeof(sum)), memset(cnt, 0, sizeof(cnt));
    } else if (k > AGAIN) { k = 0; return; }
    k++;
}

static void cmd_poll(int s) {
    char m[128];
    ssize_t n;
    while ((n = recv(s, m, sizeof(m) - 1, MSG_DONTWAIT)) > 0) {
        m[n] = 0;
        core_cmd(now_s(), m);
    }
}

/* Two helpers started before anything else. Starting a program from the frame loop stops the picture for 25 to 36 ms
   (measured 2026-12-13: at every beep, so at every gate), and so can a log line while the flash is busy. So a shell
   waits for the number of beeps to make, with the goggles' buzzer as DJI's set_buzzer.sh drives it, and a cat puts
   what is printed into the log. Both end when ghostgates does; after a crash cat still writes the last lines. */
static int g_buzz_fd = -1;
static void helpers_start(void) {
    FILE *b = popen("while read n; do while [ $n -gt 0 ]; do test_buzzer -c 3200 30 60 </dev/null; sleep 0.08; "
                    "n=$((n-1)); done; done >/dev/null 2>&1", "we");
    if (b) g_buzz_fd = fileno(b), fcntl(g_buzz_fd, F_SETFL, O_NONBLOCK);
    else printf("ghostgates: no beeps, the helper did not start\n");
    FILE *l = popen("exec cat", "we");
    if (l) dup2(fileno(l), 1), dup2(fileno(l), 2), fclose(l); /* 1 and 2 keep it open */
    signal(SIGPIPE, SIG_IGN);
}
static void buzz(int n) {
    char c[4];
    if (g_buzz_fd >= 0 && write(g_buzz_fd, c, (size_t)snprintf(c, sizeof(c), "%d\n", n > 3 ? 3 : n < 1 ? 1 : n)) < 0)
        printf("ghostgates: beep failed: %s\n", strerror(errno));
}

/* The course library: the .txt files in courses/ (GhostGates PC tracks, sent by the app), titled by their "# name:" line (else
   the file name), in title order. The menu reads it each time it opens, so new uploads show up at once. */
#define COURSES_DIR G3DIR "/courses"
typedef struct { char name[CORE_COURSE_NAME], path[CORE_COURSE_PATH]; } course_ent;
static int course_cmp(const void *a, const void *b) {
    return strcasecmp(((const course_ent *)a)->name, ((const course_ent *)b)->name);
}
static int courses(char names[][CORE_COURSE_NAME], char paths[][CORE_COURSE_PATH], int max) {
    DIR *d = opendir(COURSES_DIR);
    if (!d) return 0;
    course_ent e[CORE_MAXCOURSES];
    int n = 0;
    for (struct dirent *de; n < max && n < CORE_MAXCOURSES && (de = readdir(d));) {
        size_t l = strlen(de->d_name);
        if (l < 5 || strcasecmp(de->d_name + l - 4, ".txt")) continue;
        snprintf(e[n].path, sizeof(e[n].path), "%s/%s", COURSES_DIR, de->d_name);
        snprintf(e[n].name, sizeof(e[n].name), "%.*s", (int)(l - 4), de->d_name);
        FILE *f = fopen(e[n].path, "r");
        if (!f) continue;
        char line[160];
        for (int k = 0; k < 6 && fgets(line, sizeof(line), f); k++)
            if (!strncmp(line, "# name: ", 8)) {
                line[strcspn(line, "\r\n")] = 0;
                if (line[8]) snprintf(e[n].name, sizeof(e[n].name), "%s", line + 8);
                break;
            }
        fclose(f);
        n++;
    }
    closedir(d);
    qsort(e, n, sizeof(e[0]), course_cmp);
    for (int i = 0; i < n; i++) {
        memcpy(names[i], e[i].name, CORE_COURSE_NAME);
        memcpy(paths[i], e[i].path, CORE_COURSE_PATH);
    }
    return n;
}

/* The goggles' camera: 0 off, 1 in a small window over the drone's video, 2 the other way round (an add-on asks for that).
   g3vidhook.so in dji_media_server does it, by what this file says while it exists (see g3vid.sh). Off when ghostgates
   starts and ends, so it never outlives the menu. */
#define PIP_FILE G3DIR "/pip"
static int pip(int set) {
    static int now; /* asked many times a second by the menu */
    if (set < 0 || (set == now && set)) return now;
    if (set) {
        FILE *f = fopen(PIP_FILE ".new", "w"); /* put in place whole, the hook may read it any moment */
        if (!f || fprintf(f, "%d\n", set) < 0 || fclose(f) || rename(PIP_FILE ".new", PIP_FILE)) {
            printf("pip: cannot write %s: %s\n", PIP_FILE, strerror(errno));
            return now;
        }
    } else remove(PIP_FILE);
    now = set;
    printf("pip: goggles camera %s\n", set == 2 ? "full screen" : set ? "in the small window" : "off");
    return now;
}

/* VIDEO SYNC from the goggles menu, kept from flight to flight */
#define SYNC_FILE G3DIR "/sync.txt"
static void sync_save(int ms) {
    FILE *f = fopen(SYNC_FILE, "w");
    if (!f) { printf("ghostgates: cannot write %s\n", SYNC_FILE); return; }
    fprintf(f, "%d\n", ms), fclose(f);
}
static int sync_load(void) {
    FILE *f = fopen(SYNC_FILE, "r");
    int ms = 0;
    if (!f) return 80;
    if (fscanf(f, "%d", &ms) != 1 || ms < 0 || ms > 250) ms = 80;
    fclose(f);
    return ms;
}

/* The core draws into ordinary (cached) memory, then the frame is copied to the display buffer: the display
   buffers are very slow to read, and anti-aliased drawing reads every pixel it blends into. Each drawing thread
   copies the rows it has just drawn. Per display buffer and row, the x range it holds drawing in (x0 > x1: none);
   only that and this frame's range are copied, the rest of each buffer stays zero. */
static uint32_t *g_fbpx[NBUF], *g_work;
static int16_t fbx0[NBUF][H], fbx1[NBUF][H];
static int g_cur;
static void copy_rows(int ya, int yb) {
    static int bad_logged;
    const int16_t *d0, *d1;
    core_dirty(&d0, &d1);
    for (int y = ya; y < yb; y++) {
        int a0 = d0[y] < fbx0[g_cur][y] ? d0[y] : fbx0[g_cur][y], a1 = d1[y] > fbx1[g_cur][y] ? d1[y] : fbx1[g_cur][y];
        /* the drawing code keeps its ranges on screen; if one ever isn't, copy what is on the row
           (never from outside the buffers) and say so once */
        if (a0 <= a1 && (a0 < 0 || a1 > W - 1)) {
            if (!bad_logged++) printf("ghostgates: BUG: drawn range x %d..%d on row %d is off the screen (clamped; logged once)\n", a0, a1, y);
            if (a0 < 0) a0 = 0;
            if (a1 > W - 1) a1 = W - 1;
        }
        if (a0 <= a1) memcpy(g_fbpx[g_cur] + y * W + a0, g_work + y * W + a0, (size_t)(a1 - a0 + 1) * 4);
        fbx0[g_cur][y] = d0[y], fbx1[g_cur][y] = d1[y];
    }
}

static duss_hal_device_desc_t g_devs[] = {
    {"/dev/dji_display", duss_hal_attach_disp, duss_hal_detach_disp, 0},
    {"/dev/ion", duss_hal_attach_ion_mem, duss_hal_detach_ion_mem, 0},
    {0, 0, 0, 0},
};

int main(int argc, char **argv) {
    setvbuf(stdout, 0, _IOLBF, 4096);
    if (argc > 1 && !strcmp(argv[1], "cmd")) return send_cmd(argc, argv);
    helpers_start();
    /* seconds to run; 0 = no limit, until QUIT AR in the goggles menu (or a kill). The app uses 0 (2026-12-12). */
    double secs = argc > 1 ? atof(argv[1]) : 120;
    if (secs <= 0) secs = 1e18;
    if (secs < 1e17) printf("ghostgates: runs for %.0f s\n", secs);
    else printf("ghostgates: runs until QUIT AR in the goggles menu (no time limit)\n");
    float f = argc > 2 && atof(argv[2]) > 0 ? (float)atof(argv[2]) : 814.f;
    double delay = (argc > 3 && argv[3][0] ? atof(argv[3]) : sync_load()) / 1000.0;
    g_testpat = getenv("GHOSTGATES_TEST") && atoi(getenv("GHOSTGATES_TEST")) > 0;
    int bench = getenv("GHOSTGATES_BENCH") && atoi(getenv("GHOSTGATES_BENCH")) > 0;
    int posfilter = !(getenv("GHOSTGATES_POSFILTER") && !atoi(getenv("GHOSTGATES_POSFILTER")));
    const char *course = getenv("GHOSTGATES_COURSE") ? getenv("GHOSTGATES_COURSE")
                       : bench ? G3DIR "/bench_course.txt" : G3DIR "/course.txt";
    if (!(getenv("GHOSTGATES_BEEPS") && !atoi(getenv("GHOSTGATES_BEEPS")))) core_beep = buzz;
    core_pip = pip;
    core_sync_save = sync_save;
    core_write = write_later;
    core_courses = courses;
    pip(0);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);

    int ts = bind_abstract("ghostgates"), cs = bind_abstract("ghostgatescmd");
    if (ts < 0 || cs < 0) return 1;

    /* flight recorder */
    double t0 = now_s();
    g_rec_t0 = t0;
    mkdir(G3DIR "/flights", 0755);
    char rp[160];
    time_t wall = time(0);
    struct tm lt;
    localtime_r(&wall, &lt);
    snprintf(rp, sizeof(rp), "%04d%02d%02d-%02d%02d%02d%s.g3r", lt.tm_year + 1900, lt.tm_mon + 1,
             lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec, bench ? "-bench" : "");
    g_rec = gg_flight_open(&g_flight, G3DIR "/flights", rp) == 0 ? funopen(0, 0, rec_write, 0, 0) : 0;
    if (!g_rec) fprintf(stderr, "ghostgates: recording unavailable: %s\n", strerror(errno));
    if (g_rec) setvbuf(g_rec, 0, _IOFBF, 32768);
    int jobs_on = !pthread_create(&g_job_th, 0, job_thread, 0);
    if (!jobs_on) { printf("FAIL file thread\n"); return 1; }
    if (g_rec) fprintf(g_rec, "# ghostgates flight v1 f %.0f delay %.0f bench %d posfilter %d arena diameter\n",
                       f, delay * 1000, bench, posfilter);
    g_status_path = G3DIR "/status.txt";
    g_results_path = bench ? G3DIR "/results-bench.txt" : G3DIR "/results.txt";
    static char session[24];
    snprintf(session, sizeof(session), "%04d%02d%02d-%02d%02d%02d", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
             lt.tm_hour, lt.tm_min, lt.tm_sec);
    g_session = session;
    core_init(course, bench, posfilter, f, delay);

    duss_hal_obj_handle_t dev = 0;
    duss_disp_instance_handle_t *inst = 0;
    uint64_t unknown = 0;
    int8_t plane = 6;
    duss_result_t r;
    if ((r = duss_hal_initialize(g_devs)) || (r = duss_hal_device_open("/dev/dji_display", &unknown, &dev))) {
        printf("FAIL hal/device %d\n", r);
        return 1;
    }
    if ((r = duss_hal_display_open(dev, &inst, 0))) { printf("FAIL display_open %d\n", r); return 1; }
    if ((r = duss_hal_display_aquire_plane(inst, 6, &plane)) || plane != 6) {
        printf("FAIL plane 6 (%d, got %d): is dji_arhome stopped?\n", r, plane);
        duss_hal_device_close(dev);
        return 2;
    }
    duss_disp_plane_blending_t bl;
    memset(&bl, 0, sizeof(bl));
    bl.is_enable = 1;
    bl.glb_alpha_val = 255;
    bl.order = 1;
    duss_hal_display_plane_blending_set(inst, plane, &bl);
    fb_mem_init();
    void *fb[NBUF];
    uint32_t **px = g_fbpx;
    for (int i = 0; i < NBUF; i++) {
        fb[i] = calloc(1, G3_FB_STRUCT_SIZE);
        px[i] = fb_mem_alloc_with_info(0, W, H, G3_PIXFMT_BGRA, 0x100, 1, 0, fb[i]);
        if (!px[i]) { printf("FAIL fb alloc\n"); g_stop = 1; break; }
        memset(px[i], 0, W * H * 4);
    }
    uint32_t *work = g_work = malloc((size_t)W * H * 4);
    for (int i = 0; i < NBUF; i++) for (int y = 0; y < H; y++) fbx0[i][y] = W, fbx1[i][y] = -1;
    if (!work) { printf("FAIL work buffer alloc\n"); g_stop = 1; }
    printf("ghostgates: plane 6, f %.0f px/rad, delay %.0f ms%s, controls: goggles menu (double press back) and the app, recording %s\n", f, delay * 1000,
           bench ? " (BENCH: no GPS, fixed origin)" : "", g_rec ? rp : "(failed)");

    keys_scan(now_s());
    pthread_t tele_th;
    if (pthread_create(&tele_th, 0, tele_thread, (void *)(intptr_t)ts)) { printf("FAIL telemetry thread\n"); g_stop = 1; tele_th = 0; }
    printf("ghostgates: %ld CPU cores; drone data and files have their own threads\n", sysconf(_SC_NPROCESSORS_ONLN));
    if (!g_stop) core_rows = copy_rows;
    float autodrop = getenv("GHOSTGATES_AUTODROP") ? (float)atof(getenv("GHOSTGATES_AUTODROP")) : 0;
    double last = t0, last_st = t0;
    int frames = 0;
    double draw_sum = 0, draw_max = 0, push_sum = 0; /* frame timing, logged every 2 s */
    double tb = 0, in_s = 0, dr_s = 0, pu_s = 0, lo_s = 0; /* where the last frame's time went */
    while (!g_stop && now_s() - t0 < secs) {
        double ta = now_s();
        if (tb > 0 && ta - tb > 0.04)
            printf("ghostgates: picture held for %.0f ms: messages+buttons %.0f, draw %.0f, push %.0f, log+status %.0f, sleep %.0f\n", (ta - tb) * 1000,
                   in_s * 1000, dr_s * 1000, pu_s * 1000, lo_s * 1000, (ta - tb - in_s - dr_s - pu_s - lo_s) * 1000);
        tb = ta;
        tele_poll();
        cmd_poll(cs);
        double t = now_s();
        if (autodrop > 0 && t - t0 > 5 && g_fc_n > 0) {
            char m[32];
            snprintf(m, sizeof(m), "drop %.0f", autodrop);
            core_cmd(t, m);
            autodrop = 0;
        }
        keys_poll(t);
        double td0 = now_s();
        core_frame(t, work);
        double td1 = now_s();
        tune_threads((td1 - td0) * 1000);
        keys_grab(core_menu_open()); /* the menu may have closed itself (idle) while drawing */
        if (core_quit()) { printf("ghostgates: quit from the goggles menu\n"); g_stop = 1; }
        duss_hal_mem_sync(G3_FB_MEM_HANDLE(fb[g_cur]), 0);
        duss_hal_display_push_frame(inst, plane, fb[g_cur]);
        double td2 = now_s();
        draw_sum += td1 - td0, push_sum += td2 - td1;
        if (td1 - td0 > draw_max) draw_max = td1 - td0;
        g_cur = (g_cur + 1) % NBUF;
        frames++;
        if (t - last_st >= 0.5) { core_status(t); last_st = t; }
        if (t - last >= 2.0) {
            core_log(t, frames / (t - last));
            if (frames) printf("ghostgates: frame time: draw+copy %.1f ms (max %.1f), sync+push %.1f ms\n", draw_sum * 1000 / frames,
                               draw_max * 1000, push_sum * 1000 / frames);
            draw_sum = push_sum = draw_max = 0;
            if (g_rec) fflush(g_rec);
            frames = 0, last = t;
        }
        in_s = td0 - ta, dr_s = td1 - td0, pu_s = td2 - td1, lo_s = now_s() - td2;
        double spare = 0.0099 - (now_s() - t);
        if (spare > 0) usleep((useconds_t)(spare * 1e6));
    }
    keys_grab(0), dial_grab(0);
    for (int i = 0; i < NKEYDEV; i++) if (g_kfd[i] >= 0) close(g_kfd[i]);
    g_stop = 1;
    if (tele_th) pthread_join(tele_th, 0);
    if (px[g_cur]) {
        memset(px[g_cur], 0, W * H * 4);
        duss_hal_mem_sync(G3_FB_MEM_HANDLE(fb[g_cur]), 0);
        duss_hal_display_push_frame(inst, plane, fb[g_cur]);
    }
    usleep(100000);
    duss_hal_display_release_plane(inst, plane);
    ((duss_result_t(*)(duss_hal_obj_handle_t, duss_disp_instance_handle_t **))duss_hal_display_close)(dev, &inst);
    duss_hal_device_close(dev);
    free(work);
    if (g_rec) fclose(g_rec);
    pthread_mutex_lock(&g_job_mu);
    g_job_stop = 1;
    pthread_cond_signal(&g_job_cv);
    pthread_mutex_unlock(&g_job_mu);
    pthread_join(g_job_th, 0); /* the recording's last lines */
    gg_flight_close(&g_flight);
    remove(G3DIR "/status.txt");
    pip(0);
    printf("ghostgates: released plane 6, done\n");
    return 0;
}

#if defined(__has_include)
#if __has_include("addons/goggles.c")
#define GG_ADDONS 1
#include "addons/goggles.c"
#endif
#endif
#ifndef GG_ADDONS
static void addon_dial(double t, int down) { (void)t, (void)down; }
static void addon_dial_gone(void) {}
static void addon_shutter(double t, int down) { (void)t, (void)down; }
static int addon_real_view(double t) { (void)t; return 0; }
static void addon_msg(int id) { (void)id; }
#endif
