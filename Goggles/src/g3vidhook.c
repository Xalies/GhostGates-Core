// g3vidhook.so: the drone's live video for the GhostGates app (and any adb client), LD_PRELOAD into dji_media_server.
// DJI's wireless decoder (libwl_codec) has a debug dump of the stream as received: it is on when
// access("/etc/dump_vdec_stream_enable") succeeds at decoder creation, and writes one fwrite per frame to
// /blackbox/wl/wl_dump_*.bin. This hook answers that access() with 0 and takes the dump file over:
//   G3VID_OUT=tcp  (default) frames are served on 127.0.0.1:G3VID_PORT (43211) as raw H.265 Annex-B; nothing
//                  is written to storage (/blackbox is ~97% full)
//   G3VID_OUT=file frames go to G3VID_DIR/<DJI's file name>, capped at G3VID_CAP bytes (default 150 MB)
// The stream (O4, measured 2026-12-12): H.265 Main, 1832x1032, 30 fps, ~20 Mbit/s, camera only (no HUD/AR).
// It has no keyframes: it refreshes gradually, and repeats VPS/SPS/PPS only after a (re)start. So:
//  - the latest parameter sets are kept and sent to each new viewer first;
//  - when a viewer joins, the wireless receive is paused and resumed (duss_wl_recv_off/on, the calls
//    WlVdecSource::resetCodecModule makes; ~43 ms), after which the drone restarts the stream cleanly
//    (IDR + parameter sets). Without it a mid-stream joiner keeps stale blocks wherever the picture is still.
//    G3VID_RESYNC=0 turns that off.
// DJI's decoder thread never waits on us: frames are copied into a queue and a sender thread writes them;
// if the viewer falls behind, the queue is emptied and sending restarts from the parameter sets.
// Everything is logged to G3VID_DIR/hook.log (default /data/local/tmp/ghostgates). Started by g3vid.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static const char *FLAG = "/etc/dump_vdec_stream_enable";
static char g_dir[200] = "/data/local/tmp/ghostgates";
static long long g_cap = 150LL << 20;
static int g_tcp = 1, g_port = 43211;
static int g_log = -1;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

#define MAXF 8
static struct { FILE *f; long long bytes, calls, dropped; double t0, tlast; long long blast; } g_f[MAXF];

// frame queue (tcp mode)
#define QN 32
#define QBYTES (4 << 20)
static struct { unsigned char *p; size_t n; double t; } g_q[QN];
static int g_qh, g_qt, g_qcount; static size_t g_qbytes;
static pthread_cond_t g_qcv = PTHREAD_COND_INITIALIZER;
static int g_client = -1, g_need_vps = 1;
static long long g_sent, g_sentb, g_qdrops, g_skipped;

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static void logf_(const char *fmt, ...) {
  if (g_log < 0) return;
  char b[600]; struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
  struct tm tm; localtime_r(&ts.tv_sec, &tm);
  int n = snprintf(b, sizeof b, "%02d:%02d:%02d.%03ld [%d] ", tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec / 1000000, gettid());
  va_list ap; va_start(ap, fmt); n += vsnprintf(b + n, sizeof b - n, fmt, ap); va_end(ap);
  if (n > (int)sizeof b - 2) n = sizeof b - 2;
  b[n++] = '\n'; write(g_log, b, n);
}

// The stream repeats VPS/SPS/PPS only in bursts (stream start, recoveries), so the latest set is kept and
// sent to each new viewer first; the picture then builds up as DJI's gradual refresh sweeps through it.
static unsigned char g_ps[1024]; static size_t g_psn;
static void grab_params(const unsigned char *b, size_t n) { // called with g_mu held
  if (n > 800) n = 800;
  size_t s0 = 0, e = 0; int seen = 0;
  for (size_t i = 0; i + 4 < n; i++) {
    if (!(b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1)) continue;
    size_t st = (i > 0 && b[i - 1] == 0) ? i - 1 : i;
    int t = (b[i + 3] >> 1) & 0x3f;
    if (seen && t != 33 && t != 34) { e = st; break; }   // first NAL after the parameter sets
    if (t == 32 && !seen) { s0 = st; seen = 1; }
  }
  if (seen && e > s0 && e - s0 <= sizeof g_ps) {
    if (e - s0 != g_psn || memcmp(g_ps, b + s0, e - s0)) logf_("parameter sets updated: %zu B", e - s0);
    memcpy(g_ps, b + s0, e - s0); g_psn = e - s0;
  }
}

static void q_clear(void) { while (g_qcount) { free(g_q[g_qh].p); g_qbytes -= g_q[g_qh].n; g_qh = (g_qh + 1) % QN; g_qcount--; } }

