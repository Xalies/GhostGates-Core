/*
 * g3display: receive video frames from the PC app and show them on the goggles.
 * The reverse of g3cap: the PC captures its Three.js viewport as JPEG, sends it over ADB TCP,
 * and this binary decompresses and pushes each frame to DJI display plane 6.
 *
 *   g3display [-1]     -1 = exit after the first client disconnects
 *
 * Head tracking: reads the goggles' game rotation vector sensor and sends yaw/pitch/roll back
 * to the PC at ~100 Hz. If the sensor isn't available, display-only mode still works.
 *
 * Protocol (all messages): u32 BE payload length + u8 type + payload
 *   PC → goggles:
 *     0x01 FRAME   : JPEG image bytes (1920x1080 BGRA output expected)
 *     0x02 CONTROL : u8 operation (1=recenter, 2=quit, 3=headtrack), u8 enabled
 *   goggles → PC:
 *     0x81 INFO    : u16 LE width, u16 LE height, u8 version(1)
 *     0x82 POSE    : f32 LE yaw, f32 LE pitch, f32 LE roll, u8 active
 *
 * Port 43210.  Needs plane 6 free (stop dji_arhome first, as ghostgates.sh does).
 */
#include <errno.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "turbojpeg.h"
#include "g3hal.h"
#include "log_limits.h"

#define G3DIR "/data/local/tmp/ghostgates"
#define W 1920
#define H 1080
#define NBUF 3
#define PORT 43210
#define MAX_FRAME (2 << 20)
#define PROTO_VERSION 1

/* message types */
#define MSG_FRAME    0x01
#define MSG_CONTROL  0x02
#define MSG_INFO     0x81
#define MSG_POSE     0x82

/* control operations */
#define OP_RECENTER  1
#define OP_QUIT      2
#define OP_HEADTRACK 3

static volatile sig_atomic_t g_stop;
static void on_signal(int s) { (void)s; g_stop = 1; }

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* ---- network helpers ---- */