static void q_push(const void *buf, size_t len) { // called with g_mu held, from DJI's thread
  if (g_client < 0) return;
  if (g_need_vps) { // new viewer (or after a drop): parameter sets first, then this frame onwards
    if (!g_psn) { g_skipped++; return; }
    unsigned char *pp = malloc(g_psn); if (!pp) return;
    memcpy(pp, g_ps, g_psn);
    g_q[g_qt].p = pp; g_q[g_qt].n = g_psn; g_q[g_qt].t = now(); g_qt = (g_qt + 1) % QN; g_qcount++; g_qbytes += g_psn;
    g_need_vps = 0; logf_("viewer: sent cached parameter sets (%zu B), starting now, %lld skipped", g_psn, g_skipped); g_skipped = 0;
  }
  if (g_qcount == QN || g_qbytes + len > QBYTES) {
    g_qdrops += g_qcount; logf_("viewer behind: dropped %d queued frames, restarting from the parameter sets", g_qcount);
    q_clear(); g_need_vps = 1; return;
  }
  unsigned char *p = malloc(len); if (!p) return;
  memcpy(p, buf, len);
  g_q[g_qt].p = p; g_q[g_qt].n = len; g_q[g_qt].t = now(); g_qt = (g_qt + 1) % QN; g_qcount++; g_qbytes += len;
  pthread_cond_signal(&g_qcv);
}

// DJI's wireless receive handle, caught when the video source starts receiving (libOmxWlVdecSource calls
// duss_wl_recv_on/off through its import table). A viewer joining mid-stream gets a picture with stale
// blocks (DJI's stream refreshes gradually, no keyframes), so on join we pause and resume the receive the
// way WlVdecSource::resetCodecModule does, to make DJI restart the stream cleanly. G3VID_RESYNC=0 disables.
static void *g_wlh; static int g_resync = 1;
static int (*real_recv_on)(void *), (*real_recv_off)(void *);
int duss_wl_recv_on(void *h) {
  if (!real_recv_on) real_recv_on = dlsym(RTLD_NEXT, "duss_wl_recv_on");
  int r = real_recv_on(h); logf_("duss_wl_recv_on(%p) -> %d", h, r);
  if (r == 0) g_wlh = h;
  return r;
}
int duss_wl_recv_off(void *h) {
  if (!real_recv_off) real_recv_off = dlsym(RTLD_NEXT, "duss_wl_recv_off");
  int r = real_recv_off(h); logf_("duss_wl_recv_off(%p) -> %d", h, r);
  if (h == g_wlh) g_wlh = NULL;
  return r;
}
static void resync(void) {
  void *h = g_wlh;
  if (!g_resync || !h) { logf_("resync: skipped (enabled %d, handle %p)", g_resync, h); return; }
  if (!real_recv_on) real_recv_on = dlsym(RTLD_NEXT, "duss_wl_recv_on");
  if (!real_recv_off) real_recv_off = dlsym(RTLD_NEXT, "duss_wl_recv_off");
  double t = now();
  int a = real_recv_off(h); usleep(30000); int b = real_recv_on(h);
  logf_("resync: recv_off -> %d, recv_on -> %d (%.0f ms)", a, b, (now() - t) * 1000);
}

static void *sender(void *arg) {
  (void)arg;
  int ls = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), one = 1;
  setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(g_port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
  if (bind(ls, (void *)&a, sizeof a) || listen(ls, 2)) { logf_("tcp: bind/listen on %d failed: errno %d", g_port, errno); return NULL; }
  logf_("tcp: serving frames on 127.0.0.1:%d", g_port);
  for (;;) {
    int c = accept4(ls, NULL, NULL, SOCK_CLOEXEC);
    if (c < 0) { usleep(100000); continue; }
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    pthread_mutex_lock(&g_mu);
    q_clear(); g_client = c; g_need_vps = 1; g_sent = g_sentb = g_qdrops = g_skipped = 0;
    pthread_mutex_unlock(&g_mu);
    logf_("viewer connected (fd %d)", c);
    resync();
    double t0 = now(), tl = t0; long long lsent = 0, lb = 0; double lagsum = 0, lagmax = 0;
    for (;;) {
      pthread_mutex_lock(&g_mu);
      while (!g_qcount) {
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_sec += 1;
        pthread_cond_timedwait(&g_qcv, &g_mu, &ts);
        if (!g_qcount) break;
      }
      unsigned char *p = NULL; size_t n = 0; double tq = 0;
      if (g_qcount) { p = g_q[g_qh].p; n = g_q[g_qh].n; tq = g_q[g_qh].t; g_qh = (g_qh + 1) % QN; g_qcount--; g_qbytes -= n; }
      pthread_mutex_unlock(&g_mu);
      int bad = 0;
      if (p) {
        size_t o = 0;
        while (o < n) { ssize_t w = send(c, p + o, n - o, MSG_NOSIGNAL); if (w <= 0) { if (w < 0 && errno == EINTR) continue; bad = 1; break; } o += w; }
        free(p);
        if (!bad) { double lag = now() - tq; lagsum += lag; if (lag > lagmax) lagmax = lag; g_sent++; g_sentb += n; }
      } else { // nothing for a second: is the viewer still there?
        char x; ssize_t r = recv(c, &x, 1, MSG_DONTWAIT);
        if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) bad = 1;
      }
      double t = now();
      if (t - tl >= 2.0) {
        long long fs = g_sent - lsent;
        logf_("viewer: %.1f fps, %.2f Mbit/s, send lag avg %.1f ms max %.1f ms, queue %d, dropped %lld, skipped %lld",
              fs / (t - tl), (g_sentb - lb) * 8 / (t - tl) / 1e6, fs ? lagsum / fs * 1000 : 0, lagmax * 1000, g_qcount, g_qdrops, g_skipped);
        tl = t; lsent = g_sent; lb = g_sentb; lagsum = lagmax = 0;
      }
      if (bad) break;
    }
    pthread_mutex_lock(&g_mu); g_client = -1; q_clear(); pthread_mutex_unlock(&g_mu);
    close(c);
    logf_("viewer gone after %.1f s: %lld frames, %lld B, dropped %lld", now() - t0, g_sent, g_sentb, g_qdrops);
  }
  return NULL;
}

__attribute__((constructor)) static void init(void) {
  const char *d = getenv("G3VID_DIR"); if (d && *d) snprintf(g_dir, sizeof g_dir, "%s", d);
  const char *c = getenv("G3VID_CAP"); if (c && *c) g_cap = atoll(c);
  const char *o = getenv("G3VID_OUT"); if (o && strcmp(o, "file") == 0) g_tcp = 0;
  const char *rs = getenv("G3VID_RESYNC"); if (rs && *rs) g_resync = atoi(rs);
  const char *pp = getenv("G3VID_PORT"); if (pp && *pp) g_port = atoi(pp);
  char p[260]; snprintf(p, sizeof p, "%s/hook.log", g_dir);
  g_log = open(p, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
  logf_("g3vidhook loaded in pid %d, out %s, dir %s, cap %lld, port %d, resync %d", getpid(), g_tcp ? "tcp" : "file", g_dir, g_cap, g_port, g_resync);
}

static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static void start_sender(void) { pthread_t t; if (pthread_create(&t, NULL, sender, NULL) == 0) pthread_detach(t); }

int access(const char *path, int mode) {
  static int (*real)(const char *, int);
  if (!real) real = dlsym(RTLD_NEXT, "access");
  if (path && strcmp(path, FLAG) == 0) { logf_("access(%s) -> 0 (dump enabled)", path); return 0; }
  if (path && strncmp(path, "/etc/dump_", 10) == 0) {
    int r = real(path, mode); logf_("access(%s) -> %d (left alone)", path, r); return r;
  }
  return real(path, mode);
}

// ---- pipelines for the goggles camera PiP (see "Goggles camera PiP" below) ----
// The camera pipeline replaces DJI's secondary live view pipeline (the drone's Vision Assist stream, which
// fills the same top-left window): the goggles' left camera (the stream Real View shows, 1280x720), scaled
// to 640x360 by DJI's camera_2d scaler (the one its phone stream uses), into the channel the window reads.
// 640x360 is a must: the blender's compositor drops any other size ("Inavlid subframe"). Do not use DJI's GDC
// here: without Real View's sync settings it aborts the media server ("rmlsync channel attr is not enabled").
// The channel carries the left and the right camera in turn: without DJI's filter the picture jumps between the two, which
// was a flicker once it filled the screen (2026-12-13). The names are the ones DJI's own recorder asks for.
static const char PIP_CAM_PIPE[] = "{\"Edges\":[{\"fromNode\":0,\"fromPort\":0,\"toNode\":1,\"toPort\":0},{\"fromNode\":1,\"fromPort\":1,\"toNode\":2,\"toPort\":0}],\"Nodes\":[{\"name\":\"OMX.dji.video_reader.dcfb.mdc\",\"nodeId\":0,\"parameter\":{\"threadPriority\":3,\"portDef\":[{\"colorFormat\":\"YUV420SP\",\"height\":720,\"portIndex\":0,\"bufferCount\":8,\"width\":1280}],\"url\":\"{\\\"channel_id\\\":0,\\\"device\\\":\\\"dev_zv902\\\",\\\"name\\\":\\\"channel_zv902\\\",\\\"type\\\":0,\\\"container_enable\\\":false,\\\"wlmt_enable\\\":false,\\\"dcam_filter_enable\\\":true,\\\"dcam_filter_name\\\":\\\"HI556_LEFT|OV5675_LEFT\\\"}\"},\"role\":\"source\"},{\"name\":\"OMX.dji.camera_2d.yuv\",\"nodeId\":1,\"parameter\":{\"threadPriority\":3,\"portDef\":[{\"colorFormat\":\"YUV420SP\",\"height\":720,\"portIndex\":0,\"width\":1280,\"bufferCount\":5},{\"colorFormat\":\"YUV420SP\",\"height\":360,\"portIndex\":1,\"width\":640,\"bufferCount\":7}]},\"role\":\"filter\"},{\"name\":\"OMX.dji.iv_renderer.yuv.mdc_sender\",\"nodeId\":2,\"parameter\":{\"threadPriority\":3,\"portDef\":[{\"colorFormat\":\"YUV420SP\",\"height\":360,\"portIndex\":0,\"width\":640,\"bufferCount\":7}],\"url\":\"{\\\"channel_id\\\":1,\\\"device\\\":\\\"local_mdc\\\",\\\"name\\\":\\\"secondary_liveview_chn\\\",\\\"type\\\":0,\\\"dfb_format_check\\\":true}\"},\"role\":\"sink\"}]}";
// The main pipeline is DJI's own file with one value changed: its window input must not expect the drone's
// frame metadata, which camera frames lack ("Get empty extra data from buffer" and nothing drawn otherwise).
#define META_ON  "wl_meta_append_enable\\\":true"
#define META_OFF "wl_meta_append_enable\\\":false"
static char *slurp(FILE *f, size_t *n) {
  size_t cap = 1 << 16, len = 0; char *b = malloc(cap + 1);
  if (!b) return NULL;
  for (size_t r; (r = fread(b + len, 1, cap - len, f)) > 0;) {
    len += r;
    if (len == cap) { char *nb = realloc(b, cap * 2 + 1); if (!nb) { free(b); return NULL; } b = nb; cap *= 2; }
  }
  b[len] = 0; *n = len; return b; // the loop ends with len < cap: room for len + 2 bytes
}
static char *g_pipe_mem[8]; // fmemopen keeps using the buffer: keep the patched texts (DJI loads few pipelines)
static FILE *mem_file(char *b, size_t n, const char *what) {
  FILE *f = fmemopen(b, n, "r");
  if (!f) { logf_("pipeline %s: fmemopen failed (errno %d)", what, errno); free(b); return NULL; }
  for (int i = 0; i < 8; i++) if (!g_pipe_mem[i]) { g_pipe_mem[i] = b; return f; }
  return f; // more than 8 loads: the buffer simply stays allocated
}

FILE *fopen(const char *path, const char *mode) {
  static FILE *(*real)(const char *, const char *);
  if (!real) real = dlsym(RTLD_NEXT, "fopen");
  if (path && strncmp(path, "/system/etc/", 12) == 0 && strstr(path, ".json") && mode && mode[0] == 'r') {
    // DJI's media pipelines are JSON files read through std::ifstream (-> fopen); every load is logged, to see
    // when DJI (re)builds which pipeline. A file of the same name in G3VID_DIR/pipe/ wins (for experiments).
    const char *name = path + 12;
    char alt[400];
    snprintf(alt, sizeof alt, "%s/pipe/%s", g_dir, name);
    FILE *f = real(alt, mode);
    if (f) { logf_("pipeline %s -> test copy %s", path, alt); return f; }
    if (!strcmp(name, "secondary_liveview_pipe.json")) {
      size_t n = sizeof PIP_CAM_PIPE - 1; char *b = malloc(n + 1);
      if (b && (memcpy(b, PIP_CAM_PIPE, n + 1), (f = mem_file(b, n, name)))) {
        logf_("pipeline %s -> goggles camera for the PiP (%zu bytes)", path, n);
        return f;
      }
    } else if (!strcmp(name, "latency_first_lvpipe.json") && (f = real(path, mode))) {
      size_t n = 0; char *b = slurp(f, &n), *c = b ? strstr(b, "secondary_liveview_chn") : NULL;
      char *m = c ? strstr(c, META_ON) : NULL;
      fclose(f);
      if (m && (!strchr(c, '\n') || m < strchr(c, '\n'))) { // the same line: the window's own input node
        // "false" is one byte longer: move the rest (and the NUL) up first; slurp leaves room for it
        memmove(m + sizeof META_OFF - 1, m + sizeof META_ON - 1, n - (m - b) - (sizeof META_ON - 1) + 1);
        memcpy(m, META_OFF, sizeof META_OFF - 1);
        n++;
        if ((f = mem_file(b, n, name))) { logf_("pipeline %s -> PiP input without frame metadata", path); return f; }
      } else {
        logf_("pipeline %s: PiP input not found (other firmware?): stock, the PiP may show nothing", path);
        free(b);
      }
      f = real(path, mode);
      logf_("pipeline %s (stock)%s", path, f ? "" : " open failed");
      return f;
    }
    f = real(path, mode);
    logf_("pipeline %s (stock)%s", path, f ? "" : " open failed");
    return f;
  }
  if (!path || !strstr(path, "wl_dump")) return real(path, mode);
  const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
  char np[400];
  if (g_tcp) snprintf(np, sizeof np, "/dev/null"); else snprintf(np, sizeof np, "%s/%s", g_dir, base);
  FILE *f = real(np, mode);
  logf_("fopen(%s, %s) -> %s: %p (errno %d)", path, mode, np, (void *)f, f ? 0 : errno);
  if (f) {
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < MAXF; i++) if (!g_f[i].f) { memset(&g_f[i], 0, sizeof g_f[i]); g_f[i].f = f; g_f[i].t0 = g_f[i].tlast = now(); break; }
    pthread_mutex_unlock(&g_mu);
    if (g_tcp) pthread_once(&g_once, start_sender);
  }
  return f;
}