static int read_all(int fd, void *buf, size_t n) {
    uint8_t *p = buf;
    while (n > 0) {
        ssize_t r = read(fd, p, n);
        if (r <= 0) return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

static int send_msg(int fd, uint8_t type, const void *payload, uint32_t len) {
    uint8_t hdr[5];
    uint32_t total = len + 1;
    hdr[0] = (uint8_t)(total >> 24);
    hdr[1] = (uint8_t)(total >> 16);
    hdr[2] = (uint8_t)(total >> 8);
    hdr[3] = (uint8_t)(total);
    hdr[4] = type;
    if (write(fd, hdr, 5) != 5) return -1;
    if (len > 0 && payload) {
        const uint8_t *p = payload;
        size_t left = len;
        while (left > 0) {
            ssize_t w = write(fd, p, left);
            if (w <= 0) return -1;
            p += w;
            left -= (size_t)w;
        }
    }
    return 0;
}

static int send_info(int fd) {
    uint8_t buf[5];
    buf[0] = (uint8_t)(W);       buf[1] = (uint8_t)(W >> 8);
    buf[2] = (uint8_t)(H);       buf[3] = (uint8_t)(H >> 8);
    buf[4] = PROTO_VERSION;
    return send_msg(fd, MSG_INFO, buf, 5);
}

/* ---- head tracking ---- */

#ifdef G3_HAS_SENSOR
#include <android/sensor.h>
#include <android/looper.h>

typedef struct {
    int client;
    atomic_bool done;
    int active;
    float ref_yaw, ref_pitch, ref_roll;
    int has_ref;
    pthread_mutex_t mu;
} HeadTracker;

static float quat_yaw(const float *q) {
    float siny = 2.0f * (q[0] * q[2] + q[1] * q[3]);
    float cosy = 1.0f - 2.0f * (q[1] * q[1] + q[2] * q[2]);
    return atan2f(siny, cosy) * (180.0f / (float)M_PI);
}

static float quat_pitch(const float *q) {
    float sinp = 2.0f * (q[0] * q[1] - q[2] * q[3]);
    if (sinp > 1.0f) sinp = 1.0f;
    if (sinp < -1.0f) sinp = -1.0f;
    return asinf(sinp) * (180.0f / (float)M_PI);
}

static float quat_roll(const float *q) {
    float sinr = 2.0f * (q[0] * q[3] + q[1] * q[2]);
    float cosr = 1.0f - 2.0f * (q[1] * q[1] + q[3] * q[3]);
    return atan2f(sinr, cosr) * (180.0f / (float)M_PI);
}

static void *sensor_thread(void *arg) {
    HeadTracker *ht = arg;
    ASensorManager *mgr = ASensorManager_getInstanceForPackage("ghostgates");
    if (!mgr) { fprintf(stderr, "g3display: no sensor manager\n"); return NULL; }
    const ASensor *sensor = ASensorManager_getDefaultSensor(mgr, ASENSOR_TYPE_GAME_ROTATION_VECTOR);
    if (!sensor) sensor = ASensorManager_getDefaultSensor(mgr, ASENSOR_TYPE_ROTATION_VECTOR);
    if (!sensor) { fprintf(stderr, "g3display: no rotation sensor\n"); return NULL; }
    ALooper *looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
    ASensorEventQueue *queue = ASensorManager_createEventQueue(mgr, looper, 0, NULL, NULL);
    ASensorEventQueue_enableSensor(queue, sensor);
    ASensorEventQueue_setEventRate(queue, sensor, 10000); /* 10 ms = 100 Hz */
    fprintf(stderr, "g3display: head tracking sensor ready (%s)\n", ASensor_getName(sensor));

    uint8_t pose[5 + 13] = {0, 0, 0, 14, MSG_POSE};
    size_t sent = 0;
    while (!g_stop && !atomic_load(&ht->done)) {
        if (ALooper_pollOnce(50, NULL, NULL, NULL) < 0) continue;
        ASensorEvent ev;
        while (ASensorEventQueue_getEvents(queue, &ev, 1) > 0) {
            pthread_mutex_lock(&ht->mu);
            if (!ht->active) { pthread_mutex_unlock(&ht->mu); continue; }
            pthread_mutex_unlock(&ht->mu);

            /* ev.data[0..3] = x, y, z, w quaternion */
            float q[4] = { ev.data[3], ev.data[0], ev.data[1], ev.data[2] }; /* w,x,y,z */
            float yaw = quat_yaw(q), pitch = quat_pitch(q), roll = quat_roll(q);

            pthread_mutex_lock(&ht->mu);
            if (!ht->has_ref) {
                ht->ref_yaw = yaw;
                ht->ref_pitch = pitch;
                ht->ref_roll = roll;
                ht->has_ref = 1;
                pthread_mutex_unlock(&ht->mu);
                continue;
            }
            float ry = yaw - ht->ref_yaw, rp = pitch - ht->ref_pitch, rr = roll - ht->ref_roll;
            pthread_mutex_unlock(&ht->mu);

            /* Finish a partial record before replacing it with a newer pose. */
            if (!sent) {
                memcpy(pose + 5, &ry, 4);
                memcpy(pose + 9, &rp, 4);
                memcpy(pose + 13, &rr, 4);
                pose[17] = 1;
            }
            ssize_t n = send(ht->client, pose + sent, sizeof(pose) - sent, MSG_DONTWAIT | MSG_NOSIGNAL);
            if (n > 0) sent += (size_t)n;
            if (sent == sizeof(pose)) sent = 0;
        }
    }
    ASensorEventQueue_disableSensor(queue, sensor);
    ASensorManager_destroyEventQueue(mgr, queue);
    return NULL;
}
#endif /* G3_HAS_SENSOR */

/* ---- DJI display ---- */

static duss_hal_device_desc_t g_devs[] = {
    {"/dev/dji_display", duss_hal_attach_disp, duss_hal_detach_disp, 0},
    {"/dev/ion", duss_hal_attach_ion_mem, duss_hal_detach_ion_mem, 0},
    {0, 0, 0, 0},
};

/* ---- main ---- */

int main(int argc, char **argv) {
    gg_display_log_append(G3DIR);
    int oneshot = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-1")) oneshot = 1;
    }
    signal(SIGPIPE, SIG_IGN);
    struct sigaction stop = { .sa_handler = on_signal };
    sigemptyset(&stop.sa_mask);
    sigaction(SIGINT, &stop, NULL);
    sigaction(SIGTERM, &stop, NULL);
    sigaction(SIGHUP, &stop, NULL);

    /* init DJI display */
    duss_hal_obj_handle_t dev = 0;
    duss_disp_instance_handle_t *inst = 0;
    uint64_t unknown = 0;
    int8_t plane = 6;
    duss_result_t r;
    if ((r = duss_hal_initialize(g_devs)) || (r = duss_hal_device_open("/dev/dji_display", &unknown, &dev))) {
        fprintf(stderr, "g3display: HAL init failed (%d)\n", r);
        return 1;
    }
    if ((r = duss_hal_display_open(dev, &inst, 0))) {
        fprintf(stderr, "g3display: display_open failed (%d)\n", r);
        return 1;
    }
    if ((r = duss_hal_display_aquire_plane(inst, 6, &plane)) || plane != 6) {
        fprintf(stderr, "g3display: plane 6 busy (%d, got %d) — stop dji_arhome first\n", r, plane);
        duss_hal_device_close(dev);
        return 2;
    }
    duss_disp_plane_blending_t bl;
    memset(&bl, 0, sizeof(bl));
    bl.is_enable = 1;
    bl.glb_alpha_val = 255;
    bl.order = 2; /* above ghostgates' order=1, so we cover everything */
    duss_hal_display_plane_blending_set(inst, plane, &bl);
    fb_mem_init();

    void *fb[NBUF];
    uint32_t *px[NBUF];
    for (int i = 0; i < NBUF; i++) {
        fb[i] = calloc(1, G3_FB_STRUCT_SIZE);
        px[i] = fb_mem_alloc_with_info(0, W, H, G3_PIXFMT_BGRA, 0x100, 1, 0, fb[i]);
        if (!px[i]) { fprintf(stderr, "g3display: fb alloc failed\n"); return 1; }
        memset(px[i], 0, (size_t)W * H * 4);
    }
    /* show a black frame immediately so the user sees the takeover */
    duss_hal_mem_sync(G3_FB_MEM_HANDLE(fb[0]), 0);
    duss_hal_display_push_frame(inst, plane, fb[0]);

    tjhandle tj = tjInitDecompress();
    if (!tj) { fprintf(stderr, "g3display: jpeg init failed\n"); return 1; }
    uint8_t *msgbuf = malloc(MAX_FRAME + 8);
    int cur = 0;

    /* TCP server */
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(PORT),
                                .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        fprintf(stderr, "g3display: bind %d: %s\n", PORT, strerror(errno));
        return 1;
    }
    if (listen(srv, 1) < 0) {
        fprintf(stderr, "g3display: listen %d: %s\n", PORT, strerror(errno));
        close(srv);
        return 1;
    }
    fprintf(stderr, "g3display: listening on port %d\n", PORT);

    while (!g_stop) {
        struct pollfd listener = {srv, POLLIN, 0};
        int pending = poll(&listener, 1, 250);
        if (pending < 0 && errno != EINTR) break;
        if (pending <= 0 || g_stop) continue;
        struct sockaddr_in peer;
        socklen_t plen = sizeof(peer);
        int client = accept(srv, (struct sockaddr *)&peer, &plen);
        if (client < 0) { if (errno == EINTR) continue; break; }
        fprintf(stderr, "g3display: client connected\n");

        if (send_info(client) < 0) { close(client); if (oneshot) break; continue; }

#ifdef G3_HAS_SENSOR
        HeadTracker ht = { .client = client, .mu = PTHREAD_MUTEX_INITIALIZER };
        pthread_t sensor_th;
        int sensor_running = pthread_create(&sensor_th, NULL, sensor_thread, &ht) == 0;
#endif

        int frames = 0;
        double t_start = now_s(), t_log = t_start + 2, next_trim = t_start + 15;
        double t_decode = 0;

        while (!g_stop) {
            if (now_s() >= next_trim) {
                gg_limit_logs(G3DIR);
                next_trim = now_s() + 15;
            }
            /* read header: 4 byte length + 1 byte type */
            uint8_t hdr[5];
            if (read_all(client, hdr, 5) < 0) break;
            uint32_t len = ((uint32_t)hdr[0] << 24) | ((uint32_t)hdr[1] << 16) | ((uint32_t)hdr[2] << 8) | hdr[3];
            if (len < 1 || len > MAX_FRAME) {
                fprintf(stderr, "g3display: bad message length %u\n", len);
                break;
            }
            uint8_t type = hdr[4];
            uint32_t payload_len = len - 1;
            if (payload_len > 0) {
                if (read_all(client, msgbuf, payload_len) < 0) break;
            }

            if (type == MSG_FRAME && payload_len > 0) {
                double t0 = now_s();
                int jw = 0, jh = 0, subsamp = 0, cs = 0;
                if (tjDecompressHeader3(tj, msgbuf, payload_len, &jw, &jh, &subsamp, &cs) != 0) {
                    fprintf(stderr, "g3display: jpeg header: %s\n", tjGetErrorStr());
                    continue;
                }
                /* decompress directly to the framebuffer as BGRA */
                int dw = jw > W ? W : jw, dh = jh > H ? H : jh;
                /* if smaller than display, center it; first clear the buffer */
                uint32_t *dst = px[cur];
                if (dw < W || dh < H) memset(dst, 0, (size_t)W * H * 4);
                int xoff = (W - dw) / 2, yoff = (H - dh) / 2;
                uint8_t *start = (uint8_t *)dst + ((size_t)yoff * W + xoff) * 4;
                if (tjDecompress2(tj, msgbuf, payload_len, start, dw, W * 4, dh, TJPF_BGRA, TJFLAG_FASTDCT) != 0) {
                    fprintf(stderr, "g3display: jpeg decode: %s\n", tjGetErrorStr());
                    continue;
                }
                duss_hal_mem_sync(G3_FB_MEM_HANDLE(fb[cur]), 0);
                duss_hal_display_push_frame(inst, plane, fb[cur]);
                cur = (cur + 1) % NBUF;
                frames++;
                t_decode += now_s() - t0;

                if (now_s() > t_log) {
                    double elapsed = now_s() - t_start;
                    fprintf(stderr, "g3display: %d frames, %.1f fps, decode avg %.1f ms\n",
                            frames, frames / elapsed, t_decode * 1000 / frames);
                    t_log = now_s() + 5;
                }
            } else if (type == MSG_CONTROL && payload_len >= 2) {
                uint8_t op = msgbuf[0];
                if (op == OP_QUIT) {
                    fprintf(stderr, "g3display: quit requested\n");
                    g_stop = 1;
                    break;
                }
#ifdef G3_HAS_SENSOR
                if (op == OP_HEADTRACK) {
                    uint8_t enabled = msgbuf[1];
                    pthread_mutex_lock(&ht.mu);
                    ht.active = enabled;
                    if (enabled) ht.has_ref = 0;
                    pthread_mutex_unlock(&ht.mu);
                    fprintf(stderr, "g3display: head tracking %s\n", enabled ? "on" : "off");
                }
                if (op == OP_RECENTER) {
                    pthread_mutex_lock(&ht.mu);
                    ht.has_ref = 0;
                    pthread_mutex_unlock(&ht.mu);
                    fprintf(stderr, "g3display: recentered\n");
                }
#endif
            }
        }

#ifdef G3_HAS_SENSOR
        atomic_store(&ht.done, 1);
        if (sensor_running) pthread_join(sensor_th, NULL);
        pthread_mutex_destroy(&ht.mu);
#endif
        close(client);
        fprintf(stderr, "g3display: client disconnected (%d frames)\n", frames);
        if (oneshot) break;
    }

    close(srv);
    /* clear the display */
    memset(px[cur], 0, (size_t)W * H * 4);
    duss_hal_mem_sync(G3_FB_MEM_HANDLE(fb[cur]), 0);
    duss_hal_display_push_frame(inst, plane, fb[cur]);
    usleep(100000);

    duss_hal_display_release_plane(inst, plane);
    ((duss_result_t(*)(duss_hal_obj_handle_t, duss_disp_instance_handle_t **))duss_hal_display_close)(dev, &inst);
    duss_hal_device_close(dev);
    tjDestroy(tj);
    free(msgbuf);
    fprintf(stderr, "g3display: done\n");
    gg_limit_logs(G3DIR);
    return 0;
}