static int slot(FILE *f) { for (int i = 0; i < MAXF; i++) if (g_f[i].f == f) return i; return -1; }

size_t fwrite(const void *buf, size_t sz, size_t n, FILE *f) {
  static size_t (*real)(const void *, size_t, size_t, FILE *);
  if (!real) real = dlsym(RTLD_NEXT, "fwrite");
  int i = slot(f);
  if (i < 0) return real(buf, sz, n, f);
  size_t len = sz * n;
  pthread_mutex_lock(&g_mu);
  g_f[i].calls++;
  if (g_f[i].calls <= 5) {
    char hx[3 * 24 + 1] = ""; const unsigned char *b = buf;
    for (size_t k = 0; k < len && k < 24; k++) sprintf(hx + 3 * k, "%02x ", b[k]);
    logf_("write #%lld: %zu B: %s", g_f[i].calls, len, hx);
  }
  int drop = 0;
  if (g_tcp) { grab_params(buf, len); q_push(buf, len); g_f[i].bytes += len; }
  else {
    drop = g_f[i].bytes + (long long)len > g_cap;
    if (drop) { if (!g_f[i].dropped) logf_("cap %lld B reached, dropping further writes", g_cap); g_f[i].dropped += len; }
    else g_f[i].bytes += len;
  }
  double t = now();
  if (t - g_f[i].tlast >= 10.0) {
    logf_("dump: %lld frames, %lld B total, %.2f Mbit/s over last %.1f s, viewer %s", g_f[i].calls, g_f[i].bytes,
          (g_f[i].bytes - g_f[i].blast) * 8 / (t - g_f[i].tlast) / 1e6, t - g_f[i].tlast, g_client >= 0 ? "on" : "none");
    g_f[i].tlast = t; g_f[i].blast = g_f[i].bytes;
  }
  pthread_mutex_unlock(&g_mu);
  if (g_tcp || drop) return n;
  return real(buf, sz, n, f);
}

int fclose(FILE *f) {
  static int (*real)(FILE *);
  if (!real) real = dlsym(RTLD_NEXT, "fclose");
  pthread_mutex_lock(&g_mu);
  int i = slot(f);
  if (i >= 0) {
    logf_("fclose dump: %lld frames, %lld B in %.1f s, dropped %lld B", g_f[i].calls, g_f[i].bytes, now() - g_f[i].t0, g_f[i].dropped);
    g_f[i].f = NULL;
  }
  pthread_mutex_unlock(&g_mu);
  return real(f);
}

// ---- Goggles camera PiP ----------------------------------------------------------------------------------
// DJI's main live view pipeline blends a second picture (the "auxiliary liveview", DJI's Vision Assist window)
// into the top-left of the drone's video: LiveviewObjectMainStream::setAuxLiveview(bool) switches it, and its
// input comes from the secondary pipeline, which fopen above swaps for the goggles' own left camera. While the file G3VID_DIR/pip exists (ghostgates' menu creates and removes it), the
// window is held on; otherwise DJI's own on/off applies. setAuxLiveview only queues a task on DJI's thread,
// so it is safe to call from ours. Objects are tracked from DJI's own calls and dropped in the destructor,
// under a lock, so we never call into a destroyed one.
#define MAXMS 4
static void *g_ms[MAXMS];
static int g_ms_dji[MAXMS];   // DJI's last wish per object
// The blender draws the window only while that stream is "alive", a flag DJI takes from the drone's Vision
// Assist stream, which our camera frames never set. DJI's own "always render aux liveview" switch is
// setDrawWhenStreamIsAlive(false): held while PiP is on, DJI's own value otherwise (2026-12-12).
static int g_ms_draw[MAXMS] = {1, 1, 1, 1};
static long (*real_set_draw)(void *, int);
#define SET_DRAW "_ZN3dji24LiveviewObjectMainStream24setDrawWhenStreamIsAliveEb"
// The blender only blends a second picture with its compositor on (DisplaySink::processBuffer: flag at +0x5c9
// is enable_compositor, +0x5c0 the compositor; otherwise the second input's frames are handed straight back).
// DJI turns it off at start: held on while PiP is on, DJI's own value otherwise (2026-12-12).
static int g_ms_comp[MAXMS];
static long (*real_set_comp)(void *, int);
#define SET_COMP "_ZN3dji24LiveviewObjectMainStream20setDisplayCompositorEb"
static int g_pip = 0;         // the switch file's state
static volatile int g_full = 0; // it says 2: the camera full screen, the drone's video in the window (drawn below, passthrough)
static pthread_mutex_t g_ms_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t g_pip_once = PTHREAD_ONCE_INIT;
static long (*real_set_aux)(void *, int);
#define SET_AUX "_ZN3dji24LiveviewObjectMainStream14setAuxLiveviewEb"

// libWorkModeLiveview.so is dlopen'ed by DJI, so RTLD_NEXT does not see it (2026-12-12: NULL, crash): look the
// real functions up in that library itself. Never call a NULL one.
static void *lv_sym(const char *name) {
  static void *h;
  if (!h) h = dlopen("libWorkModeLiveview.so", RTLD_NOW | RTLD_NOLOAD);
  void *f = h ? dlsym(h, name) : NULL;
  if (!f) f = dlsym(RTLD_NEXT, name);
  if (!f) logf_("pip: cannot find %s (lib handle %p): skipping the call", name, h);
  return f;
}

// The goggles cameras stream only while something asks DJI's CameraManager (a singleton in the media server)
// for it: Real View does, through camStreamStart/camStreamStop, which only queue a task on the manager's own
// thread. PiP on starts the stream the same way; PiP off stops it unless DJI itself still wants it (DJI's own
// calls are watched below and passed through unchanged).
#define CAM_INST  "_ZN3dji13CameraManager9mInstanceE"
#define CAM_START "_ZN3dji13CameraManager14camStreamStartEv"
#define CAM_STOP  "_ZN3dji13CameraManager13camStreamStopEv"
static int g_dji_cam = 0;     // DJI's own last camera request (Real View etc.)
static long (*real_cam_start)(void *), (*real_cam_stop)(void *);
static void *cam_mgr(void) {
  void **pi = lv_sym(CAM_INST);
  void *m = pi ? *pi : NULL;
  if (!m) logf_("pip: no camera manager (DJI did not create one): no camera picture");
  return m;
}
static void pip_camera(int on) {
  if (!real_cam_start) real_cam_start = lv_sym(CAM_START);
  if (!real_cam_stop) real_cam_stop = lv_sym(CAM_STOP);
  void *m = cam_mgr();
  if (!m) return;
  if (on && real_cam_start) logf_("pip: camera stream start (manager %p) = %ld", m, real_cam_start(m));
  else if (!on && g_dji_cam) logf_("pip: camera left on (DJI's Real View wants it)");
  else if (!on && real_cam_stop) logf_("pip: camera stream stop (manager %p) = %ld", m, real_cam_stop(m));
}
long _ZN3dji13CameraManager14camStreamStartEv(void *self) {
  if (!real_cam_start) real_cam_start = lv_sym(CAM_START);
  g_dji_cam = 1;
  long r = real_cam_start ? real_cam_start(self) : 0;
  logf_("pip: DJI camStreamStart(%p) = %ld", self, r);
  return r;
}
long _ZN3dji13CameraManager13camStreamStopEv(void *self) {
  if (!real_cam_stop) real_cam_stop = lv_sym(CAM_STOP);
  g_dji_cam = 0;
  if (g_pip) { // leaving Real View with PiP on: the PiP still needs the camera (PiP off stops it)
    logf_("pip: DJI camStreamStop(%p) held back: PiP is on and still uses the camera", self);
    return 0;
  }
  long r = real_cam_stop ? real_cam_stop(self) : 0;
  logf_("pip: DJI camStreamStop(%p) = %ld", self, r);
  return r;
}

static void *pip_thread(void *a) {
  (void)a;
  char path[260]; snprintf(path, sizeof path, "%s/pip", g_dir);
  logf_("pip: watching %s", path);
  for (;;) {
    int on = 0, fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
      char c = 0;
      on = 1;
      int full = read(fd, &c, 1) == 1 && c == '2';
      close(fd);
      if (full != g_full) { g_full = full; logf_("pip: the %s fills the screen", full ? "goggles camera" : "drone's video"); }
    } else if (g_full) { g_full = 0; logf_("pip: the drone's video fills the screen"); }
    if (on != g_pip) {
      pthread_mutex_lock(&g_ms_mu);
      g_pip = on;
      int n = 0;
      if (!real_set_draw) real_set_draw = lv_sym(SET_DRAW);
      if (!real_set_comp) real_set_comp = lv_sym(SET_COMP);
      for (int i = 0; i < MAXMS; i++) if (g_ms[i] && real_set_aux) {
        if (real_set_comp) {
          int c = on ? 1 : g_ms_comp[i];
          logf_("pip: setDisplayCompositor(%p, %d) = %ld (DJI wants %d)", g_ms[i], c, real_set_comp(g_ms[i], c), g_ms_comp[i]);
        }
        if (real_set_draw) {
          int d = on ? 0 : g_ms_draw[i];
          logf_("pip: setDrawWhenStreamIsAlive(%p, %d) = %ld (DJI wants %d)", g_ms[i], d, real_set_draw(g_ms[i], d), g_ms_draw[i]);
        }
        long r = real_set_aux(g_ms[i], on || g_ms_dji[i]); n++;
        logf_("pip: %s -> setAuxLiveview(%p, %d) = %ld (DJI wants %d)", on ? "on" : "off", g_ms[i], on || g_ms_dji[i], r, g_ms_dji[i]);
      }
      if (!n) logf_("pip: %s, but no live view pipeline yet (applied when DJI starts one)", on ? "on" : "off");
      pthread_mutex_unlock(&g_ms_mu);
      pip_camera(on);
    }
    usleep(100 * 1000);
  }
  return NULL;
}
static void start_pip(void) { pthread_t t; pthread_create(&t, NULL, pip_thread, NULL); pthread_detach(t); }

long _ZN3dji24LiveviewObjectMainStream14setAuxLiveviewEb(void *self, int on) {
  if (!real_set_aux) real_set_aux = lv_sym(SET_AUX);
  if (!real_set_aux) return 0;
  pthread_once(&g_pip_once, start_pip);
  pthread_mutex_lock(&g_ms_mu);
  int i, free_i = -1;
  for (i = 0; i < MAXMS && g_ms[i] != self; i++) if (!g_ms[i] && free_i < 0) free_i = i;
  if (i == MAXMS) { i = free_i; if (i >= 0) { g_ms[i] = self; logf_("pip: live view pipeline object %p", self); } }
  if (i >= 0) g_ms_dji[i] = on & 1;
  int v = (on & 1) || g_pip;
  long r = real_set_aux(self, v);
  logf_("pip: DJI setAuxLiveview(%p, %d) -> %d%s = %ld", self, on & 1, v, g_pip ? " (PiP held on)" : "", r);
  pthread_mutex_unlock(&g_ms_mu);
  return r;
}

long _ZN3dji24LiveviewObjectMainStream24setDrawWhenStreamIsAliveEb(void *self, int on) {
  if (!real_set_draw) real_set_draw = lv_sym(SET_DRAW);
  if (!real_set_draw) return 0;
  pthread_mutex_lock(&g_ms_mu);
  for (int i = 0; i < MAXMS; i++) if (g_ms[i] == self) g_ms_draw[i] = on & 1;
  int v = (on & 1) && !g_pip;
  long r = real_set_draw(self, v);
  logf_("pip: DJI setDrawWhenStreamIsAlive(%p, %d) -> %d%s = %ld", self, on & 1, v, g_pip ? " (PiP on: draw always)" : "", r);
  pthread_mutex_unlock(&g_ms_mu);
  return r;
}

long _ZN3dji24LiveviewObjectMainStream20setDisplayCompositorEb(void *self, int on) {
  if (!real_set_comp) real_set_comp = lv_sym(SET_COMP);
  if (!real_set_comp) return 0;
  pthread_mutex_lock(&g_ms_mu);
  for (int i = 0; i < MAXMS; i++) if (g_ms[i] == self) g_ms_comp[i] = on & 1;
  int v = (on & 1) || g_pip;
  long r = real_set_comp(self, v);
  logf_("pip: DJI setDisplayCompositor(%p, %d) -> %d%s = %ld", self, on & 1, v, g_pip ? " (PiP on: compositor held on)" : "", r);
  pthread_mutex_unlock(&g_ms_mu);
  return r;
}

static void ms_forget(void *self) {
  pthread_mutex_lock(&g_ms_mu);
  for (int i = 0; i < MAXMS; i++) if (g_ms[i] == self) { g_ms[i] = NULL; g_ms_draw[i] = 1; g_ms_comp[i] = 0; logf_("pip: live view pipeline object %p destroyed", self); }
  pthread_mutex_unlock(&g_ms_mu);
}
void _ZN3dji24LiveviewObjectMainStreamD1Ev(void *self) {
  static void (*real)(void *);
  if (!real) real = lv_sym("_ZN3dji24LiveviewObjectMainStreamD1Ev");
  ms_forget(self); if (real) real(self);
}
void _ZN3dji24LiveviewObjectMainStreamD2Ev(void *self) {
  static void (*real)(void *);
  if (!real) real = lv_sym("_ZN3dji24LiveviewObjectMainStreamD2Ev");
  ms_forget(self); if (real) real(self);
}

// ---- passthrough: the same two pictures the other way round ------------------------------------------------
// DisplaySink::doComposite (libOmxLiveDispSink.so) puts each frame together with two calls of
// IGraphicProcessor::drawAToB: the drone's video over the whole output, then the camera into the window on top.
// For passthrough both are kept back until the second, then drawn with their places swapped: camera first, over
// everything, then the drone's video into the window. With no camera picture the drone's video is drawn as always,
// so the screen never stays empty. DJI's own Real View is not usable while ghostgates runs (see ghostgateshook.c): a dial
// pressed twice or two taps on the goggles open this instead.
typedef struct { uint32_t w, h, x, y; uint8_t frame[0x70]; } layer_t; // what drawAToB takes: part of a picture, and the picture
typedef struct { uint8_t a[4], valid, b[3]; uint32_t w, h; } input_t; // the start of InputLayerInfo
#define COMPOSITE "_ZN3dji11DisplaySink11doCompositeE14InputLayerInfoS1_P20OMX_BUFFERHEADERTYPE"
#define DRAW_AB "_ZN17IGraphicProcessor8drawAToBEP16GraphicProcLayerS1_"
static __thread int t_swap; // 1: a swapped frame is being put together, nothing seen yet; 2: the drone's video is kept
static __thread layer_t t_src, t_dst;
static __thread void *t_proc;
static __thread int t_comp; // inside doComposite
static __thread uint32_t t_w, t_h; // the camera picture's true size
static long (*real_draw)(void *, layer_t *, layer_t *);
static void (*real_comp)(void *, void *, input_t *, void *);
static void *sink_sym(const char *name) { // a library DJI dlopens, like libWorkModeLiveview (see lv_sym)
  static void *h;
  if (!h) h = dlopen("libOmxLiveDispSink.so", RTLD_NOW | RTLD_NOLOAD);
  void *f = h ? dlsym(h, name) : NULL;
  if (!f) f = dlsym(RTLD_NEXT, name);
  if (!f) logf_("passthrough: cannot find %s (lib handle %p)", name, h);
  return f;
}

static void *own_draw(void *caller) {
  static struct { void *base, *fn; } seen[8];
  static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
  Dl_info d;
  if (!dladdr(caller, &d) || !d.dli_fname) return sink_sym(DRAW_AB);
  void *fn = NULL;
  pthread_mutex_lock(&mu);
  int i = 0;
  while (i < 8 && seen[i].base && seen[i].base != d.dli_fbase) i++;
  if (i < 8 && seen[i].base) fn = seen[i].fn;
  else {
    void *h = dlopen(d.dli_fname, RTLD_NOW | RTLD_NOLOAD);
    fn = h ? dlsym(h, DRAW_AB) : NULL;
    logf_("passthrough: %s draws with %p", d.dli_fname, fn);
    if (i < 8) { seen[i].fn = fn; seen[i].base = d.dli_fbase; }
  }
  pthread_mutex_unlock(&mu);
  return fn;
}

long _ZN17IGraphicProcessor8drawAToBEP16GraphicProcLayerS1_(void *self, layer_t *src, layer_t *dst) {
  if (!t_comp) { // another DJI library's own drawing: its own copy of the function, untouched
    long (*theirs)(void *, layer_t *, layer_t *) = own_draw(__builtin_return_address(0));
    return theirs ? theirs(self, src, dst) : -1;
  }
  if (!real_draw) real_draw = sink_sym(DRAW_AB);
  if (!real_draw) return -1;
  if (t_swap == 1) { t_src = *src; t_dst = *dst; t_proc = self; t_swap = 2; return 0; }
  if (t_swap != 2) {
    layer_t in = *src;
    if (t_w && in.w == 640 && in.h == 360) { in.w = t_w; in.h = t_h; } // a camera picture over 640x360, see below
    return real_draw(self, &in, dst);
  }
  layer_t cam = *src, all = *dst, win = *dst;
  if (t_w) { cam.w = t_w; cam.h = t_h; }
  all.w = t_dst.w; all.h = t_dst.h; all.x = t_dst.x; all.y = t_dst.y;
  t_swap = 0;
  long r = real_draw(self, &cam, &all), r2 = real_draw(self, &t_src, &win);
  static int n;
  if (n++ % 1800 == 0 || ((r || r2) && n < 60))
    logf_("passthrough: frame %d: camera %ux%u -> %ux%u+%u+%u = %ld, drone %ux%u -> %ux%u+%u+%u = %ld", n, cam.w, cam.h,
          all.w, all.h, all.x, all.y, r, t_src.w, t_src.h, win.w, win.h, win.x, win.y, r2);
  return r2;
}

void _ZN3dji11DisplaySink11doCompositeE14InputLayerInfoS1_P20OMX_BUFFERHEADERTYPE(void *self, void *main_in, input_t *sub, void *out) {
  if (!real_comp) real_comp = sink_sym(COMPOSITE);
  if (!real_comp) return;
  // it refuses a second picture over 640x360, though the drawing itself takes any size: show it the size it wants
  uint32_t w = sub->w, h = sub->h;
  int big = sub->valid && (w > 640 || h > 360) && w <= 1920 && h <= 1088;
  t_w = t_h = 0;
  if (big) { t_w = w; t_h = h; sub->w = 640; sub->h = 360; }
  t_swap = (g_full && sub->valid && w && h && out) ? 1 : 0;
  if (g_full) { // how steady the camera is, for the log
    static int frames, none, fresh;
    static const void *last;
    static double t0;
    const void *pic;
    memcpy(&pic, (const char *)sub + 0x28 + 8, sizeof pic); // the picture's address: another one, another picture
    double t = now();
    if (t - t0 > 10.5) { t0 = t; frames = none = fresh = 0; }
    frames++;
    if (!t_swap) none++; else if (pic != last) { fresh++; last = pic; }
    if (t - t0 >= 10) {
      logf_("passthrough: %.1f s: %d frames, %d without the camera, %d new camera pictures", t - t0, frames, none, fresh);
      t0 = t; frames = none = fresh = 0;
    }
  }
  t_comp = 1;
  real_comp(self, main_in, sub, out);
  t_comp = 0;
  if (t_swap == 2 && real_draw) real_draw(t_proc, &t_src, &t_dst); // the camera was not drawn: the drone's video as always
  t_swap = 0;
  if (big) { sub->w = w; sub->h = h; }
}
