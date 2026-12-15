/*
 * ghostgates core (see ghostgates_core.h and ghostgates.c for the telemetry sources and the frames).
 *
 * World frame: NED metres from the first GPS fix. Attitude = gimbal quaternion turned by a yaw offset
 * that is pulled slowly (YAW_TAU, then YAW_TAU_STEADY) towards the FC compass (see compass_pull), so motion is
 * smooth and gates stay on north.
 * The compass is unreliable near the ground (it swung 20 deg on the 2026-12-04 flight after landing):
 * before the first time airborne (AIR_M) the offset follows it so there is a reference; after that it
 * only learns while airborne and is held on the ground.
 * Horizontal position: the GPS fixes are blended with the FC velocity (POS_TAU), which takes out the
 * metre-scale jitter. The velocity axes (vgx/vgy = north/east) are checked against the GPS track while
 * moving; if they disagree, raw GPS is used.
 * Everything is drawn delay seconds in the past, on a smooth curve through the 10 Hz samples, each put at the time
 * the drone took it (clk_stamp), and carried on past the newest (pose_at). tools/pin_test.c measures it.
 * Camera: equidistant fisheye r = f * theta (814 px/rad held through Rob's pinning test).
 *
 * Course: 4 m square gates in the course file (lat lon rad, height, heading deg); best lap and its
 * ghost path in <course>.best (metres from gate 1, no coordinates). Any change to the gates drops both.
 * Race: fly through the gates in order; a pass needs the drone to cross the gate's plane inside the
 * square plus PASS_SLACK (GPS error). Passing gate 1 starts a lap, coming back through gate 1 after
 * the others ends it.
 *
 * Modes ("mode <name> [laps]", then "start" or a double tap of the RC button):
 *   free   the course as above; the double tap drops a gate
 *   train  the course with a racing line (the best lap's path), split deltas at every gate against the
 *          best lap, pass accuracy (metres from the gate's centre), speed and a lap list
 *   race   3-2-1-GO, then N laps (the clock runs from GO); a results panel at the end
 *   rings  challenge: rings appear one after another ahead of you; the clock starts at RINGS_START s
 *          and every ring adds time; score = rings flown through
 * More modes can come as add-ons (see "modes" below and the end of this file).
 * Challenge targets stay in the arena set when the run starts, between CH_MIN_H and CH_MAX_H.
 * Personal bests per challenge (and per lap count for races on this course) go to <course>.chal, and
 * every finished run is appended to g_results_path for the app.
 */
#define _USE_MATH_DEFINES
#include "ghostgates_core.h"

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <pthread.h>
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef GG_VERSION
#define GG_VERSION "DEV"
#endif
#if defined(__GNUC__)
#define FOR_ADDONS __attribute__((unused)) /* used by add-ons only: no warning in a build without them */
#else
#define FOR_ADDONS
#endif

#define NS 16            /* sample rings */
#define MAXG 32          /* gates */
#define GATE_HALF 2.0f   /* default: 4 m square (a course line can give its own size) */
#define MAX_TOP_M 61.0f  /* 200 ft */
#define YAW_TAU 4.0f     /* s, compass pull on the gimbal yaw while settling */
#define YAW_TAU_STEADY 20.0f /* s, once settled: the gyro drifts far slower than the compass is wrong */
#define PREDICT_S 0.12f  /* s, how far past the newest sample the turn is carried on */
#define EASE_Q 0.06f     /* s, a wrong guess is worked off this fast: attitude */
#define EASE_P 0.15f     /* ... and position */
#define AIR_M 2.0f       /* m above take-off: airborne, the compass is trusted */
#define POS_TAU 2.0      /* s, GPS pull on the velocity-integrated position */
#define EARTH_R 6371000.0
#define PASS_SLACK 1.5f  /* m outside the square that still counts as through it */
#define MAXTRACK 6000    /* lap path samples at 10 Hz: 10 minutes */
#define RING_R 2.5f      /* m, opening challenge ring radius */
#define RING_MIN_R 1.5f  /* m, floor for later rings so GPS noise does not dominate */
#define RING_BULL 1.0f   /* m from the middle of a ring: a bullseye */
#define RINGS_START 20.0f /* s on the clock at GO */
#define CH_DIAMETER 80  /* default arena diameter in metres */
#define CH_MIN_H 4.0f    /* m above take-off, challenge target centres */
#define CH_MAX_H 40.0f
#define CD_SEC 3.0       /* countdown */
#define RESULT_SEC 15.0  /* results panel on screen */
#define NHIST 6          /* laps in the lap list */
#define MAXRL 20         /* laps in a race */

FILE *g_rec;
double g_rec_t0;
const char *g_status_path;
const char *g_results_path;
const char *g_session;
void (*core_beep)(int n);
int (*core_pip)(int set);
int (*core_courses)(char names[][CORE_COURSE_NAME], char paths[][CORE_COURSE_PATH], int max);
int g_fc_n, g_gim_n;

static float wrapf(float a) {
    while (a > (float)M_PI) a -= 2 * (float)M_PI;
    while (a < -(float)M_PI) a += 2 * (float)M_PI;
    return a;
}
static void beep(int n) { if (core_beep) core_beep(n); }

/* ---------------- telemetry ---------------- */
typedef struct { double t; float q[4]; } qsample;
typedef struct { double t, lat, lon; float h, vn, ve, vd, hdg, pitch, n, e, hf; } fsample; /* n e hf: filtered */
static qsample g_qs[NS];
static fsample g_fs[NS];
static int g_qn, g_qhead, g_fn, g_fhead;
static int g_have_origin, g_bench, g_posfilter = 1;
static int g_btn_down, g_btn_drop;
static double g_btn_t, g_btn_tap; /* press start; time of the last short tap (-1: none) */
static double g_lat0, g_lon0, g_coslat0 = 1;
static int g_have_off, g_been_air;
static float g_yaw_off;
static int g_vchk_n;
static float g_vchk_sum;
static float g_f = 814.f;
static double g_delay = 0.08;

static void ned(double lat, double lon, float h, float p[3]) {
    p[0] = (float)((lat - g_lat0) * EARTH_R);
    p[1] = (float)((lon - g_lon0) * EARTH_R * g_coslat0);
    p[2] = -h;
}
static void ned_to_ll(const float p[3], double *lat, double *lon) {
    *lat = g_lat0 + p[0] / EARTH_R;
    *lon = g_lon0 + p[1] / (EARTH_R * g_coslat0);
}
static void quat_mat(const float q[4], float R[3][3]) {
    float w = q[0], x = q[1], y = q[2], z = q[3];
    R[0][0] = 1 - 2 * (y * y + z * z); R[0][1] = 2 * (x * y - w * z);     R[0][2] = 2 * (x * z + w * y);
    R[1][0] = 2 * (x * y + w * z);     R[1][1] = 1 - 2 * (x * x + z * z); R[1][2] = 2 * (y * z - w * x);
    R[2][0] = 2 * (x * z - w * y);     R[2][1] = 2 * (y * z + w * x);     R[2][2] = 1 - 2 * (x * x + y * y);
}

/* ---------------- course ---------------- */
/* half: half the side, or the radius of a ring, m. A ring counts a pass inside its circle, a square inside
   its square. In the course and track files a ring has the word "ring" after its size.
   rgb: the gate's colour, picked in GhostGates PC's editor: "#RRGGBB" at the end of its line (older versions of
   ghostgates read that as a comment), green without one. */
#define GATE_RGB 0x00FF40u
typedef struct { double lat, lon; float h, hdg, half; int ring; uint32_t rgb; } gate_t;
static uint32_t line_rgb(const char *line) {
    const char *p = strrchr(line, '#');
    if (!p || strspn(p + 1, "0123456789abcdefABCDEF") != 6 || p[7 + strspn(p + 7, " \t\r\n")]) return GATE_RGB;
    return (uint32_t)strtoul(p + 1, NULL, 16);
}
static gate_t g_gates[MAXG];
static int g_ng;
/* "# route: point" in the course and track files: kept with the course. Core flies every course as a loop (gate 1 is
   the start and finish); an add-on can fly such a course its own way: it sets g_route, and these are asked then. */
static int g_p2p;
typedef struct gg_route {
    const char *lap[3];                 /* one go: what a loop calls "LAP", "lap", "LAPS" */
    const char *race;                   /* the race's name (HUD, and when it is picked) */
    const char *how, *note, *log_tag;   /* for the log: the course laid out, a race picked, the 1 Hz line */
    const char *status;                 /* a line for the status file */
    void (*crossed)(double t, int i);   /* gate i crossed, before its order is checked */
    int (*passed)(double t, int i);     /* gate i (not the first) passed in order: 1 if that was all */
    int (*finish)(int gi);              /* 1: the gate with the chequered banner */
    int (*behind)(int gi);              /* 1: flown already and not coming again */
    int (*label)(int gi, int step, char *nm, size_t n); /* 1: named over the gate */
    void (*race_line)(int going, int dist_m, char *s, size_t n); /* the race's line under the clock, or before the start */
    /* the menu's second row in free fly and training */
    void (*menu_open)(void);
    int (*menu_row)(const char **l, const char **v); /* 1: changed */
    void (*menu_flip)(void);
    int (*menu_changed)(void);
    void (*menu_use)(double t);
} gg_route;
static const gg_route *g_route;
#define ROUTE (g_route && g_p2p && g_ng > 1)
static const char *lap_word(int k) {
    static const char *const LOOP[3] = {"LAP", "lap", "LAPS"};
    return ROUTE ? g_route->lap[k] : LOOP[k];
}
static const char *g_course;
static char g_course_name[CORE_COURSE_NAME]; /* the title of the course in use ("# name:" in course.txt), or "" */
/* the library course the gates came from and where it was laid out ("# from:" in course.txt); hash 0: none, or
   the pilot has changed the gates since */
typedef struct { uint32_t hash; double lat, lon; float yaw; } course_origin_t;
static course_origin_t g_from;
typedef struct { float bottom, top; } gate_limits_t;
static void preview_limits(const char *line, gate_limits_t *limits);
static unsigned race_preview_revision;
static char g_best_path[300];
static int g_course_pending; /* saved placement stays on disk until the pilot chooses a course or gate mode */
static const char *const race_level_names[] = {"ORIGINAL", "EASY", "NORMAL", "ACE"};
static int g_difficulty, g_start_difficulty; /* active Race layout and choice awaiting local placement */
static void race_original(void);
static int race_apply_level(double t, int level);
static int g_gates_pending; /* course loaded before the origin: write to the recorder once it is known */

static void race_reset(int forget_best);
static void session_init(void);
static void select_saved_course(double t);
static void rec_gates(void);
static void chal_load(void);
static void addons_init(void); /* at the end of this file */
static void run_finish(double t, float score);
static void addons_course_clear(void);
static int addons_course_line(const char *line);
static void addons_course_write(FILE *f);

/* Only the menu and an explicit GPS placement need the old title or identity before activation.
   Stop at the end of the header, without deserialising any gates, barriers or lap data. */
static uint32_t saved_course_header(char name[CORE_COURSE_NAME]) {
    name[0] = 0;
    FILE *f = g_course ? fopen(g_course, "r") : NULL;
    if (!f) return 0;
    unsigned hash = 0;
    char line[256];
    while (fgets(line, sizeof(line), f) && line[0] == '#') {
        if (!strncmp(line, "# name: ", 8)) {
            size_t n = strcspn(line + 8, "\r\n");
            if (n >= CORE_COURSE_NAME) n = CORE_COURSE_NAME - 1;
            memcpy(name, line + 8, n);
            name[n] = 0;
        } else if (sscanf(line, "# from: %x", &hash) == 1) break;
        else if (strncmp(line, "# ghostgates course:", 20) && strncmp(line, "# route:", 8)) break;
    }
    fclose(f);
    return hash;
}

/* A non-null limits pointer reads into preview storage only. Leave the active
   course, its features, and any add-on placement in progress alone. */
static int course_read(gate_t *gates, int *route, course_origin_t *origin, char *name, gate_limits_t *limits) {
    FILE *f = g_course ? fopen(g_course, "r") : NULL;
    int count = 0;
    name[0] = 0;
    *origin = (course_origin_t){0};
    *route = 0;
    if (!f) return 0;
    char line[1024]; /* an add-on's line can be long (a list of points) */
    while (count < MAXG && fgets(line, sizeof(line), f)) {
        gate_t g;
        if (!strncmp(line, "# name: ", 8)) {
            snprintf(name, CORE_COURSE_NAME, "%.*s", CORE_COURSE_NAME - 1, line + 8);
            name[strcspn(name, "\r\n")] = 0;
            continue;
        }
        if (!strncmp(line, "# route: point", 14)) { *route = 1; continue; }
        if (!strncmp(line, "# from: ", 8)) {
            unsigned h;
            if (sscanf(line + 8, "%x %lf %lf %f", &h, &origin->lat, &origin->lon, &origin->yaw) == 4) origin->hash = h;
            continue;
        }
        float size = 2 * GATE_HALF;
        char shape[16] = "";
        if (line[0] == '#') {
            if (limits) preview_limits(line, limits);
            else addons_course_line(line);
            continue;
        }
        if (sscanf(line, "%lf %lf %f %f %f %15s", &g.lat, &g.lon, &g.h, &g.hdg, &size, shape) < 4) continue;
        g.half = size > 1 && size < 30 ? size / 2 : GATE_HALF;
        g.ring = !strcmp(shape, "ring");
        g.rgb = line_rgb(line);
        g.hdg *= (float)M_PI / 180;
        gates[count++] = g;
    }
    fclose(f);
    return count;
}
static void course_load(void) {
    addons_course_clear();
    g_ng = course_read(g_gates, &g_p2p, &g_from, g_course_name, NULL);
}
static void course_save(void) {
    FILE *f = fopen(g_course, "w");
    if (!f) { printf("cannot write %s\n", g_course); return; }
    fprintf(f, "# ghostgates course: lat lon (rad) height_m (above take-off) heading_deg size_m [ring] [#RRGGBB]\n");
    if (g_course_name[0] && g_ng) fprintf(f, "# name: %s\n", g_course_name);
    if (g_p2p && g_ng) fprintf(f, "# route: point\n");
    if (g_from.hash && g_ng) fprintf(f, "# from: %08X %.10f %.10f %.6f\n", (unsigned)g_from.hash, g_from.lat, g_from.lon, g_from.yaw);
    addons_course_write(f);
    for (int i = 0; i < g_ng; i++) {
        char col[12] = "";
        if (g_gates[i].rgb != GATE_RGB) snprintf(col, sizeof(col), " #%06X", (unsigned)(g_gates[i].rgb & 0xFFFFFFu));
        fprintf(f, "%.10f %.10f %.1f %.1f %.1f%s%s\n", g_gates[i].lat, g_gates[i].lon, g_gates[i].h, g_gates[i].hdg * 180 / M_PI,
                2 * g_gates[i].half, g_gates[i].ring ? " ring" : "", col);
    }
    fclose(f);
}

/* ---------------- inputs ---------------- */
void core_init(const char *course_path, int bench, int posfilter, float f, double delay) {
    g_course = course_path;
    g_bench = bench;
    g_posfilter = posfilter;
    if (f > 0) g_f = f;
    g_delay = delay;
    addons_init();
    session_init();
    chal_load();
}
void core_set_origin(double lat0, double lon0) {
    g_lat0 = lat0, g_lon0 = lon0, g_coslat0 = cos(lat0), g_have_origin = 1;
}
void core_add_gate_ned(float n, float e, float h, float hdg_deg, float size) {
    if (g_ng >= MAXG) return;
    g_course_pending = 0;
    float c[3] = {n, e, -h};
    gate_t g;
    ned_to_ll(c, &g.lat, &g.lon);
    g.h = h, g.hdg = hdg_deg * (float)M_PI / 180, g.half = size > 1 ? size / 2 : GATE_HALF, g.ring = 0, g.rgb = GATE_RGB;
    g_gates[g_ng++] = g;
    race_reset(0);
}

/* ---- when a sample was really taken. The drone stamps its messages itself (a ms clock in the gimbal's, a 50 Hz
   counter in the FC's), but they arrive late, and unevenly: up to 18 ms for half of them, 90 ms for 1 in 100. At
   100 deg/s 20 ms is 28 px, so going by the arrival made the gates jump. The quickest message of the last ten
   seconds gives the difference between the two clocks; each sample is then put where the drone took it. */
typedef struct { double bin[10], cur; int nb; double t_bin, t_first, t_last; int on; } clk_t;
static clk_t g_clk_q, g_clk_f;
static double clk_stamp(clk_t *c, double t, double d) { /* t: arrival, d: the drone's clock, s */
    double o = t - d;
    if (!c->on || fabs(o - c->cur) > 1.0 || t - c->t_last > 3.0) { /* first one, or the drone was switched off and on */
        memset(c, 0, sizeof(*c));
        c->on = 1, c->nb = 1, c->bin[0] = c->cur = o, c->t_bin = c->t_first = t;
    }
    if (t - c->t_bin >= 1.0) {
        memmove(c->bin + 1, c->bin, 9 * sizeof(double));
        c->bin[0] = o, c->t_bin = t;
        if (c->nb < 10) c->nb++;
    } else if (o < c->bin[0]) c->bin[0] = o;
    double m = c->bin[0];
    for (int i = 1; i < c->nb; i++) if (c->bin[i] < m) m = c->bin[i];
    /* straight to it at first, then slowly, so a change is never seen */
    double step = t - c->t_first < 3.0 ? 1.0 : 0.02 * (t - c->t_last);
    double e = m - c->cur;
    c->cur += e > step ? step : e < -step ? -step : e;
    c->t_last = t;
    return fmin(t, d + c->cur);
}

/* ---- rotations as vectors (axis times angle), for curves between samples */
static void q_mul(const float a[4], const float b[4], float o[4]) {
    o[0] = a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3];
    o[1] = a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2];
    o[2] = a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1];
    o[3] = a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0];
}
static void q_exp(const float r[3], float q[4]) {
    float a = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]), k = a < 1e-4f ? 0.5f : sinf(a / 2) / a;
    q[0] = cosf(a / 2), q[1] = k * r[0], q[2] = k * r[1], q[3] = k * r[2];
}
static void q_diff(const float a[4], const float b[4], float r[3]) { /* the turn from a to b, as a sees it */
    float ai[4] = {a[0], -a[1], -a[2], -a[3]}, d[4];
    q_mul(ai, b, d);
    float s = d[0] < 0 ? -1.f : 1.f, v = sqrtf(d[1] * d[1] + d[2] * d[2] + d[3] * d[3]);
    float k = v < 1e-5f ? 2 * s : 2 * atan2f(v, s * d[0]) / v * s;
    for (int i = 0; i < 3; i++) r[i] = k * d[1 + i];
}
static void q_norm(float q[4]) {
    float m = 1 / sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (int i = 0; i < 4; i++) q[i] *= m;
}

static int g_pose_new; /* samples came since the last frame: see pose_at */
void core_gimbal(double t, long long ms, const float q[4]) {
    double ta = t;
    if (ms >= 0) t = clk_stamp(&g_clk_q, t, ms / 1000.0);
    if (g_rec) fprintf(g_rec, "G %.3f %.5f %.5f %.5f %.5f %lld\n", ta - g_rec_t0, q[0], q[1], q[2], q[3], ms);
    g_gim_n++;
    if (g_qn && t <= g_qs[g_qhead].t + 0.005) return; /* the same one again, or out of order */
    g_qhead = (g_qhead + 1) % NS;
    g_qs[g_qhead].t = t;
    memcpy(g_qs[g_qhead].q, q, 16);
    if (g_qn < NS) g_qn++;
    g_pose_new = 1;
}

/* The RC shutter double tap: ghostgates no longer calls this (the shutter also works the camera; the goggles menu
   took over, 2026-12-11). Kept so the replay still plays flights recorded before then (their B lines). */
void core_button(double t, int down) {
    if (down && !g_btn_down) g_btn_t = t;
    /* a drop needs a DOUBLE tap (two short presses within 0.8 s): the record button sets the same bit,
       and a single record press dropped a stray gate on 2026-12-04 */
    if (!down && g_btn_down && t - g_btn_t < 0.8) {
        if (g_btn_tap > 0 && t - g_btn_tap < 0.8) g_btn_drop = 1, g_btn_tap = -1;
        else g_btn_tap = t;
    }
    if (down != g_btn_down && g_rec) fprintf(g_rec, "B %.3f %d\n", t - g_rec_t0, down);
    g_btn_down = down;
}

/* The compass pull on the gimbal's yaw. The gimbal only tilts, so the camera and the drone always share their
   right axis: its heading is compared, not the two noses'. Those really differ when the drone banks with the
   camera tilted (on a capture of 2026-12-11 by 20 deg), which used to drag the gates along in a turn.
   The two are compared at the same moment (the FC sample before this one, so the gimbal's samples round it are
   in), and the pull is weaker while turning fast and while banked steeply. */
typedef struct { double t; float pitch, roll, hdg, h; int ok; } comp_t;
static comp_t g_comp;
static double g_off_w; /* s of good compass so far in the air: quick to settle at first, then steady */
static float g_off_err;
static float g_off_ref, g_off_cand; /* the comparison lately, and what it jumped to */
static int g_off_cn, g_off_pend, g_off_hasref;
static int attitude_raw(double t, float q[4], float w[3]);
static void compass_pull(const comp_t *c) {
    float q[4], w[3], R[3][3];
    if (!c->ok || !g_qn || c->t < g_qs[(g_qhead - g_qn + 1 + NS) % NS].t || c->t > g_qs[g_qhead].t + 0.03) return;
    if (g_been_air && c->h <= AIR_M) return;
    if (!attitude_raw(c->t, q, w)) return;
    quat_mat(q, R);
    /* the drone's right axis, from yaw, pitch and roll */
    float cr = cosf(c->roll), sr = sinf(c->roll), cy = cosf(c->hdg), sy = sinf(c->hdg), sp = sinf(c->pitch);
    float bn = sr * sp * cy - cr * sy, be = sr * sp * sy + cr * cy, bh = bn * bn + be * be;
    float ch = R[0][1] * R[0][1] + R[1][1] * R[1][1];
    if (bh < 0.3f || ch < 0.3f) return; /* on its side: no heading in it */
    float meas = wrapf(atan2f(-bn, be) - atan2f(-R[0][1], R[1][1]));
    if (!g_have_off) g_off_hasref = 0;
    if (!g_off_hasref) g_off_ref = meas, g_off_hasref = 1, g_off_cn = g_off_pend = 0;
    if (!g_have_off) { g_yaw_off = meas, g_have_off = 1; return; }
    /* The FC's heading starts from any zero and is set right in one jump once its compass is good (by 131 deg on
       2026-12-13, 40 s after the start). Pulled along it took 20 s, the gates sweeping round all the while: a jump
       that stays (4 samples agree) is followed at once, and nothing is pulled until it is clear whether it does. */
    float j = wrapf(meas - g_off_ref);
    if (fabsf(j) < 0.2f) g_off_ref = wrapf(g_off_ref + 0.3f * j), g_off_cn = g_off_pend = 0;
    else {
        if (g_off_cn && fabsf(wrapf(meas - g_off_cand)) < 0.05f) g_off_cn++;
        else g_off_cand = meas, g_off_cn = 1;
        if (g_off_cn >= 4) {
            g_yaw_off = wrapf(g_yaw_off + j), g_off_ref = meas, g_off_cn = g_off_pend = 0, g_off_err = 0;
            printf("compass: the drone's heading jumped by %.0f deg, followed\n", j * 180 / M_PI);
        } else if (++g_off_pend < 20) return;
        else g_off_ref = meas, g_off_cn = g_off_pend = 0; /* it won't settle: back to the slow pull */
    }
    float rate = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]) / 0.7f; /* against 40 deg/s */
    float wt = bh * bh / (1 + rate * rate), e = wrapf(meas - g_yaw_off);
    if (g_been_air) g_off_w += 0.1 * wt;
    g_off_err += 0.03f * wt * (e - g_off_err);
    /* settling, or the compass and the offset disagree for long (it was re-aligned after take-off): quick */
    float tau = g_off_w < 10 || fabsf(g_off_err) > 0.14f ? YAW_TAU : YAW_TAU_STEADY;
    g_yaw_off = wrapf(g_yaw_off + (1 - expf(-0.1f * wt / tau)) * e);
}

/* tick: the FC's 50 Hz counter (1 to 255 round and round), or -1 */
void core_fc(double t, int tick, double lat, double lon, const int16_t v[7]) {
    static double tick_s;
    static int tick_last = -1;
    static double tick_at;
    double ta = t;
    g_fc_n++;
    if (tick >= 0) {
        if (tick_last >= 0 && t - tick_at < 3.0) {
            double d = ((tick - tick_last + 255) % 255) * 0.02;
            tick_s += d + 5.1 * floor((t - tick_at - d) / 5.1 + 0.5);
        }
        tick_last = tick, tick_at = t;
        t = clk_stamp(&g_clk_f, t, tick_s);
    }
    float hdg = v[6] / 10.0f * (float)M_PI / 180, pitch = v[4] / 10.0f, hnow = v[0] / 10.0f;
    if (hnow > AIR_M) g_been_air = 1;
    compass_pull(&g_comp);
    g_comp = (comp_t){t, pitch * (float)M_PI / 180, v[5] / 10.0f * (float)M_PI / 180, hdg, hnow, 1};
    if (g_bench) lat = lon = 0; /* bench: always stand at a made-up origin, fix or not */
    else if (fabs(lat) < 1e-9 && fabs(lon) < 1e-9) {
        if (g_rec) fprintf(g_rec, "F %.3f nofix %.1f %.1f %.1f %.1f %.1f %.1f %.1f %d\n", ta - g_rec_t0, hnow,
                           v[1] / 10.0, v[2] / 10.0, v[3] / 10.0, v[6] / 10.0, pitch, v[5] / 10.0, tick);
        return; /* no GPS fix */
    }
    if (!g_have_origin) g_lat0 = lat, g_lon0 = lon, g_coslat0 = cos(lat), g_have_origin = 1;
    if (g_gates_pending) { g_gates_pending = 0; rec_gates(); }
    if (g_fn && t <= g_fs[g_fhead].t + 0.005) return;
    g_fhead = (g_fhead + 1) % NS;
    fsample *f = &g_fs[g_fhead];
    f->t = t, f->lat = lat, f->lon = lon, f->h = hnow;
    f->vn = v[1] / 10.0f, f->ve = v[2] / 10.0f, f->vd = v[3] / 10.0f;
    f->hdg = hdg, f->pitch = pitch;
    float gp[3];
    ned(lat, lon, f->h, gp);
    if (g_rec) /* metres from the first fix, never coordinates */
        fprintf(g_rec, "F %.3f %.2f %.2f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %d\n", ta - g_rec_t0, gp[0], gp[1], hnow,
                f->vn, f->ve, f->vd, v[6] / 10.0, pitch, v[5] / 10.0, tick);
    const fsample *pr = &g_fs[(g_fhead - 1 + NS) % NS];
    float dt = g_fn ? (float)(t - pr->t) : 0;
    if (!g_fn || dt <= 0 || dt > 1.0f) {
        f->n = gp[0], f->e = gp[1], f->hf = hnow; /* first fix or a gap: start on GPS */
    } else {
        /* check the velocity axes against the GPS track over ~1 s while moving */
        const fsample *old = &g_fs[(g_fhead - 10 + NS) % NS];
        if (g_fn >= 11 && t - old->t > 0.8 && t - old->t < 1.3 && g_vchk_n < 30) {
            float on[3];
            ned(old->lat, old->lon, old->h, on);
            float gn = (gp[0] - on[0]) / (float)(t - old->t), ge = (gp[1] - on[1]) / (float)(t - old->t);
            float gs = sqrtf(gn * gn + ge * ge), fs = sqrtf(f->vn * f->vn + f->ve * f->ve);
            if (gs > 2 && fs > 2 && gs < 2 * fs + 3) { /* skip GPS jumps */
                g_vchk_sum += (gn * f->vn + ge * f->ve) / (gs * fs);
                if (++g_vchk_n == 30) {
                    float m = g_vchk_sum / g_vchk_n;
                    printf("velocity check: mean cos %.2f over %d moving samples: %s\n", m, g_vchk_n,
                           m > 0.7f ? "FC velocity is north/east, blend stays on" : "axes disagree, raw GPS from now");
                    if (m <= 0.7f) g_posfilter = 0;
                }
            }
        }
        if (g_posfilter) {
            float k = (float)(1 - exp(-dt / POS_TAU));
            float pn = pr->n + 0.5f * (pr->vn + f->vn) * dt, pe = pr->e + 0.5f * (pr->ve + f->ve) * dt;
            f->n = pn + k * (gp[0] - pn), f->e = pe + k * (gp[1] - pe);
        } else {
            f->n = gp[0], f->e = gp[1];
        }
        /* the height comes in steps of 0.1 m (16 px on a gate 5 m away): smoothed with the climb rate */
        float ph = pr->hf - 0.5f * (pr->vd + f->vd) * dt;
        f->hf = ph + (float)(1 - exp(-dt / 0.6)) * (hnow - ph);
        if (fabsf(f->hf - hnow) > 1.0f) f->hf = hnow;
    }
    if (g_fn < NS) g_fn++;
    g_pose_new = 1;
}

/* the turn rate (rad/s, as the camera sees it) between samples b - 1 and b back from the newest */
static int q_rate(int back, float w[3]) {
    if (back + 1 >= g_qn) return 0;
    const qsample *b = &g_qs[(g_qhead - back + NS) % NS], *a = &g_qs[(g_qhead - back - 1 + NS) % NS];
    float dt = (float)(b->t - a->t);
    if (dt < 0.02f || dt > 0.45f) return 0;
    q_diff(a->q, b->q, w);
    for (int i = 0; i < 3; i++) w[i] /= dt;
    return 1;
}
/* the rate at a sample: from both sides; at the newest, the last rate carried on the way it was changing */
static void q_rate_at(int back, float w[3]) {
    float a[3], b[3];
    int ha = q_rate(back, a), hb = back > 0 && q_rate(back - 1, b);
    if (ha && hb) { for (int i = 0; i < 3; i++) w[i] = 0.5f * (a[i] + b[i]); return; }
    if (hb) { memcpy(w, b, 12); return; }
    if (!ha) { w[0] = w[1] = w[2] = 0; return; }
    memcpy(w, a, 12);
    if (back == 0 && q_rate(1, b)) for (int i = 0; i < 3; i++) w[i] += 0.4f * (a[i] - b[i]);
}
/* The camera's attitude at time t: a smooth curve through the 10 Hz samples, and past the newest one carried on at
   its rate, fading out after PREDICT_S. w: the turn rate there. */
static int attitude_raw(double t, float q[4], float w[3]) {
    w[0] = w[1] = w[2] = 0;
    if (!g_qn) return 0;
    const qsample *nw = &g_qs[g_qhead];
    if (t >= nw->t || g_qn == 1) {
        float dt = (float)(t - nw->t), r[3], d[4];
        q_rate_at(0, w);
        float u = dt < 0 ? 0 : dt < PREDICT_S ? dt : PREDICT_S + 0.04f * (1 - expf(-(dt - PREDICT_S) / 0.04f));
        for (int i = 0; i < 3; i++) r[i] = w[i] * u;
        q_exp(r, d);
        q_mul(nw->q, d, q);
        q_norm(q);
        return 1;
    }
    for (int k = 0; k < g_qn - 1; k++) {
        const qsample *b = &g_qs[(g_qhead - k + NS) % NS], *a = &g_qs[(g_qhead - k - 1 + NS) % NS];
        if (t < a->t) continue;
        float dt = (float)(b->t - a->t), u = (float)((t - a->t) / dt), r[3], x[3], wa[3], wb[3], d[4];
        q_diff(a->q, b->q, r);
        if (dt > 0.45f) for (int i = 0; i < 3; i++) x[i] = r[i] * u, w[i] = r[i] / dt; /* a hole in the data: straight across */
        else {
            q_rate_at(k + 1, wa), q_rate_at(k, wb);
            float u2 = u * u, u3 = u2 * u, h1 = 3 * u2 - 2 * u3, ha = (u3 - 2 * u2 + u) * dt, hb = (u3 - u2) * dt;
            for (int i = 0; i < 3; i++) {
                x[i] = h1 * r[i] + ha * wa[i] + hb * wb[i];
                w[i] = wa[i] + (wb[i] - wa[i]) * u;
            }
        }
        q_exp(x, d);
        q_mul(a->q, d, q);
        q_norm(q);
        return 1;
    }
    memcpy(q, g_qs[(g_qhead - g_qn + 1 + NS) % NS].q, 16);
    return 1;
}

static int position_raw(double t, float p[3]) {
    if (!g_fn) return 0;
    const fsample *nw = &g_fs[g_fhead];
    if (t >= nw->t || g_fn == 1) {
        float dt = (float)fmin(t - nw->t, 0.3);
        if (dt < 0) dt = 0;
        p[0] = nw->n + nw->vn * dt, p[1] = nw->e + nw->ve * dt, p[2] = -nw->hf + nw->vd * dt;
        return 1;
    }
    for (int k = 0; k < g_fn - 1; k++) {
        const fsample *b = &g_fs[(g_fhead - k + NS) % NS], *a = &g_fs[(g_fhead - k - 1 + NS) % NS];
        if (t < a->t) continue;
        float dt = (float)(b->t - a->t), u = (float)((t - a->t) / dt);
        if (dt > 0.45f) {
            p[0] = a->n + (b->n - a->n) * u, p[1] = a->e + (b->e - a->e) * u, p[2] = -(a->hf + (b->hf - a->hf) * u);
            return 1;
        }
        float u2 = u * u, u3 = u2 * u, h1 = 3 * u2 - 2 * u3, ha = (u3 - 2 * u2 + u) * dt, hb = (u3 - u2) * dt;
        p[0] = a->n + h1 * (b->n - a->n) + ha * a->vn + hb * b->vn;
        p[1] = a->e + h1 * (b->e - a->e) + ha * a->ve + hb * b->ve;
        p[2] = -(a->hf + h1 * (b->hf - a->hf) - ha * a->vd - hb * b->vd);
        return 1;
    }
    const fsample *o = &g_fs[(g_fhead - g_fn + 1 + NS) % NS];
    p[0] = o->n, p[1] = o->e, p[2] = -o->hf;
    return 1;
}

/* The pose to draw. A new sample corrects what was guessed past the last one; that small difference is not jumped
   over but worked off within a few frames (EASE_Q, EASE_P), so the gates never hop. */
static float g_ease_q[4] = {1, 0, 0, 0}, g_ease_p[3];
static float g_drawn_q[4], g_drawn_p[3];
static double g_drawn_t, g_ease_t;
static int g_drawn_ok;
static int pose_at(double t, float q[4], float p[3], int *pos_ok) {
    float w[3], raw[4];
    if (!attitude_raw(t, raw, w)) { g_drawn_ok = 0; return 0; }
    *pos_ok = position_raw(t, p);
    float dt = (float)(t - g_ease_t);
    g_ease_t = t;
    if (g_pose_new && g_drawn_ok && t - g_drawn_t < 0.1 && t >= g_drawn_t) {
        /* what the curve now says for the moment drawn last, against what was drawn */
        float q0[4], p0[3], qi[4], r[3];
        attitude_raw(g_drawn_t, q0, w);
        memcpy(qi, q0, 16), qi[1] = -qi[1], qi[2] = -qi[2], qi[3] = -qi[3];
        q_mul(qi, g_drawn_q, g_ease_q);
        static const float ONE[4] = {1, 0, 0, 0};
        q_diff(ONE, g_ease_q, r);
        if (r[0] * r[0] + r[1] * r[1] + r[2] * r[2] > 0.12f) memcpy(g_ease_q, ONE, 16); /* over 20 deg: not a small difference */
        if (*pos_ok && (g_drawn_ok & 2) && position_raw(g_drawn_t, p0)) {
            float s = 0;
            for (int i = 0; i < 3; i++) g_ease_p[i] = g_drawn_p[i] - p0[i], s += g_ease_p[i] * g_ease_p[i];
            if (s > 9) g_ease_p[0] = g_ease_p[1] = g_ease_p[2] = 0;
        }
    }
    g_pose_new = 0;
    static const float ONE[4] = {1, 0, 0, 0};
    float r[3], kq = dt > 0 && dt < 0.2f ? expf(-dt / EASE_Q) : 0, kp = dt > 0 && dt < 0.2f ? expf(-dt / EASE_P) : 0;
    q_diff(ONE, g_ease_q, r);
    for (int i = 0; i < 3; i++) r[i] *= kq, g_ease_p[i] *= kp;
    q_exp(r, g_ease_q);
    q_mul(raw, g_ease_q, q);
    q_norm(q);
    if (*pos_ok) for (int i = 0; i < 3; i++) p[i] += g_ease_p[i];
    memcpy(g_drawn_q, q, 16);
    if (*pos_ok) memcpy(g_drawn_p, p, 12);
    g_drawn_t = t, g_drawn_ok = 1 | (*pos_ok ? 2 : 0);
    return 1;
}
/* forget all telemetry (the tests fly one flight after another) */
void core_pose_reset(void) {
    memset(&g_clk_q, 0, sizeof(g_clk_q)), memset(&g_clk_f, 0, sizeof(g_clk_f)), memset(&g_comp, 0, sizeof(g_comp));
    g_qn = g_fn = 0, g_have_off = g_been_air = g_drawn_ok = g_pose_new = 0, g_off_w = 0, g_off_err = 0;
    g_ease_q[0] = 1, g_ease_q[1] = g_ease_q[2] = g_ease_q[3] = g_ease_p[0] = g_ease_p[1] = g_ease_p[2] = 0;
}

/* ---------------- frame state ---------------- */
static float g_R[3][3]; /* camera (x forward, y right, z down) to world NED */
static float g_pos[3], g_prev[3];
static int g_pos_ok, g_prev_ok;
static uint32_t *g_px;

/* ---------------- modes ----------------
   Free fly, training, race and rings are the core's own. More come as add-ons: src/addons/, built into this file when
   the folder is there (see its end), each one a gg_addon given to addon_add() at start. An add-on fills in what it
   needs: names for the menu and the HUD, and hooks the core calls. Every hook may be NULL. Most are called only while
   its mode is the mode; those under "any" are called for every add-on, whatever the mode. */
typedef struct sbuf_s sbuf_t;
typedef struct gg_addon {
    const char *name;            /* the mode in commands, files and the log ("rings"); NULL: an add-on without a mode */
    const char *title, *tag;     /* in the menu ("RINGS"); in the HUD's top left corner ("" for none) */
    const char *done, *help;     /* the results panel's title; the menu's line about the mode */
    int more_is_better;          /* its score is a count or a %; else a time, and less is better */
    const char *opt_label;       /* the menu's second row: a list to pick from ("SHAPE"), or NULL for none */
    int nopt;
    const char *const *opt_name, *const *opt_title; /* in commands and files; in the menu and the HUD */
    int opt;                     /* the one picked, 0 to nopt - 1 */
    int (*run_opt)(void);         /* effective option if a mode can pick one at run time */
    const char *(*opt_help)(int opt); /* the menu's line about a choice, or NULL for the mode's */
    const char *flag_label;      /* the menu's third row: a setting with two values ("FIRE"), or NULL for none */
    const char *flag_value[2];
    int *flag;
    const char *(*flag_help)(int v);
    void (*flag_set)(int v);     /* the pilot changed it in the menu */
    void (*name_now)(char *s, size_t n); /* said when it becomes the mode; NULL: its title */
    float *(*pb)(void);          /* its record now, or NULL */
    void (*place)(void);         /* the countdown starts: lay it out (from g_pos and fwd_hdg()) */
    void (*go)(double t);        /* GO */
    void (*step)(double t, float dt); /* while it runs */
    int (*abort)(double t, int quiet); /* stopped: 1 if it said so itself */
    void (*draw)(double t);      /* into the world, each frame with a position */
    int (*hud)(double t, int y); /* mode readouts; returns the next free y in the upper status area */
    const char *(*done_now)(void); /* the results panel's title when it is not done */
    int (*result)(int y);        /* its own lines on the results panel from y; returns the y after them */
    void (*score)(char *s, size_t n, float v); /* how a score reads; NULL: a time */
    void (*status)(sbuf_t *f, double t, double el); /* its C line in the status file and its own lines after it */
    int (*wants_dial)(void);     /* the RC's dial is its own just now: DJI's UI then doesn't get it */
    /* any */
    void (*clear)(void);         /* another mode or run: what it left on screen goes */
    void (*tick)(double t);      /* each frame */
    void (*draw_any)(double t);
    int (*hud_any)(double t, int y);
    void (*status_any)(sbuf_t *f); /* in the status file after the gates */
    int (*left)(void);           /* the status file's L line ends with this (targets left in the air), or -1 */
    const char *(*log_any)(void); /* added to the status line in the log, or NULL */
    int (*cmd)(double t, const char *m); /* a command the core doesn't know: 1 if it was this one's */
    int (*chal_read)(const char *line); /* a line of the records file: 1 if it was this one's */
    void (*chal_write)(FILE *f);
    void (*chal_reset)(void);    /* all records cleared */
    void (*dial)(double t, int down); /* the RC dial */
    void (*dial_turn)(double t, int direction); /* one RC dial tick, -1 left or +1 right */
    int (*dial_auto)(void);      /* kept with the dial's coming and going in a recording, for the replay */
    /* a course's own lines ("# ..." lines the core doesn't know), in course.txt and in library courses */
    void (*course_clear)(void);  /* course.txt is read again, or cleared: forget its lines */
    int (*course_line)(const char *line); /* a line of course.txt: 1 if it was this one's */
    void (*course_write)(FILE *f); /* its lines, when course.txt is written */
    void (*track_begin)(void);   /* a library course is read: forget the lines of the last one read */
    int (*track_line)(const char *line); /* a line of it: 1 if it was this one's */
    int (*track_lay)(double lat, double lon, float yaw); /* the library course just read is laid out with its Home
                                                            Point at lat, lon (rad), its north at yaw: 1 if that
                                                            changed this one's lines */
    void (*gate_bounds)(float *floor_m, float *ceiling_m);
    void (*preview_bounds)(const char *line, gate_limits_t *limits);
    void (*race_backup)(int save); /* temporarily use the edited variant's course features */
} gg_addon;
enum { MODE_FREE, MODE_TRAIN, MODE_RACE, MODE_RINGS, NCORE };
#define MAXMODE 16
static gg_addon M_FREE = {.name = "free", .title = "FREE FLY", .tag = "", .done = "", .help = "FLY, AND DROP YOUR OWN GATES"};
static gg_addon M_TRAIN = {.name = "train", .title = "TRAINING", .tag = "TRAINING", .done = "", .help = "FLY THROUGH GATE 1 TO START A TIMED LAP"};
static gg_addon M_RACE = {.name = "race", .title = "RACE", .tag = "RACE", .done = "RACE COMPLETE", .help = "AFTER GO, FLY THROUGH THE GATES IN ORDER"};
static gg_addon M_RINGS = {.name = "rings", .title = "RINGS", .tag = "RINGS", .done = "TIME UP", .help = "FLY THROUGH AS MANY RINGS AS YOU CAN", .more_is_better = 1};
static gg_addon *g_modes[MAXMODE] = {&M_FREE, &M_TRAIN, &M_RACE, &M_RINGS}, *g_addons[MAXMODE];
static int g_nmode = NCORE, g_naddon;
FOR_ADDONS static void addon_add(gg_addon *a) {
    for (int i = 0; i < g_naddon; i++) if (g_addons[i] == a) return; /* core_init again (the tests) */
    if (g_naddon < MAXMODE) g_addons[g_naddon++] = a;
    if (a->name && g_nmode < MAXMODE) g_modes[g_nmode++] = a;
}
#define MODE_NAME(k) (g_modes[k]->name)
#define AM (g_modes[g_mode]) /* the mode now: its hooks are NULL for the core's own */
enum { RUN_IDLE, RUN_COUNT, RUN_GO, RUN_DONE };
static int g_mode, g_run, g_race_laps = 3, g_cd_last;
static int is_mode(const gg_addon *a) { return g_modes[g_mode] == a; }
static double g_run_t0, g_cd_t0, g_done_t; /* GO; countdown start; finish */
static float g_score, g_speed, g_vmax;    /* finished run's score; m/s now; top speed this run or lap */
static int g_score_pb;
static float g_hist[NHIST];               /* recent laps, newest first */
static int g_nhist;
static float g_rlap[MAXRL];               /* this race's laps */
static int g_nrlap;
static char g_sub[48];                    /* small line under the centre: split delta, accuracy */
static double g_sub_t;
static uint32_t g_sub_col;
static uint32_t g_rng = 0x9E3779B9u;      /* own PRNG, so a replay places the same targets */
static float frand(void) {
    g_rng ^= g_rng << 13, g_rng ^= g_rng >> 17, g_rng ^= g_rng << 5;
    return (g_rng >> 8) / 16777216.0f;
}

/* ---------------- race ---------------- */
static int g_next;            /* index of the gate to fly through next */
static int g_lap_on, g_laps, g_all_done;
static double g_lap_t0, g_last_lap, g_best;
static int g_flash_gate = -1;
static double g_flash_t, g_msg_t;
static char g_msg[48];
typedef struct { float t, p[3]; } tpt; /* p: metres from gate 1's centre */
static tpt *g_track, *g_ghost;
static int g_ntrack, g_nghost;
static double g_track_last;
static float g_split[MAXG], g_bsplit[MAXG]; /* time into the lap at each gate (index 0: the lap) */
static int g_have_bsplit;
static float g_last_split;
static double g_last_split_at = -INFINITY;

static void gate_c(int i, float c[3]) { ned(g_gates[i].lat, g_gates[i].lon, g_gates[i].h, c); }

static void best_load(void) {
    g_best = 0, g_nghost = 0, g_have_bsplit = 0;
    if (!g_ng || !g_best_path[0]) return;
    FILE *f = fopen(g_best_path, "r");
    if (!f) return;
    char line[600];
    int ng = -1;
    if (fgets(line, sizeof(line), f) && sscanf(line, "best %lf gates %d", &g_best, &ng) == 2 && ng == g_ng) {
        while (g_nghost < MAXTRACK && fgets(line, sizeof(line), f)) {
            if (!strncmp(line, "splits", 6)) {
                char *p = line + 6, *e;
                int k = 0;
                for (float v = strtof(p, &e); e != p && k < g_ng; p = e, v = strtof(p, &e)) g_bsplit[k++] = v;
                g_have_bsplit = k == g_ng;
                continue;
            }
            tpt *p = &g_ghost[g_nghost];
            if (sscanf(line, "%f %f %f %f", &p->t, &p->p[0], &p->p[1], &p->p[2]) == 4) g_nghost++;
        }
    } else {
        g_best = 0;
    }
    fclose(f);
}
static void best_save(void) {
    FILE *f = fopen(g_best_path, "w");
    if (!f) return;
    fprintf(f, "best %.2f gates %d\n", g_best, g_ng);
    if (g_have_bsplit) {
        fprintf(f, "splits");
        for (int i = 0; i < g_ng; i++) fprintf(f, " %.2f", g_bsplit[i]);
        fprintf(f, "\n");
    }
    for (int i = 0; i < g_ntrack; i++)
        fprintf(f, "%.2f %.2f %.2f %.2f\n", g_track[i].t, g_track[i].p[0], g_track[i].p[1], g_track[i].p[2]);
    fclose(f);
}

/* records: rings (more is better) and races per lap count (seconds, less is); add-ons keep their own. Lines of the
   file that nothing here knows (an add-on's, when this build hasn't got it) are kept as they are. */
static float g_pb_rings, g_pb_race[4][MAXRL + 1];
static uint32_t g_level_hash[4]; /* identify changes to an edited or generated layout */
/* the RC's dial: whether the goggles have it, and whether it is held (it is no menu key; add-ons may use it) */
static int g_dial_there;
static int g_rc_dial_down, g_dial_start, g_dial_waiting, g_enter_start;
static double g_dial_start_t, g_dial_release_t;
static char g_start_course[CORE_COURSE_PATH];
static char g_chal_path[300], g_chal_keep[1024];
static void chal_save(void) {
    if (!g_chal_path[0]) return;
    FILE *f = fopen(g_chal_path, "w");
    if (!f) return;
    if (g_pb_rings > 0) fprintf(f, "rings %.0f\n", g_pb_rings);
    for (int i = 0; i < g_naddon; i++) if (g_addons[i]->chal_write) g_addons[i]->chal_write(f);
    for (int i = 1; i <= MAXRL; i++) if (g_pb_race[0][i] > 0) fprintf(f, "race%d %.2f\n", i, g_pb_race[0][i]);
    for (int d = 1; d <= 3; d++) if (g_level_hash[d]) {
        fprintf(f, "layout %d %08X\n", d, (unsigned)g_level_hash[d]);
        for (int i = 1; i <= MAXRL; i++) if (g_pb_race[d][i] > 0) fprintf(f, "level %d %d %.2f\n", d, i, g_pb_race[d][i]);
    }
    fputs(g_chal_keep, f);
    fclose(f);
}
static void chal_load(void) {
    memset(g_pb_race, 0, sizeof(g_pb_race));
    memset(g_level_hash, 0, sizeof(g_level_hash));
    g_chal_keep[0] = g_chal_path[0] = 0;
    if (!g_course) return;
    snprintf(g_chal_path, sizeof(g_chal_path), "%s.chal", g_course);
    FILE *f = fopen(g_chal_path, "r");
    if (!f) return;
    char line[64];
    int n, mine, d;
    unsigned hash;
    float v;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "rings %f", &v) == 1) g_pb_rings = v;
        else if (sscanf(line, "race%d %f", &n, &v) == 2 && n >= 1 && n <= MAXRL) g_pb_race[0][n] = v;
        else if (sscanf(line, "layout %d %x", &d, &hash) == 2 && d >= 1 && d <= 3) g_level_hash[d] = hash;
        else if (sscanf(line, "level %d %d %f", &d, &n, &v) == 3 && d >= 1 && d <= 3 && n >= 1 && n <= MAXRL) g_pb_race[d][n] = v;
        else {
            mine = 0;
            for (int i = 0; i < g_naddon && !mine; i++) mine = g_addons[i]->chal_read && g_addons[i]->chal_read(line);
            size_t k = strlen(g_chal_keep), l = strlen(line);
            if (!mine && line[0] > ' ' && k + l + 1 < sizeof(g_chal_keep)) memcpy(g_chal_keep + k, line, l + 1);
        }
    }
    fclose(f);
}
static float *chal_pb(void) {
    switch (g_mode) {
    case MODE_RINGS: return &g_pb_rings;
    case MODE_RACE: return &g_pb_race[g_difficulty][ROUTE ? 1 : g_race_laps];
    default: return AM->pb ? AM->pb() : 0;
    }
}

static void best_path(int d) {
    if (!g_course) g_best_path[0] = 0;
    else if (d) snprintf(g_best_path, sizeof(g_best_path), "%s.best.%d", g_course, d);
    else snprintf(g_best_path, sizeof(g_best_path), "%s.best", g_course);
}

static void race_reset(int forget_best) {
    race_preview_revision++;
    best_path(g_difficulty);
    if (g_ng && !g_track) g_track = calloc(MAXTRACK, sizeof(tpt)), g_ghost = calloc(MAXTRACK, sizeof(tpt));
    g_next = 0, g_lap_on = 0, g_laps = 0, g_all_done = 0, g_ntrack = 0, g_last_lap = 0;
    g_last_split_at = -INFINITY;
    if (forget_best) {
        /* the course changed: its best lap, splits and race records no longer mean anything */
        if (g_course) {
            for (int d = 0; d <= 3; d++) { best_path(d); remove(g_best_path); }
            best_path(g_difficulty);
        }
        g_best = 0, g_nghost = 0, g_have_bsplit = 0;
        memset(g_pb_race, 0, sizeof(g_pb_race));
        if (!g_difficulty) memset(g_level_hash, 0, sizeof(g_level_hash));
        chal_save();
        if (g_mode == MODE_RACE) g_run = RUN_IDLE;
    } else {
        best_load();
    }
}

static void say(double t, const char *m) { snprintf(g_msg, sizeof(g_msg), "%s", m); g_msg_t = t; }
static void sub(double t, uint32_t col, const char *m) { snprintf(g_sub, sizeof(g_sub), "%s", m); g_sub_t = t, g_sub_col = col; }
static void hist_push(float lap) {
    memmove(g_hist + 1, g_hist, (NHIST - 1) * sizeof(float));
    g_hist[0] = lap;
    if (g_nhist < NHIST) g_nhist++;
}

static void fmt_time(char *s, size_t n, double sec) {
    if (sec < 0) sec = 0;
    int m = (int)(sec / 60);
    snprintf(s, n, "%d:%04.1f", m, sec - 60 * m);
}

/* through a square of half side hf (or a ring of radius hf) with centre c and heading hd between
   g_prev and g_pos? *off = metres from the centre where the drone crossed its plane */
static int plane_crossed(const float c[3], float hd, float hf, int round, float *off) {
    float nr[3] = {cosf(hd), sinf(hd), 0}, rt[3] = {-sinf(hd), cosf(hd), 0};
    float a[3], b[3];
    for (int j = 0; j < 3; j++) a[j] = g_prev[j] - c[j], b[j] = g_pos[j] - c[j];
    float da = a[0] * nr[0] + a[1] * nr[1], db = b[0] * nr[0] + b[1] * nr[1];
    if ((da > 0) == (db > 0) || fabsf(da) > 6 || fabsf(db) > 6) return 0;
    float u = da / (da - db), x[3];
    for (int j = 0; j < 3; j++) x[j] = a[j] + (b[j] - a[j]) * u;
    float lat = x[0] * rt[0] + x[1] * rt[1], up = -x[2];
    *off = sqrtf(lat * lat + up * up);
    if (round) return *off < hf + PASS_SLACK;
    return fabsf(lat) < hf + PASS_SLACK && fabsf(up) < hf + PASS_SLACK;
}
static int gate_crossed(int i, float *off) {
    float c[3];
    gate_c(i, c);
    return plane_crossed(c, g_gates[i].hdg, g_gates[i].half, g_gates[i].ring, off);
}

/* Free Fly always times gates; Training and Race wait for the pilot to start. */
static int race_live(void) {
    return g_mode == MODE_FREE || ((g_mode == MODE_TRAIN || g_mode == MODE_RACE) && g_run == RUN_GO);
}

/* laps of a race: on another route (an add-on's) a race is one go */
static int race_laps(void) { return ROUTE ? 1 : g_race_laps; }

/* the lap (or one go of another route) is flown; 1 if that ended the race */
static int lap_done(double t) {
    char s[48], a[16], b[16];
    const char *lap = lap_word(0);
    g_last_lap = t - g_lap_t0, g_laps++;
    int pb = g_best == 0 || g_last_lap < g_best;
    fmt_time(a, sizeof(a), g_last_lap);
    printf("%s %d: %s%s\n", lap_word(1), g_laps, a, pb ? " (best)" : "");
    if (g_rec) fprintf(g_rec, "L %.3f %d %.2f %d\n", t - g_rec_t0, g_laps, g_last_lap, pb);
    hist_push((float)g_last_lap);
    if (g_mode == MODE_RACE && g_nrlap < MAXRL) g_rlap[g_nrlap++] = (float)g_last_lap;
    if (pb) {
        g_best = g_last_lap;
        g_split[0] = (float)g_last_lap;
        memcpy(g_bsplit, g_split, sizeof(g_bsplit)), g_have_bsplit = 1;
        best_save();
        memcpy(g_ghost, g_track, g_ntrack * sizeof(tpt)), g_nghost = g_ntrack;
        snprintf(s, sizeof(s), "BEST %s %s", lap, a);
        beep(3);
    } else {
        fmt_time(b, sizeof(b), g_last_lap - g_best);
        snprintf(s, sizeof(s), "%s %s  +%s", lap, a, b);
        beep(2);
    }
    say(t, s);
    if (g_mode == MODE_RACE && g_laps >= race_laps()) {
        g_next = 0, g_lap_on = 0;
        run_finish(t, (float)(t - g_run_t0));
        return 1;
    }
    if (g_mode == MODE_TRAIN) g_vmax = 0;
    return 0;
}

static void race_step(double t) {
    if (!g_ng || !g_pos_ok || !g_prev_ok || !race_live()) return;
    char s[48];
    for (int i = 0; i < g_ng; i++) {
        float off;
        if (!gate_crossed(i, &off)) continue;
        if (ROUTE) g_route->crossed(t, i);
        if (i != g_next) { /* out of order: no credit; say which one was skipped (not for the one just passed) */
            if (g_ng > 1 && i != (g_next - 1 + g_ng) % g_ng) {
                snprintf(s, sizeof(s), "MISSED GATE %d", g_next + 1);
                sub(t, 0xFFFF4040u, s);
                if (g_rec) fprintf(g_rec, "P %.3f miss %d\n", t - g_rec_t0, g_next + 1);
            }
            continue;
        }
        g_flash_gate = i, g_flash_t = t;
        if (g_rec) fprintf(g_rec, "P %.3f %d %.1f\n", t - g_rec_t0, i + 1, off);
        /* Compare the split with the best lap, and show pass accuracy in training. */
        float split = i == 0 ? (float)(t - g_lap_t0) : 0;
        if (i > 0 && g_lap_on) {
            split = (float)(t - g_lap_t0);
            g_split[i] = split;
        }
        if (g_lap_on && g_have_bsplit && (i > 0 || g_all_done || g_ng == 1)) {
            g_last_split = split - g_bsplit[i];
            g_last_split_at = t;
        }
        if (g_mode == MODE_TRAIN) {
            if (off < 0.8f) snprintf(s, sizeof(s), "CENTRE");
            else snprintf(s, sizeof(s), "%.1f M OFF", off);
            sub(t, 0xFFFFFFFFu, s);
        }
        if (i == 0) {
            if (g_lap_on && (g_ng == 1 || g_all_done)) {
                if (lap_done(t)) return;
            } else {
                beep(1);
                if (g_mode == MODE_RACE && !ROUTE) { snprintf(s, sizeof(s), "LAP 1/%d", g_race_laps); say(t, s); }
                else say(t, "GO");
            }
            g_lap_on = 1, g_lap_t0 = t, g_all_done = g_ng == 1, g_ntrack = 0, g_track_last = 0;
        } else {
            if (ROUTE && g_route->passed(t, i)) return;
            beep(1);
            if (i == g_ng - 1) g_all_done = 1;
        }
        g_next = (i + 1) % g_ng;
        break;
    }
    if (g_lap_on && t - g_track_last >= 0.1 && g_ntrack < MAXTRACK) {
        float c[3];
        gate_c(0, c);
        tpt *p = &g_track[g_ntrack++];
        p->t = (float)(t - g_lap_t0);
        for (int j = 0; j < 3; j++) p->p[j] = g_pos[j] - c[j];
        g_track_last = t;
    }
}

/* place a gate `ahead` metres in front of the camera, level, facing away; 1 on success */
static int drop_gate(double t, float ahead, const char *who) {
    /* every refusal is shown in the goggles too, so a pilot's double tap never goes unanswered */
    if (!g_pos_ok || !g_have_origin) { printf("%s drop: no GPS position yet, not dropped\n", who); say(t, "NO GPS"); return 0; }
    float fn = g_R[0][0], fe = g_R[1][0], fl = sqrtf(fn * fn + fe * fe);
    if (fl < 0.2f) { printf("%s drop: camera points straight up or down, not dropped\n", who); say(t, "LEVEL THE CAMERA"); return 0; }
    fn /= fl, fe /= fl;
    float h = -g_pos[2];
    if (h < GATE_HALF) h = GATE_HALF;
    if (h + GATE_HALF > MAX_TOP_M) { printf("%s drop: gate top would be over %.0f m, not dropped\n", who, MAX_TOP_M); say(t, "TOO HIGH"); return 0; }
    select_saved_course(t); /* append to a saved course, even on the first drop after startup */
    race_original();
    if (g_ng >= MAXG) { printf("%s drop: course full (%d)\n", who, MAXG); say(t, "COURSE FULL"); return 0; }
    float c[3] = {g_pos[0] + ahead * fn, g_pos[1] + ahead * fe, -h};
    gate_t g;
    ned_to_ll(c, &g.lat, &g.lon);
    g.h = h;
    g.hdg = atan2f(fe, fn);
    g.half = GATE_HALF;
    g.ring = 0;
    g.rgb = GATE_RGB;
    g_gates[g_ng++] = g;
    g_from.hash = 0;
    course_save();
    race_reset(1);
    printf("%s drop: gate %d, %.0f m ahead, centre %.1f m up, heading %.0f deg\n", who, g_ng, ahead, h,
           g.hdg * 180 / M_PI);
    char s[32];
    snprintf(s, sizeof(s), "GATE %d", g_ng);
    say(t, s);
    return 1;
}

/* A course file from ghostgates-pc: "N north east up heading size [ring] [#RRGGBB]" lines, metres from the simulator's
   Home Point, where the simulated drone faces north, and for a GPS track a "# gps: lat lon" line (degrees):
   the editor's Home Point on its map. */
typedef struct { float north, east, up, hdg, size; int ring; } traw;
typedef struct {
    traw raw[MAXG];
    uint32_t rgb[MAXG], hash; /* hash: of the gates and the GPS spot, not the colours; never 0 */
    int n, extra, gps, p2p;
    double lat0, lon0;
    char name[CORE_COURSE_NAME];
} track_t;
static uint32_t fnv(uint32_t h, const void *p, size_t n) {
    for (const unsigned char *b = p; n--; b++) h = (h ^ *b) * 16777619u;
    return h;
}
static void addons_track_begin(void);
static int addons_track_line(const char *line);
static int addons_track_lay(double lat, double lon, float yaw);
static void preview_limits(const char *line, gate_limits_t *limits) {
    for (int i = 0; i < g_naddon; i++)
        if (g_addons[i]->preview_bounds) g_addons[i]->preview_bounds(line, limits);
}
static int track_parse(const char *path, track_t *k, gate_limits_t *limits) {
    memset(k, 0, sizeof(*k));
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    if (!limits) addons_track_begin();
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        double la, lo;
        if (!strncmp(line, "# name: ", 8)) {
            snprintf(k->name, sizeof(k->name), "%.*s", CORE_COURSE_NAME - 1, line + 8);
            k->name[strcspn(k->name, "\r\n")] = 0;
            continue;
        }
        if (!strncmp(line, "# route: point", 14)) { k->p2p = 1; continue; }
        if (sscanf(line, " # gps: %lf %lf", &la, &lo) == 2 && fabs(la) <= 85 && fabs(lo) <= 180) {
            k->gps = 1, k->lat0 = la * M_PI / 180, k->lon0 = lo * M_PI / 180;
            continue;
        }
        float north, east, up, hdg, size = 2 * GATE_HALF;
        char shape[16] = "";
        const char *start = line + strspn(line, " \t");
        if (*start == '#') {
            if (limits) preview_limits(start, limits);
            else addons_track_line(start);
            continue;
        }
        if (sscanf(line, " N %f %f %f %f %f %15s", &north, &east, &up, &hdg, &size, shape) < 4) continue;
        if (k->n == MAXG) { k->extra++; continue; }
        k->raw[k->n] = (traw){north, east, up, hdg, size, !strcmp(shape, "ring")};
        k->rgb[k->n++] = line_rgb(line);
    }
    fclose(f);
    k->hash = fnv(2166136261u, k->raw, k->n * sizeof(traw));
    if (k->gps) k->hash = fnv(fnv(k->hash, &k->lat0, sizeof(double)), &k->lon0, sizeof(double));
    if (k->p2p) k->hash = fnv(k->hash, "p2p", 3);
    if (!k->hash) k->hash = 1;
    return 1;
}
static int track_read(const char *path, track_t *k) { return track_parse(path, k, NULL); }
/* the track's gates with its Home Point at lat, lon (rad) and its north at yaw; how many */
static int track_gates(const track_t *k, double lat, double lon, float yaw, gate_t *out, int *skipped) {
    float cy = cosf(yaw), sy = sinf(yaw);
    double coslat = cos(lat);
    int n = 0;
    *skipped = k->extra;
    for (int i = 0; i < k->n; i++) {
        const traw *r = &k->raw[i];
        gate_t g;
        g.half = r->size > 1 && r->size < 30 ? r->size / 2 : GATE_HALF;
        g.ring = r->ring;
        g.rgb = k->rgb[i];
        if (r->up + g.half > MAX_TOP_M || r->up < 0) { (*skipped)++; continue; }
        g.lat = lat + (r->north * cy - r->east * sy) / EARTH_R;
        g.lon = lon + (r->north * sy + r->east * cy) / (EARTH_R * coslat);
        g.hdg = wrapf(r->hdg * (float)M_PI / 180 + yaw);
        g.h = r->up;
        out[n++] = g;
    }
    return n;
}
/* these gates are the course now, laid out from track k at lat, lon, yaw (kept, so an edited version of the
   same course can go to the same place: core_refresh) */
static void track_use(double t, const track_t *k, const gate_t *gates, int n, double lat, double lon, float yaw) {
    race_original();
    /* Reopening the same GPS layout from COURSE is equivalent to resuming it via MODE. */
    char saved[CORE_COURSE_NAME];
    int resume = g_course_pending && k->gps && saved_course_header(saved) == k->hash && !strcasecmp(saved, k->name);
    g_course_pending = 0;
    memcpy(g_gates, gates, n * sizeof(gate_t));
    g_ng = n;
    g_p2p = k->p2p;
    snprintf(g_course_name, sizeof(g_course_name), "%s", k->name);
    g_from.hash = k->hash, g_from.lat = lat, g_from.lon = lon, g_from.yaw = yaw;
    addons_track_lay(lat, lon, yaw);
    course_save();
    race_reset(!resume);
    if (!g_have_origin) g_gates_pending = 1; /* recorded once the first fix gives the origin */
    else if (g_rec) fprintf(g_rec, "M %.3f clear\n", t - g_rec_t0), rec_gates();
}

/* Replace the course with a track. Its Home Point goes where the drone is now and its north straight ahead
   of the camera, so standing the drone where and how it starts in the simulator lays the track out as in the
   editor. A GPS track goes to its real place instead: each gate at its offset from that spot, heading as
   drawn, wherever the drone is. 1 on success. */
static int place_track(double t, const char *path) {
    static track_t k;
    if (!track_read(path, &k)) { printf("cmd place: cannot read %s\n", path); return 0; }
    double lat = k.lat0, lon = k.lon0;
    float yaw = 0;
    if (!k.gps) {
        if (!g_pos_ok || !g_have_origin) { printf("cmd place: no GPS position yet, not placed\n"); say(t, "NO GPS"); return 0; }
        float fn = g_R[0][0], fe = g_R[1][0], fl = sqrtf(fn * fn + fe * fe);
        if (fl < 0.2f) { printf("cmd place: camera points straight up or down, not placed\n"); return 0; }
        yaw = atan2f(fe / fl, fn / fl);
        ned_to_ll(g_pos, &lat, &lon);
    }
    gate_t gates[MAXG];
    int skipped, n = track_gates(&k, lat, lon, yaw, gates, &skipped);
    if (n == 0) { printf("cmd place: no usable gates in %s\n", path); say(t, "NO GATES"); return 0; }
    track_use(t, &k, gates, n, lat, lon, yaw);
    int rings = 0, coloured = 0;
    for (int i = 0; i < n; i++) rings += g_gates[i].ring, coloured += g_gates[i].rgb != GATE_RGB;
    printf("cmd place: \"%s\": %d square gates, %d rings, %d with their own colour; %s\n",
           k.name[0] ? k.name : "untitled", n - rings, rings, coloured,
           ROUTE ? g_route->how : "gate 1 is the start/finish");
    const char *why = skipped ? " (some gates skipped: over 200 ft, below ground or over the limit)" : "";
    if (k.gps) {
        printf("cmd place: %d gates, GPS track at %.6f %.6f%s\n", n, lat * 180 / M_PI, lon * 180 / M_PI, why);
        if (g_pos_ok && g_have_origin) {
            float c[3];
            gate_c(0, c);
            printf("cmd place: gate 1 is %.0f m from the drone\n", hypotf(c[0] - g_pos[0], c[1] - g_pos[1]));
        } else {
            printf("cmd place: no GPS position yet, so the distance to the track is unknown\n");
        }
    } else {
        printf("cmd place: %d gates, track north at %.0f deg%s\n", n, yaw * 180 / M_PI, why);
    }
    char s[32];
    snprintf(s, sizeof(s), "TRACK %d GATES", n);
    say(t, s);
    return 1;
}

/* The course in use may have been edited on the PC and sent again: bring it up to date from the library course
   with its title. New colours go straight on and keep the records. Moved, added or removed gates are laid out
   again in the same place, which clears the records like laying it out by hand, and wait until a run is over.
   A course whose gates were changed on the goggles (a gate dropped) is the pilot's own and is left alone.
   Checked when the pilot activates the saved course and after sending courses ("refresh"). */
static double g_refresh_at; /* > 0: do it then, a run was on */
static int run_on(void);
static int track_is_gps(const char *path) {
    static track_t k;
    return track_read(path, &k) && k.gps && k.n;
}
/* Goggles that never had a course, and exactly one sent to them, with its own place on the map: there is nothing to
   choose, so it is laid out. Not again once there is a course.txt: the pilot may have cleared it. */
static int first_course(double t, char nm[][CORE_COURSE_NAME], char pt[][CORE_COURSE_PATH]) {
    FILE *f = fopen(g_course, "r");
    if (f) { fclose(f); return 0; }
    if (run_on() || !core_courses || core_courses(nm, pt, CORE_MAXCOURSES) != 1 || !track_is_gps(pt[0])) return 0;
    printf("course update: nothing is laid out and \"%s\" is the only course here: laying it out\n", nm[0]);
    return place_track(t, pt[0]);
}
/* The course laid out is no longer among the goggles' courses: a sync took it off. Its gates go too (the owner,
   2026-12-14: gates of a course that is not in the menu are wrong), unless it only got another title, or its gates were
   changed on the goggles. Without a course.txt the goggles are as new: a single GPS course is laid out by itself. */
static void course_gone(double t, char nm[][CORE_COURSE_NAME], char pt[][CORE_COURSE_PATH], int nlib) {
    static track_t k;
    if (!g_from.hash || !core_courses || nlib >= CORE_MAXCOURSES) { /* the pilot's own; or a full list, which may not show all */
        printf("course update: \"%s\" is not among the goggles' courses, left as it is\n", g_course_name);
        return;
    }
    for (int i = 0; i < nlib; i++) {
        if (!track_read(pt[i], &k) || k.hash != g_from.hash) continue;
        printf("course update: \"%s\" is called \"%s\" now\n", g_course_name, nm[i]);
        snprintf(g_course_name, sizeof(g_course_name), "%s", nm[i]);
        course_save();
        return;
    }
    if (run_on()) {
        printf("course update: \"%s\" was taken off the goggles; its gates go once this run is over\n", g_course_name);
        g_refresh_at = t + 8;
        return;
    }
    printf("course update: \"%s\" was taken off the goggles, its gates are cleared\n", g_course_name);
    g_ng = 0, g_p2p = 0, g_course_name[0] = 0, g_from.hash = 0, g_gates_pending = 0;
    addons_course_clear();
    remove(g_course);
    race_reset(1);
    if (g_rec) fprintf(g_rec, "M %.3f clear\n", t - g_rec_t0);
    if (!first_course(t, nm, pt)) say(t, "COURSE REMOVED");
}
static void refresh_original(double t) {
    static char nm[CORE_MAXCOURSES][CORE_COURSE_NAME], pt[CORE_MAXCOURSES][CORE_COURSE_PATH];
    static track_t k;
    g_refresh_at = 0;
    if (g_course_pending) return; /* a library sync alone must not activate any gates */
    if (!g_ng && g_course && first_course(t, nm, pt)) return;
    if (!g_ng || !g_course_name[0]) {
        printf("course update: no titled course is laid out%s\n", g_ng ? "" : "; pick one under COURSE in the goggles menu");
        return;
    }
    int nlib = core_courses ? core_courses(nm, pt, CORE_MAXCOURSES) : 0, at = 0;
    while (at < nlib && strcasecmp(nm[at], g_course_name)) at++;
    if (at == nlib) { course_gone(t, nm, pt, nlib); return; }
    if (!track_read(pt[at], &k)) { printf("course update: cannot read %s\n", pt[at]); return; }
    if (!k.name[0]) snprintf(k.name, sizeof(k.name), "%s", nm[at]);
    if (!g_from.hash && !k.gps) {
        printf("course update: \"%s\" left as it is (changed on the goggles, or laid out by an older ghostgates); pick it under COURSE to lay it out again\n", g_course_name);
        return;
    }
    double lat = k.gps ? k.lat0 : g_from.lat, lon = k.gps ? k.lon0 : g_from.lon;
    float yaw = k.gps ? 0 : g_from.yaw;
    gate_t gates[MAXG];
    int skipped, n = track_gates(&k, lat, lon, yaw, gates, &skipped), adopt = 0;
    if (!n) { printf("course update: no usable gates in %s, left as it is\n", pt[at]); return; }
    if (!g_from.hash) { /* no note of where it came from: it is this course if every gate is where the file has it */
        adopt = n == g_ng && g_p2p == k.p2p;
        for (int i = 0; adopt && i < n; i++) {
            const gate_t *a = &gates[i], *b = &g_gates[i];
            adopt = fabs(a->lat - b->lat) * EARTH_R < 0.1 && fabs(a->lon - b->lon) * EARTH_R < 0.1 && fabsf(a->h - b->h) < 0.11f &&
                    fabsf(a->half - b->half) < 0.06f && fabsf(wrapf(a->hdg - b->hdg)) < 0.004f && a->ring == b->ring;
        }
        if (!adopt) {
            printf("course update: \"%s\" left as it is (its gates differ from the sent course: changed on the goggles, or laid out by an older ghostgates); pick it under COURSE to lay it out again\n", g_course_name);
            return;
        }
        g_from.hash = k.hash, g_from.lat = lat, g_from.lon = lon, g_from.yaw = yaw;
    }
    if (g_from.hash == k.hash && n == g_ng) {
        int changed = 0, own = addons_track_lay(lat, lon, yaw); /* own: an add-on's lines changed */
        for (int i = 0; i < n; i++) changed += g_gates[i].rgb != gates[i].rgb, g_gates[i].rgb = gates[i].rgb;
        if (changed || adopt || own) course_save();
        if (changed) say(t, "COLOURS UPDATED");
        else if (own) say(t, "COURSE UPDATED");
        if (changed) printf("course update: \"%s\": new colour on %d gate%s, records kept\n", g_course_name, changed, changed == 1 ? "" : "s");
        if (own) printf("course update: \"%s\": an add-on's part of it changed, records kept\n", g_course_name);
        if (!changed && !own) printf("course update: \"%s\" is up to date\n", g_course_name);
        return;
    }
    if (run_on()) {
        printf("course update: \"%s\" has moved gates; laid out again once this run is over\n", g_course_name);
        g_refresh_at = t + 8;
        return;
    }
    track_use(t, &k, gates, n, lat, lon, yaw);
    printf("course update: \"%s\" laid out again in the same place with its %d edited gates, records cleared%s\n", g_course_name, n,
           skipped ? " (some gates skipped: over 200 ft, below ground or over the limit)" : "");
    say(t, "COURSE UPDATED");
}

static void core_refresh(double t) {
    race_preview_revision++;
    int d = g_difficulty;
    if (d && run_on()) { g_refresh_at = t + 8; return; }
    race_original();
    refresh_original(t);
    if (d && g_ng) race_apply_level(t, d);
}

static void session_init(void) {
    g_difficulty = g_start_difficulty = 0;
    g_mode = MODE_FREE, g_run = RUN_IDLE;
    g_course_pending = 1, g_refresh_at = 0, g_gates_pending = 0;
    g_ng = 0, g_p2p = 0, g_from.hash = 0;
    g_course_name[0] = g_start_course[0] = 0;
    g_msg[0] = g_sub[0] = 0, g_nhist = 0, g_flash_gate = -1;
    addons_course_clear();
    race_reset(0);
}

static void select_saved_course(double t) {
    if (!g_course_pending) return;
    g_course_pending = 0;
    if (!g_course) return;
    course_load();
    race_reset(0);
    if (g_ng) {
        if (g_have_origin) rec_gates();
        else g_gates_pending = 1;
    }
    core_refresh(t);
}

static void rec_gates(void) {
    if (!g_rec) return;
    for (int i = 0; i < g_ng; i++) {
        float c[3];
        gate_c(i, c);
        fprintf(g_rec, "g0 %.2f %.2f %.1f %.1f %.1f\n", c[0], c[1], g_gates[i].h, g_gates[i].hdg * 180 / M_PI, 2 * g_gates[i].half);
    }
}

/* ---------------- challenges and runs ---------------- */
typedef struct { float c[3], hdg, radius; } ring_t;
static ring_t g_ring[2];      /* the ring to fly through, and the one after it */
static int g_rings_n, g_rings_sec, g_rings_bull;
static float g_rings_clock;
static double g_ring_flash_t = -9;
static float g_ch_org[3];     /* where the run started */
static const int CH_DIAMETERS[] = {40, 60, CH_DIAMETER};
enum { N_CH_DIAMETERS = sizeof(CH_DIAMETERS) / sizeof(CH_DIAMETERS[0]) };
static int g_area = N_CH_DIAMETERS - 1;
static float g_ch_range = CH_DIAMETER * 0.5f; /* horizontal radius, fixed at Start */
static int g_legacy_arena_radius;

static float arena_radius(void) { return CH_DIAMETERS[g_area] * (g_legacy_arena_radius ? 1.f : 0.5f); }

void core_replay_legacy_arena(int legacy_radius) {
    g_legacy_arena_radius = legacy_radius != 0;
    g_ch_range = arena_radius();
}

/* the camera's heading, or the FC's when the camera points straight up or down */
static float fwd_hdg(void) {
    float fn = g_R[0][0], fe = g_R[1][0];
    if (fn * fn + fe * fe > 0.04f) return atan2f(fe, fn);
    return g_fn ? g_fs[g_fhead].hdg : 0;
}
static float clamp_h(float up) { return up < CH_MIN_H ? CH_MIN_H : up > CH_MAX_H ? CH_MAX_H : up; }

/* Keep a moving or placed target inside the horizontal play area. */
static int ch_limit(float *n, float *e, float range) {
    float dn = *n - g_ch_org[0], de = *e - g_ch_org[1];
    float d2 = dn * dn + de * de;
    if (d2 <= range * range) return 0;
    float scale = range / sqrtf(d2);
    *n = g_ch_org[0] + dn * scale;
    *e = g_ch_org[1] + de * scale;
    return 1;
}

/* d metres from `from` towards heading h, turned back towards the start if it would leave the area */
static void ch_place(const float from[3], float h, float d, float turn, float range, float out[2], float *hdg) {
    float n = from[0] + d * cosf(h), e = from[1] + d * sinf(h);
    float on = n - g_ch_org[0], oe = e - g_ch_org[1];
    if (on * on + oe * oe > range * range) {
        h = atan2f(g_ch_org[1] - from[1], g_ch_org[0] - from[0]) + turn * 0.3f;
        n = from[0] + d * cosf(h), e = from[1] + d * sinf(h);
    }
    if (ch_limit(&n, &e, range) && hdg) h = atan2f(e - from[1], n - from[0]);
    out[0] = n, out[1] = e;
    if (hdg) *hdg = h;
}

static void ring_place(ring_t *r, const float from[3], float hdg0, int index) {
    int first = index == 0;
    float turn = first ? 0 : (frand() * 2 - 1) * 0.9f; /* up to 52 deg left or right */
    float d = first ? 15.f : 18.f + 12.f * frand();
    float ne[2], h;
    r->radius = fmaxf(RING_MIN_R, RING_R - 0.12f * fmaxf(0, index - 2));
    float limit = g_legacy_arena_radius ? g_ch_range : g_ch_range - r->radius;
    ch_place(from, hdg0 + turn, d, turn, limit, ne, &h);
    float up = clamp_h(-from[2] + (first ? 0 : (frand() * 2 - 1) * 4));
    r->c[0] = ne[0], r->c[1] = ne[1], r->c[2] = -up, r->hdg = h;
}


static void rings_step(double t, float dt) {
    g_rings_clock -= dt;
    float off;
    if (g_pos_ok && g_prev_ok && plane_crossed(g_ring[0].c, g_ring[0].hdg, g_ring[0].radius, 1, &off)) {
        g_rings_n++;
        float bonus = 5.0f - 0.2f * g_rings_n; /* less time per ring as the run goes on */
        if (bonus < 1.5f) bonus = 1.5f;
        /* through the middle: a second more, two from the third in a row on */
        int bull = off < RING_BULL * g_ring[0].radius / RING_R;
        g_rings_bull = bull ? g_rings_bull + 1 : 0;
        if (bull) bonus += g_rings_bull >= 3 ? 2 : 1;
        g_rings_clock += bonus;
        g_ring_flash_t = t;
        char s[40];
        if (g_rings_bull > 1) snprintf(s, sizeof(s), "BULLSEYE X%d  +%.1f S", g_rings_bull, bonus);
        else snprintf(s, sizeof(s), "%s+%.1f S", bull ? "BULLSEYE  " : "", bonus);
        sub(t, bull ? 0xFFFFD020u : 0xFF40FF60u, s);
        beep(bull ? 2 : 1);
        if (g_rec) fprintf(g_rec, "P %.3f ring %d %.1f\n", t - g_rec_t0, g_rings_n, off);
        g_ring[0] = g_ring[1];
        ring_place(&g_ring[1], g_ring[0].c, g_ring[0].hdg, g_rings_n + 1);
    }
    int sec = (int)ceilf(g_rings_clock);
    if (sec <= 3 && sec > 0 && sec != g_rings_sec) beep(1); /* the last three seconds */
    g_rings_sec = sec;
    if (g_rings_clock <= 0) { g_rings_clock = 0; run_finish(t, (float)g_rings_n); }
}


static int more_is_better(int mode) { return g_modes[mode]->more_is_better; }

static void run_go(double t) {
    g_run = RUN_GO, g_run_t0 = t, g_vmax = 0;
    beep(2);
    switch (g_mode) {
    case MODE_RACE: race_reset(0); g_nrlap = 0; break;
    case MODE_RINGS: g_rings_clock = RINGS_START, g_rings_n = 0, g_rings_sec = 99, g_rings_bull = 0; break;
    default: if (AM->go) AM->go(t); break;
    }
    g_msg[0] = 0;
    printf("run: %s GO\n", MODE_NAME(g_mode));
    if (g_rec) fprintf(g_rec, "R %.3f go %s\n", t - g_rec_t0, MODE_NAME(g_mode));
}

/* another mode or run: what the add-ons left on screen goes */
static void addons_clear(void) { for (int i = 0; i < g_naddon; i++) if (g_addons[i]->clear) g_addons[i]->clear(); }
static void addons_course_clear(void) { for (int i = 0; i < g_naddon; i++) if (g_addons[i]->course_clear) g_addons[i]->course_clear(); }
static int addons_course_line(const char *line) {
    for (int i = 0; i < g_naddon; i++) if (g_addons[i]->course_line && g_addons[i]->course_line(line)) return 1;
    return 0;
}
static void addons_course_write(FILE *f) { for (int i = 0; i < g_naddon; i++) if (g_addons[i]->course_write) g_addons[i]->course_write(f); }
static void addons_track_begin(void) { for (int i = 0; i < g_naddon; i++) if (g_addons[i]->track_begin) g_addons[i]->track_begin(); }
static int addons_track_line(const char *line) {
    for (int i = 0; i < g_naddon; i++) if (g_addons[i]->track_line && g_addons[i]->track_line(line)) return 1;
    return 0;
}
static int addons_track_lay(double lat, double lon, float yaw) {
    int changed = 0;
    for (int i = 0; i < g_naddon; i++) if (g_addons[i]->track_lay) changed |= g_addons[i]->track_lay(lat, lon, yaw);
    return changed;
}

static void run_start(double t) {
    g_dial_start = g_dial_waiting = g_enter_start = 0;
    switch (g_mode) {
    case MODE_FREE: say(t, "FREE FLY"); return;
    case MODE_TRAIN: /* no countdown: the lap starts at gate 1 */
        if (!g_ng) { say(t, "NO GATES"); printf("run: training needs gates\n"); return; }
        race_reset(0);
        g_nhist = 0, g_vmax = 0, g_run = RUN_GO, g_run_t0 = t;
        say(t, "TRAINING");
        return;
    case MODE_RACE:
        if (!g_ng) { say(t, "NO GATES"); printf("run: race needs gates\n"); return; }
        break;
    default:
        if (!g_pos_ok) { say(t, "NO GPS"); printf("run: %s needs GPS\n", MODE_NAME(g_mode)); return; }
        break;
    }
    addons_clear();
    memcpy(g_ch_org, g_pos, 12);
    g_ch_range = arena_radius();
    if (g_mode == MODE_RINGS) { /* shown during the countdown, so the pilot can line up */
        ring_place(&g_ring[0], g_pos, fwd_hdg(), 0);
        ring_place(&g_ring[1], g_ring[0].c, g_ring[0].hdg, 1);
    } else if (AM->place) AM->place();
    g_run = RUN_COUNT, g_cd_t0 = t, g_cd_last = -1;
    g_msg[0] = 0;
    printf("run: %s countdown\n", MODE_NAME(g_mode));
}

static void run_abort(double t, int quiet) {
    if (g_run == RUN_IDLE) return;
    g_run = RUN_IDLE;
    if (g_mode == MODE_RACE || g_mode == MODE_TRAIN) race_reset(0);
    if (!(AM->abort && AM->abort(t, quiet)) && !quiet) say(t, "STOPPED");
    printf("run: %s stopped\n", MODE_NAME(g_mode));
}

/* what goes with the mode: what is picked in its list + 1, or the laps */
static int mode_opt(void) { return AM->run_opt ? AM->run_opt() + 1 : AM->nopt ? AM->opt + 1 : race_laps(); }

static void run_finish(double t, float score) {
    g_run = RUN_DONE, g_done_t = t, g_score = score;
    float *pb = chal_pb();
    if (more_is_better(g_mode)) g_score_pb = score > 0 && (!pb || score > *pb);
    else g_score_pb = !pb || *pb <= 0 || score < *pb;
    if (pb && g_score_pb) { *pb = score; chal_save(); }
    beep(3);
    g_msg[0] = 0;
    printf("run: %s finished, score %.2f%s\n", MODE_NAME(g_mode), score, g_score_pb ? " (best)" : "");
    if (g_rec) fprintf(g_rec, "R %.3f done %s %.2f %d\n", t - g_rec_t0, MODE_NAME(g_mode), score, g_score_pb);
    if (g_results_path) {
        /* session mode score best top_kmh n x1..xn (n laps for a race; for a mode with a list, what was picked in it + 1) */
        FILE *f = fopen(g_results_path, "a");
        if (f) {
            int n = g_mode == MODE_RACE ? g_nrlap : AM->nopt ? mode_opt() : 0;
            fprintf(f, "%s %s %.2f %d %.0f %d", g_session ? g_session : "-", MODE_NAME(g_mode), score, g_score_pb,
                    g_vmax * 3.6f, n);
            for (int i = 0; i < n && g_mode == MODE_RACE; i++) fprintf(f, " %.2f", g_rlap[i]);
            if (g_mode == MODE_RACE && g_difficulty) fprintf(f, " %s", race_level_names[g_difficulty]);
            fprintf(f, "\n");
            fclose(f);
        }
    }
}

/* opt: the laps of a race, or what to pick in the mode's list + 1; 0 keeps it */
static void mode_set(double t, int k, int opt) {
    run_abort(t, 1);
    race_original();
    g_start_difficulty = 0;
    addons_clear();
    g_dial_start = g_dial_waiting = g_enter_start = 0;
    if (k != g_mode) g_start_course[0] = 0;
    g_mode = k;
    if (k == MODE_RACE && opt > 0) g_race_laps = opt > MAXRL ? MAXRL : opt;
    if (opt > 0 && opt <= AM->nopt) AM->opt = opt - 1;
    if (g_course_pending && (k == MODE_FREE || k == MODE_TRAIN || k == MODE_RACE)) select_saved_course(t);
    else race_reset(0);
    g_nhist = 0;
    char s[32];
    if (k == MODE_RACE && ROUTE) snprintf(s, sizeof(s), "%s", g_route->race);
    else if (k == MODE_RACE) snprintf(s, sizeof(s), "RACE %d LAP%s", g_race_laps, g_race_laps > 1 ? "S" : "");
    else if (AM->name_now) AM->name_now(s, sizeof(s));
    else snprintf(s, sizeof(s), "%s", AM->title);
    say(t, s);
    if (k == MODE_RACE) printf("mode: race, %d laps%s\n", race_laps(), ROUTE ? g_route->note : "");
    else if (AM->nopt) printf("mode: %s, %s\n", AM->name, AM->opt_name[AM->opt]);
    else printf("mode: %s\n", MODE_NAME(k));
}

static double g_mode_last;
static void modes_step(double t) {
    float dt = (float)(t - g_mode_last);
    g_mode_last = t;
    if (dt > 0.2f || dt < 0) dt = 0;
    if (g_fn) {
        const fsample *f = &g_fs[g_fhead];
        g_speed = sqrtf(f->vn * f->vn + f->ve * f->ve + f->vd * f->vd);
        if (g_run == RUN_GO && g_speed > g_vmax) g_vmax = g_speed;
    }
    if (g_run == RUN_COUNT) {
        int k = (int)floor(t - g_cd_t0);
        if (k != g_cd_last && k < (int)CD_SEC) beep(1);
        g_cd_last = k;
        if (t - g_cd_t0 >= CD_SEC) run_go(t);
        return;
    }
    if (g_run != RUN_GO) return;
    if (g_mode == MODE_RINGS) rings_step(t, dt);
    else if (AM->step) AM->step(t, dt);
}

/* The colour of the HUD and the menu. Orange, the pilot's pick (2026-12-12) over the old green, which is what
   grass is made of; magenta FF4FD8 has more contrast still with the worst of grass, sky and cloud. */
#ifndef UI_RGB
#define UI_RGB 0xFF7A1Au
#endif
#define UI(alpha) ((uint32_t)(alpha) << 24 | UI_RGB)

/* ---------------- drawing ----------------
   Everything is anti-aliased and blended over what is already drawn (the plane is straight-alpha ARGB over
   the video). put() is the one pixel write: plain "over", except that a pixel already holding the same
   colour keeps the larger alpha, so the joints of a polyline (gate edges, the horizon, rings) don't bead.

   A frame is first written down as a list of shapes (linee, discf, tri, panel, text add one each), then the
   screen's strips of STRIP rows are drawn by core_threads() threads side by side: each thread takes the next free
   strip and draws every shape that touches it, in order, only inside it. No pixel is shared, so the picture is
   the same to the bit for any number of threads. The r_ functions do the drawing, for rows ya to yb - 1. */
/* Per row, the x range drawn this frame (x0 > x1: nothing). The next frame clears only that, and ghostgates.c
   copies only that (and what it must clear) to the display: copying whole frames cost 8 ms. */
static int16_t g_dx0[H], g_dx1[H];
static inline void dirty(int x, int y) {
    if (x < g_dx0[y]) g_dx0[y] = (int16_t)x;
    if (x > g_dx1[y]) g_dx1[y] = (int16_t)x;
}
void core_dirty(const int16_t **x0, const int16_t **x1) { *x0 = g_dx0, *x1 = g_dx1; }
/* Source over a different, non-transparent pixel. sa is the source alpha after applying coverage. */
static inline uint32_t blend_over(uint32_t c, unsigned sa, uint32_t d, unsigned da) {
    unsigned k = da * (255 - sa) / 255, oa = sa + k;
    unsigned r = (((c >> 16) & 255) * sa + ((d >> 16) & 255) * k) / oa;
    unsigned g = (((c >> 8) & 255) * sa + ((d >> 8) & 255) * k) / oa;
    unsigned b = ((c & 255) * sa + (d & 255) * k) / oa;
    return oa << 24 | r << 16 | g << 8 | b;
}
/* under > 0: draw black under what is there, for the dark edges of the gates: pixels at least this opaque are left
   alone. Drawn after the colour, so a see-through line is not darkened and its joints still don't bead. */
static inline void putu(int x, int y, uint32_t c, unsigned cov, unsigned under) {
    if ((unsigned)x >= W || (unsigned)y >= H) return;
    unsigned sa = ((c >> 24) * cov + 127) / 255;
    if (!sa) return;
    uint32_t *p = g_px + y * W + x, d = *p, rgb = c & 0xFFFFFFu;
    unsigned da = d >> 24;
    if (under && da) {
        if (da >= under) return;
        if (d & 0xFFFFFFu) { /* the soft edge of a line: the black shows through it */
            unsigned oa = da + sa * (255 - da) / 255;
            *p = oa << 24 | (((d >> 16) & 255) * da / oa) << 16 | (((d >> 8) & 255) * da / oa) << 8 | (d & 255) * da / oa;
            return;
        }
    }
    dirty(x, y);
    if (!da || sa == 255) { *p = sa << 24 | rgb; return; }
    if ((d & 0xFFFFFFu) == rgb) { if (sa > da) *p = sa << 24 | rgb; return; }
    *p = blend_over(c, sa, d, da);
}
static inline void put(int x, int y, uint32_t c, unsigned cov) { putu(x, y, c, cov, 0); }
/* a run of full-coverage pixels [xa, xb] on row y: put(..., 255) without the per-pixel overhead */
static void span(int y, int xa, int xb, uint32_t c) {
    if ((unsigned)y >= H || xb < xa) return;
    if (xa < 0) xa = 0;
    if (xb > W - 1) xb = W - 1;
    /* a run wholly off one side is empty once clamped: it must not mark the row dirty, or the row's range
       goes past the screen (x -3 on row 0 made ghostgates.c copy from before the buffer: the 2026-12-12 crash) */
    if (xb < xa) return;
    uint32_t *p = g_px + y * W, sa = c >> 24, rgb = c & 0xFFFFFFu;
    if (!sa) return;
    int empty = xb < g_dx0[y] || xa > g_dx1[y];
    dirty(xa, y), dirty(xb, y);
    /* The row was cleared before drawing. Fresh spans need no reads or alpha blends. */
    if (empty || sa == 255) { for (int x = xa; x <= xb; x++) p[x] = c; return; }
    /* Reuse the blend across a run of the same underlying colour, such as a bug's dark outer disc. */
    uint32_t last = 0, colour = c;
    for (int x = xa; x <= xb; x++) {
        uint32_t d = p[x];
        if (d != last) {
            unsigned da = d >> 24;
            if (!da) colour = c;
            else if ((d & 0xFFFFFFu) == rgb) colour = sa > da ? c : d;
            else colour = blend_over(c, sa, d, da);
            last = d;
        }
        p[x] = colour;
    }
}
static inline unsigned cov255(float a) { return a <= 0 ? 0 : a >= 1 ? 255 : (unsigned)(a * 255 + 0.5f); }

/* A line as a capsule: a + t*d (t in 0..1) and a radius. What every row needs is worked out once. */
typedef struct { float ax, ay, dx, dy, l2, len, il2, ilen, idx, idy, sx, sy; } seg_geom;
/* The x-interval of row py inside the capsule of radius rho; 0 if the row misses it. The capsule is convex, so
   its row is one interval: the hull of the band part and the two end discs. */
static inline int capsule_span(const seg_geom *g, float py, float rho, float *lo, float *hi) {
    float L = 1e30f, R = -1e30f, vy = py - g->ay;
    int ok = 0;
    if (g->l2 > 0) {
        float blo = -1e30f, bhi = 1e30f;
        if (g->idy != 0) { /* |cross| <= rho*len, cross = (x-ax)*dy - vy*dx */
            float m = g->ax + vy * g->sx, h = rho * g->len * fabsf(g->idy);
            blo = m - h, bhi = m + h;
        } else if (fabsf(vy * g->dx) > rho * g->len) blo = 1, bhi = 0;
        if (g->idx != 0) { /* 0 <= dot <= l2, dot = (x-ax)*dx + vy*dy */
            float x0 = g->ax - vy * g->sy, x1 = x0 + g->l2 * g->idx;
            blo = fmaxf(blo, fminf(x0, x1)), bhi = fminf(bhi, fmaxf(x0, x1));
        } else if (vy * g->dy < 0 || vy * g->dy > g->l2) blo = 1, bhi = 0;
        if (blo <= bhi) L = blo, R = bhi, ok = 1;
    }
    float q = rho * rho - vy * vy;
    if (q >= 0) { float sq = sqrtf(q); L = fminf(L, g->ax - sq), R = fmaxf(R, g->ax + sq), ok = 1; }
    vy -= g->dy, q = rho * rho - vy * vy;
    if (q >= 0) { float sq = sqrtf(q), cx = g->ax + g->dx; L = fminf(L, cx - sq), R = fmaxf(R, cx + sq), ok = 1; }
    *lo = L, *hi = R;
    return ok;
}

/* A line's colour with a dark edge EDGE_W wide on both sides, ready mixed for the pixels where the colour ends
   (in) and where the edge ends (out), by how much of the pixel is covered. */
#define EDGE_W 2.0f
#define EDGE_N 32
typedef struct { uint32_t in[EDGE_N + 1], out[EDGE_N + 1]; unsigned ea, under; } edge_t;
static void edge_make(edge_t *e, uint32_t c, unsigned ea) {
    unsigned la = c >> 24;
    e->ea = ea, e->under = la * 9 / 10;
    for (unsigned i = 0; i <= EDGE_N; i++) {
        unsigned a = la * i / EDGE_N, oa = a + ea * (255 - a) / 255;
        e->in[i] = oa << 24 | (((c >> 16) & 255) * a / oa) << 16 | (((c >> 8) & 255) * a / oa) << 8 | (c & 255) * a / oa;
        e->out[i] = (ea * i / EDGE_N) << 24;
    }
}

/* A line of width w with round ends, between pixel-centre coordinates, and with e its dark edges, put under
   what is there (see putu); on empty screen, so nearly everywhere, they are just looked up. Each row is worked out exactly: the solid
   middle is filled straight, and only the pixels at its edges get the distance maths, stepped along the row. */
static void r_line(float ax, float ay, float bx, float by, float w, uint32_t c, const edge_t *e, int ya, int yb) {
    float dx = bx - ax, dy = by - ay;
    float r = w * 0.5f < 0.6f ? 0.6f : w * 0.5f, l2 = dx * dx + dy * dy, len = sqrtf(l2);
    seg_geom g = {ax, ay, dx, dy, l2, len, l2 > 0 ? 1 / l2 : 0, len > 0 ? 1 / len : 0,
                  fabsf(dx) > 1e-6f ? 1 / dx : 0, fabsf(dy) > 1e-6f ? 1 / dy : 0, 0, 0};
    g.sx = dx * g.idy, g.sy = dy * g.idx;
    float re = e ? r + EDGE_W : r, dt = dx * g.il2, dc = dy * g.ilen;
    int y0 = (int)floorf(fminf(ay, by) - re - 1), y1 = (int)ceilf(fmaxf(ay, by) + re + 1);
    if (y0 < ya) y0 = ya;
    if (y1 > yb - 1) y1 = yb - 1;
    for (int y = y0; y <= y1; y++) {
        float py = y + 0.5f, olo, ohi, ilo = 1, ihi = 0;
        if (!capsule_span(&g, py, re + 0.5f, &olo, &ohi)) continue;
        if (r > 0.5f && !capsule_span(&g, py, r - 0.5f, &ilo, &ihi)) ilo = 1, ihi = 0;
        int xa = (int)floorf(olo - 0.5f), xb = (int)ceilf(ohi - 0.5f);
        if (xa < 0) xa = 0;
        if (xb > W - 1) xb = W - 1;
        int sa = (int)ceilf(ilo - 0.5f), sb = (int)floorf(ihi - 0.5f); /* pixels whose centre is in the solid part */
        if (xa > xb) continue;
        if (sa <= sb) span(y, sa, sb, c);
        uint32_t *p = g_px + y * W;
        if (e) dirty(xa, y), dirty(xb, y);
        float px = xa + 0.5f, vy = py - ay;
        float t = ((px - ax) * dx + vy * dy) * g.il2, cr = ((px - ax) * dy - vy * dx) * g.ilen;
        for (int x = xa; x <= xb; x++, t += dt, cr += dc) {
            if (x >= sa && x <= sb) { t += dt * (sb - x), cr += dc * (sb - x), x = sb; continue; }
            float d;
            if (t >= 0 && t <= 1) d = fabsf(cr); /* beside the line: no root */
            else {
                float k = t < 0 ? 0 : 1, ex = x + 0.5f - ax - k * dx, ey = vy - k * dy;
                d = sqrtf(ex * ex + ey * ey);
            }
            if (!e) { put(x, y, c, cov255(r + 0.5f - d)); continue; }
            float ci = r + 0.5f - d, co = re + 0.5f - d;
            if (co <= 0) continue;
            if (!p[x]) {
                p[x] = ci > 0 ? e->in[ci >= 1 ? EDGE_N : (int)(ci * EDGE_N)] : e->out[co >= 1 ? EDGE_N : (int)(co * EDGE_N)];
                continue;
            }
            if (ci > 0) put(x, y, c, cov255(ci));
            putu(x, y, e->ea << 24, cov255(co), e->under);
        }
    }
}
static void r_disc(float cx, float cy, float r, uint32_t c, int ya, int yb) {
    int y0 = (int)floorf(cy - r - 1), y1 = (int)ceilf(cy + r + 1);
    if (y0 < ya) y0 = ya;
    if (y1 > yb - 1) y1 = yb - 1;
    for (int y = y0; y <= y1; y++) {
        float py = y + 0.5f - cy, hw2 = (r + 1) * (r + 1) - py * py;
        if (hw2 <= 0) continue;
        float hw = sqrtf(hw2);
        int xa = (int)floorf(cx - hw), xb = (int)ceilf(cx + hw);
        if (xa < 0) xa = 0;
        if (xb > W - 1) xb = W - 1;
        if (xa > xb) continue;
        /* The fully covered middle is one span. Only the soft perimeter needs per-pixel distance. */
        int solid_a = xb + 1, solid_b = xb;
        float inner = r - 0.5f, solid2 = inner * inner - py * py;
        if (inner > 0 && solid2 > 0) {
            float solid = sqrtf(solid2);
            solid_a = (int)ceilf(cx - solid - 0.5f);
            solid_b = (int)floorf(cx + solid - 0.5f);
            if (solid_a < xa) solid_a = xa;
            if (solid_b > xb) solid_b = xb;
        }
        for (int x = xa; x <= xb; x++) {
            if (x == solid_a && solid_a <= solid_b) {
                span(y, solid_a, solid_b, c);
                x = solid_b;
                continue;
            }
            float px = x + 0.5f - cx;
            put(x, y, c, cov255(r + 0.5f - sqrtf(px * px + py * py)));
        }
    }
}
static void r_tri(float ax, float ay, float bx, float by, float cx, float cy, uint32_t c, int ya, int yb) {
    float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
    if (fabsf(area) < 1) return;
    if (area < 0) { float tx = bx, ty = by; bx = cx, by = cy, cx = tx, cy = ty; } /* counter-clockwise */
    float px[3] = {ax, bx, cx}, py[3] = {ay, by, cy}, nx[3], ny[3], nc[3];
    for (int i = 0; i < 3; i++) { /* inward unit normal of each edge, as a distance function */
        int j = (i + 1) % 3;
        float ex = px[j] - px[i], ey = py[j] - py[i], l = sqrtf(ex * ex + ey * ey);
        nx[i] = -ey / l, ny[i] = ex / l, nc[i] = -(nx[i] * px[i] + ny[i] * py[i]);
    }
    int x0 = (int)floorf(fminf(ax, fminf(bx, cx))) - 1, x1 = (int)ceilf(fmaxf(ax, fmaxf(bx, cx))) + 1;
    int y0 = (int)floorf(fminf(ay, fminf(by, cy))) - 1, y1 = (int)ceilf(fmaxf(ay, fmaxf(by, cy))) + 1;
    for (int y = y0 < ya ? ya : y0; y <= y1 && y < yb; y++)
        for (int x = x0 < 0 ? 0 : x0; x <= x1 && x < W; x++) {
            float qx = x + 0.5f, qy = y + 0.5f, m = 1e9f;
            for (int i = 0; i < 3; i++) m = fminf(m, nx[i] * qx + ny[i] * qy + nc[i]);
            if (m > -0.5f) put(x, y, c, cov255(m + 0.5f));
        }
}

/* A filled triangle with a repeating two-tone pattern. Work out each row's coverage and
   phase once, then fill whole spans. Very fine bands blend into a uniform tint. */
static void r_banded_tri(const float p[6], const float phase[3], uint32_t bright, unsigned shade, int ya, int yb) {
    float dx1 = p[2] - p[0], dy1 = p[3] - p[1], dx2 = p[4] - p[0], dy2 = p[5] - p[1];
    float det = dx1 * dy2 - dy1 * dx2;
    if (fabsf(det) < 0.5f) return;
    float v1 = phase[1] - phase[0], v2 = phase[2] - phase[0];
    float dx = (v1 * dy2 - v2 * dy1) / det, dy = (dx1 * v2 - dx2 * v1) / det, base = phase[0];
    if (dx < 0) dx = -dx, dy = -dy, base = 0.5f - base;
    uint32_t rgb = bright & 0xFFFFFFu;
    uint32_t ink[2] = {bright, shade << 24 | rgb};
    uint32_t average = ((shade + (bright >> 24)) / 2) << 24 | rgb;
    int flat = dx * dx + dy * dy > 0.075f;
    float inv_dx = dx >= 1e-5f ? 1 / dx : 0, width = 0.5f * inv_dx;
    float low[3], high[3], slope[3];
    for (int i = 0, j = 2; i < 3; j = i++) {
        float ay = p[2 * i + 1], by = p[2 * j + 1];
        low[i] = fminf(ay, by), high[i] = fmaxf(ay, by);
        slope[i] = ay == by ? 0 : (p[2 * j] - p[2 * i]) / (by - ay);
    }
    for (int y = ya; y < yb; y++) {
        float py = y + 0.5f, lo = W, hi = 0;
        for (int i = 0; i < 3; i++) {
            if (py < low[i] || py >= high[i]) continue;
            float x = p[2 * i] + slope[i] * (py - p[2 * i + 1]);
            lo = fminf(lo, x), hi = fmaxf(hi, x);
        }
        int x = (int)ceilf(fmaxf(0, lo) - 0.5f), end = (int)ceilf(fminf(W, hi) - 0.5f);
        if (x >= end) continue;
        if (flat) { span(y, x, end - 1, average); continue; }
        float v = base + (x + 0.5f - p[0]) * dx + (py - p[1]) * dy;
        int band = (int)floorf(2 * v);
        if (!inv_dx) { span(y, x, end - 1, ink[band & 1]); continue; }
        float edge = x + ((band + 1) * 0.5f - v) * inv_dx;
        for (; x < end; band++, edge += width) {
            int next = (int)ceilf(fminf(end, edge));
            if (next <= x) next = x + 1;
            span(y, x, next - 1, ink[band & 1]);
            x = next;
        }
    }
}

#define PANEL_CUT 36 /* px, the cut corners of the big panels */
/* The look's panel: the rectangle [x0,x1) x [y0,y1) with its top left and bottom right corners cut off at 45 degrees,
   cut px along each side (0: a plain rectangle); border bw > 0 draws only a border of that width, inside the edge.
   Per row, the pixels well inside are a run (span) and only those near the edge get the distance maths. */
static int panel_row(const int *r, float cut, float py, float s, float *a, float *b) { /* the part of a row (x from a to b) within signed distance s; 0: none */
    float up = py - r[1], dn = r[3] - py, sl = s * (float)M_SQRT2;
    if (up < -s || dn < -s) return 0;
    *a = r[0] + fmaxf(-s, cut - up - sl), *b = r[2] - fmaxf(-s, cut - dn - sl);
    return 1;
}
static void r_panel(const int *r, float cut, float bw, uint32_t c, int ya, int yb) {
    for (int y = r[1] < ya ? ya : r[1]; y < r[3] && y < yb; y++) {
        float py = y + 0.5f, up = py - r[1], dn = r[3] - py, a, b;
        if (!panel_row(r, cut, py, 0.5f, &a, &b)) continue;
        int xa = (int)ceilf(a - 0.5f), xb = (int)floorf(b - 0.5f);
        int ia = 1, ib = 0; /* bw > 0: nothing to draw in there; else: full coverage */
        if (panel_row(r, cut, py, bw > 0 ? -bw - 0.5f : -0.5f, &a, &b)) ia = (int)ceilf(a - 0.5f), ib = (int)floorf(b - 0.5f);
        if (xa < r[0]) xa = r[0];
        if (xb > r[2] - 1) xb = r[2] - 1;
        if (xa < 0) xa = 0;
        if (xb > W - 1) xb = W - 1;
        if (bw <= 0 && ia <= ib) span(y, ia > xa ? ia : xa, ib < xb ? ib : xb, c);
        for (int x = xa; x <= xb; x++) {
            if (x >= ia && x <= ib) { x = ib; continue; }
            float lf = x + 0.5f - r[0], rt = r[2] - x - 0.5f;
            float in = fminf(fminf(fminf(lf, rt), fminf(up, dn)), (fminf(lf + up, rt + dn) - cut) * (float)M_SQRT1_2); /* how far inside */
            put(x, y, c, cov255(bw > 0 ? fminf(in + 0.5f, bw + 0.5f - in) : in + 0.5f));
        }
    }
}

/* ---- text: Orbitron (tools/bake_font.py), capitals 6*sc px high with their top at y, a dark outline */
#include "font_orbitron.h"
#define NGLYPH ((int)(sizeof(FONT_G) / sizeof(FONT_G[0])))
static uint8_t *g_gpx;        /* every glyph unpacked */
static unsigned g_gat[NGLYPH];
static void font_init(void) {
    size_t total = 0;
    for (int i = 0; i < NGLYPH; i++) g_gat[i] = (unsigned)total, total += (size_t)FONT_G[i].w * FONT_G[i].h;
    g_gpx = malloc(total ? total : 1);
    if (!g_gpx) return;
    for (int i = 0; i < NGLYPH; i++) {
        const unsigned char *r = FONT_RLE + FONT_G[i].off;
        uint8_t *o = g_gpx + g_gat[i], *e = o + FONT_G[i].w * FONT_G[i].h;
        while (o < e) { int n = r[0]; memset(o, r[1], (size_t)(n < e - o ? n : e - o)); o += n, r += 2; }
    }
}
static int font_size(int sc) {
    int k = 0;
    for (int i = 1; i < FONT_NSIZES; i++)
        if (abs(FONT_SC[i] - sc) < abs(FONT_SC[k] - sc)) k = i;
    return k;
}
static const font_glyph_t *font_find(int k, char ch, int *gi) {
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
    for (; k >= 0; k--) /* a size without this character (the countdown's) uses the next size down */
        for (int i = FONT_FIRST[k]; i < FONT_FIRST[k + 1]; i++)
            if (FONT_G[i].ch == (unsigned char)ch) { *gi = i; return &FONT_G[i]; }
    return 0;
}
static int text_w(int sc, const char *s) {
    int k = font_size(sc), w = 0, gi;
    for (; *s; s++) { const font_glyph_t *g = font_find(k, *s, &gi); if (g) w += g->adv; }
    return w;
}
static void r_text(int x, int y, int sc, uint32_t c, const char *s, int ya, int yb) {
    if (!g_gpx) return;
    int k = font_size(sc), pen = x, gi, dark = !(c & 0xFFFFFFu); /* black text gets no outline */
    unsigned ca = c >> 24, oa = ca * 0xB0 / 255, rgb = c & 0xFFFFFFu;
    for (const char *p = s; *p; p++) {
        const font_glyph_t *g = font_find(k, *p, &gi);
        if (!g) continue;
        const uint8_t *b = g_gpx + g_gat[gi];
        for (int j = 0; j < g->h; j++) {
            int yy = y + g->y0 + j;
            if (yy < ya || yy >= yb) continue;
            for (int i = 0; i < g->w; i++) {
                unsigned v = b[j * g->w + i];
                if (!v) continue;
                /* the letter over its dark outline, as one colour: alpha A, colour scaled by af / A */
                unsigned af = ca * (v >> 4) / 15, ao = dark ? 0 : oa * (v & 15) / 15;
                unsigned A = af + ao * (255 - af) / 255;
                if (!A) continue;
                uint32_t col;
                if (af == A) col = A << 24 | rgb;
                else {
                    unsigned r = ((rgb >> 16) & 255) * af / A, gg = ((rgb >> 8) & 255) * af / A, bb = (rgb & 255) * af / A;
                    col = A << 24 | r << 16 | gg << 8 | bb;
                }
                put(pen + g->x0 + i, yy, col, 255);
            }
        }
        pen += g->adv;
    }
}

/* ---------------- the list of shapes, and the threads that draw it ---------------- */
enum { OP_LINE, OP_DISC, OP_TRI, OP_PANEL, OP_TEXT, OP_BAND };
typedef struct {
    uint8_t kind;
    int16_t y0, y1;   /* the rows it can touch, y0 to y1 */
    int32_t ref;      /* its edge in g_edges, or its text in g_chars; -1: none */
    uint32_t c;
    float f[6];
    union {
        int32_t i[4];
        struct { float phase[3]; unsigned shade; } band;
    };
} op_t;
#define MAXEDGE 256
static op_t *g_ops;
static int g_nops, g_capops;
static edge_t g_edges[MAXEDGE];
static int g_nedges;
static char g_chars[8192];
static int g_nchars;
static op_t *op_add(int kind, float y0, float y1, uint32_t c) {
    if (y1 < 0 || y0 > H - 1 || !(y0 == y0) || !(c >> 24)) return 0;
    if (g_nops == g_capops) {
        int cap = g_capops ? g_capops * 2 : 4096;
        op_t *n = realloc(g_ops, (size_t)cap * sizeof(op_t));
        if (!n) return 0;
        g_ops = n, g_capops = cap;
    }
    op_t *o = &g_ops[g_nops++];
    o->kind = (uint8_t)kind, o->ref = -1, o->c = c;
    o->y0 = (int16_t)(y0 < 0 ? 0 : y0), o->y1 = (int16_t)(y1 > H - 1 ? H - 1 : y1);
    return o;
}
static void linee(float ax, float ay, float bx, float by, float w, uint32_t c, const edge_t *e) {
    if (!(fabsf(bx - ax) <= 3 * W) || !(fabsf(by - ay) <= 3 * H)) return;
    float m = fmaxf(w * 0.5f, 0.6f) + (e ? EDGE_W : 0) + 3;
    op_t *o = op_add(OP_LINE, floorf(fminf(ay, by) - m), ceilf(fmaxf(ay, by) + m), c);
    if (!o) return;
    o->f[0] = ax, o->f[1] = ay, o->f[2] = bx, o->f[3] = by, o->f[4] = w;
    if (!e) return;
    /* the lines of one gate share their edge: keep it once */
    if (g_nedges && !memcmp(&g_edges[g_nedges - 1], e, sizeof(*e))) o->ref = g_nedges - 1;
    else if (g_nedges < MAXEDGE) g_edges[g_nedges] = *e, o->ref = g_nedges++;
}
static void discf(float cx, float cy, float r, uint32_t c) {
    op_t *o = op_add(OP_DISC, floorf(cy - r - 3), ceilf(cy + r + 3), c);
    if (o) o->f[0] = cx, o->f[1] = cy, o->f[2] = r;
}
static void tri(float ax, float ay, float bx, float by, float cx, float cy, uint32_t c) {
    op_t *o = op_add(OP_TRI, floorf(fminf(ay, fminf(by, cy))) - 3, ceilf(fmaxf(ay, fmaxf(by, cy))) + 3, c);
    if (o) o->f[0] = ax, o->f[1] = ay, o->f[2] = bx, o->f[3] = by, o->f[4] = cx, o->f[5] = cy;
}
FOR_ADDONS static void banded_tri(const float a[3], const float b[3], const float c[3], uint32_t bright, unsigned shade) {
    float left = fminf(a[0], fminf(b[0], c[0])), right = fmaxf(a[0], fmaxf(b[0], c[0]));
    if (right <= 0 || left >= W) return;
    op_t *o = op_add(OP_BAND, floorf(fminf(a[1], fminf(b[1], c[1]))), ceilf(fmaxf(a[1], fmaxf(b[1], c[1]))), bright);
    if (!o) return;
    o->f[0] = a[0], o->f[1] = a[1], o->f[2] = b[0], o->f[3] = b[1], o->f[4] = c[0], o->f[5] = c[1];
    o->band.phase[0] = a[2], o->band.phase[1] = b[2], o->band.phase[2] = c[2], o->band.shade = shade;
}
static void panel(int x0, int y0, int x1, int y1, float cut, float bw, uint32_t c) {
    op_t *o = op_add(OP_PANEL, (float)y0, (float)y1, c);
    if (o) o->i[0] = x0, o->i[1] = y0, o->i[2] = x1, o->i[3] = y1, o->f[0] = cut, o->f[1] = bw;
}
static void text(int x, int y, int sc, uint32_t c, const char *s) {
    size_t n = strlen(s) + 1;
    if (n < 2 || g_nchars + n > sizeof(g_chars)) return;
    op_t *o = op_add(OP_TEXT, (float)y - 4 * sc - 8, (float)y + 12 * sc + 8, c);
    if (!o) return;
    o->i[0] = x, o->i[1] = y, o->i[2] = sc, o->ref = g_nchars;
    memcpy(g_chars + g_nchars, s, n), g_nchars += (int)n;
}
static void linef(float ax, float ay, float bx, float by, float w, uint32_t c) { linee(ax, ay, bx, by, w, c, 0); }
static void line(int x0, int y0, int x1, int y1, int th, uint32_t c) {
    linef(x0 + 0.5f, y0 + 0.5f, x1 + 0.5f, y1 + 0.5f, (float)th, c);
}
static void disc(int cx, int cy, int r, uint32_t c) { discf(cx + 0.5f, cy + 0.5f, (r < 1 ? 1 : r) + 0.5f, c); }
FOR_ADDONS static void dot(int x, int y, int th, uint32_t c) { discf(x + 0.5f, y + 0.5f, th * 0.5f + 0.5f, c); }
FOR_ADDONS static void rect(int x0, int y0, int x1, int y1, uint32_t c) { panel(x0, y0, x1, y1, 0, 0, c); }

#define STRIP 40
#define MAXTHREADS 4
void (*core_rows)(int y0, int y1);
static void draw_strip(int ya, int yb) {
    for (int y = ya; y < yb; y++) {
        int a0 = g_dx0[y] < 0 ? 0 : g_dx0[y], a1 = g_dx1[y] > W - 1 ? W - 1 : g_dx1[y]; /* what the last frame drew */
        if (a0 <= a1) memset(g_px + y * W + a0, 0, (size_t)(a1 - a0 + 1) * 4);
        g_dx0[y] = W, g_dx1[y] = -1;
    }
    for (const op_t *o = g_ops, *e = g_ops + g_nops; o < e; o++) {
        if (o->y1 < ya || o->y0 >= yb) continue;
        const float *f = o->f;
        switch (o->kind) {
        case OP_LINE: r_line(f[0], f[1], f[2], f[3], f[4], o->c, o->ref < 0 ? 0 : &g_edges[o->ref], ya, yb); break;
        case OP_DISC: r_disc(f[0], f[1], f[2], o->c, ya, yb); break;
        case OP_TRI: r_tri(f[0], f[1], f[2], f[3], f[4], f[5], o->c, ya, yb); break;
        case OP_BAND: r_banded_tri(f, o->band.phase, o->c, o->band.shade, o->y0 > ya ? o->y0 : ya, o->y1 + 1 < yb ? o->y1 + 1 : yb); break;
        case OP_PANEL: r_panel(o->i, f[0], f[1], o->c, ya, yb); break;
        default: r_text(o->i[0], o->i[1], o->i[2], o->c, g_chars + o->ref, ya, yb); break;
        }
    }
    if (core_rows) core_rows(ya, yb);
}
#define NSTRIP ((H + STRIP - 1) / STRIP)
static int g_nthreads = 1, g_use = 1; /* started; drawing now */
#ifdef _WIN32
int core_threads(int n) { (void)n; return 1; } /* the replay tool: one is plenty */
static void draw_all(void) { for (int y = 0; y < H; y += STRIP) draw_strip(y, y + STRIP < H ? y + STRIP : H); }
#else
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_go = PTHREAD_COND_INITIALIZER, g_fin = PTHREAD_COND_INITIALIZER;
static int g_strip = NSTRIP, g_strips_done; /* the next strip to take; how many are finished */
static void take_strips(void) { /* with g_mu held */
    while (g_strip < NSTRIP) {
        int y = g_strip++ * STRIP;
        pthread_mutex_unlock(&g_mu);
        draw_strip(y, y + STRIP < H ? y + STRIP : H);
        pthread_mutex_lock(&g_mu);
        if (++g_strips_done == NSTRIP) pthread_cond_signal(&g_fin);
    }
}
static void *draw_thread(void *arg) {
    int me = (int)(intptr_t)arg;
    pthread_mutex_lock(&g_mu);
    for (;;) {
        while (g_strip >= NSTRIP || me >= g_use) pthread_cond_wait(&g_go, &g_mu);
        take_strips();
    }
    return 0;
}
int core_threads(int n) { /* n threads draw, the caller's included; returns how many really do */
    if (n > MAXTHREADS) n = MAXTHREADS;
    for (pthread_t th; g_nthreads < n; g_nthreads++) {
        if (pthread_create(&th, 0, draw_thread, (void *)(intptr_t)g_nthreads)) { printf("ghostgates: drawing thread %d did not start\n", g_nthreads + 1); break; }
        pthread_detach(th);
    }
    pthread_mutex_lock(&g_mu);
    g_use = n < 1 ? 1 : n < g_nthreads ? n : g_nthreads;
    pthread_mutex_unlock(&g_mu);
    return g_use;
}
static void draw_all(void) {
    pthread_mutex_lock(&g_mu);
    g_strip = 0, g_strips_done = 0;
    if (g_use > 1) pthread_cond_broadcast(&g_go);
    take_strips();
    while (g_strips_done < NSTRIP) pthread_cond_wait(&g_fin, &g_mu);
    pthread_mutex_unlock(&g_mu);
}
#endif

/* world vector from the camera (NED) -> camera frame */
static void to_cam(const float vw[3], float b[3]) {
    for (int i = 0; i < 3; i++) b[i] = g_R[0][i] * vw[0] + g_R[1][i] * vw[1] + g_R[2][i] * vw[2];
}
/* world vector (NED, from the camera) -> screen; 0 if outside the lens' 160 deg field */
static int projectf(const float vw[3], float *u, float *v) {
    float b[3];
    to_cam(vw, b);
    float rr = sqrtf(b[1] * b[1] + b[2] * b[2]);
    float th = atan2f(rr, b[0]);
    if (th > 1.40f) return 0;
    float k = rr > 1e-6f ? g_f * th / rr : 0;
    *u = W / 2 + k * b[1];
    *v = H / 2 + k * b[2];
    return 1;
}
static int project(const float vw[3], int *u, int *v) {
    float fu, fv;
    if (!projectf(vw, &fu, &fv)) return 0;
    *u = (int)lrintf(fu), *v = (int)lrintf(fv);
    return 1;
}
/* a 3D segment as n straight pieces on screen (the lens bends straight lines); n = 8 for long edges */
static void seg3n(const float a[3], const float b[3], int th, uint32_t c, int n) {
    float pu = 0, pv = 0, u, v;
    for (int i = 0, pok = 0, ok; i <= n; i++) {
        float t = (float)i / n, p[3] = {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t};
        ok = projectf(p, &u, &v);
        if (ok && pok) linef(pu, pv, u, v, (float)th, c);
        pu = u, pv = v, pok = ok;
    }
}
static void seg3(const float a[3], const float b[3], int th, uint32_t c) { seg3n(a, b, th, c, 8); }

static uint32_t shade(uint32_t rgb, int k);
/* arrow at the screen edge pointing at a world point that is off screen; nothing if it is in view. Its colour c is
   darkened to under half, so it is not taken for a (bright) gate; a thin pale rim keeps it visible on dark ground */
static void edge_arrow(const float vw[3], uint32_t c) {
    int u, v;
    if (project(vw, &u, &v) && u > 80 && u < W - 80 && v > 80 && v < H - 80) return;
    float b[3];
    to_cam(vw, b);
    float a = (fabsf(b[1]) + fabsf(b[2]) < 1e-3f) ? (float)M_PI / 2 : atan2f(b[2], b[1]);
    float ca = cosf(a), sa = sinf(a);
    float tx = W / 2 + ca * 820, ty = H / 2 + sa * 420; /* tip on an ellipse near the edges */
    float bx = tx - ca * 70, by = ty - sa * 70, px = -sa * 38, py = ca * 38;
    tri(tx + ca * 11, ty + sa * 11, bx - ca * 6 + px * 1.3f, by - sa * 6 + py * 1.3f, bx - ca * 6 - px * 1.3f, by - sa * 6 - py * 1.3f,
        0x90000000u); /* a dark edge, for bright skies */
    tri(tx, ty, bx + px, by + py, bx - px, by - py, 0xD0E0E0E0u);
    tri(tx - ca * 8, ty - sa * 8, bx + ca * 4 + px * 0.82f, by + sa * 4 + py * 0.82f, bx + ca * 4 - px * 0.82f, by + sa * 4 - py * 0.82f,
        0xFF000000u | shade(c & 0xFFFFFFu, -145));
}

/* Gates fade with their place in the order: the next one full, then 80, 62 and 48 %, and a floor of 36 % for
   the rest (25 % was lost against the sky), so the course stays visible but the next few stand out. Lines
   thin out the same way, and the colour gets a little darker. Each gate keeps its own hue. */
#define LADDER 5
static const uint8_t LAD_A[LADDER] = {255, 204, 158, 122, 92};   /* line opacity */
static const uint8_t LAD_N[LADDER] = {255, 210, 175, 145, 120};  /* number opacity */
static const uint8_t LAD_DK[LADDER] = {0, 30, 55, 75, 90};       /* darker by this much of 256 */
static const uint8_t LAD_TH[LADDER] = {100, 85, 70, 60, 50};     /* line thickness, % */

/* A gate's outline on screen: worked out once, then stroked several times (outline, frame, corners). */
#define FRAME_N 32
typedef struct { float u[FRAME_N], v[FRAME_N]; uint8_t ok[FRAME_N]; int n, part, ring; } frame_t; /* part: points per quarter */
/* the outline of a square or ring gate, its plane moved `back` metres along its heading */
static void frame_make(frame_t *f, const float c[3], float hd, float hf, int ring, float back, float dist) {
    float r[3] = {-sinf(hd), cosf(hd), 0}, o[3] = {c[0] + back * cosf(hd), c[1] + back * sinf(hd), c[2]};
    /* the lens bends straight lines, so near sides need more pieces; as few as will do, as joints cost time */
    f->part = dist < (ring ? 10 : 2) * hf + 4 ? 8 : 4;
    f->ring = ring;
    f->n = 4 * f->part;
    for (int i = 0; i < f->n; i++) {
        float x, up;
        if (ring) {
            float a = i * 2 * (float)M_PI / f->n - (float)M_PI / 4; /* quarters start on the diagonals, like a square's corners */
            x = cosf(a) * hf, up = sinf(a) * hf;
        } else {
            static const int8_t CX[5] = {1, 1, -1, -1, 1}, CU[5] = {-1, 1, 1, -1, -1};
            int q = i / f->part;
            float k = (float)(i % f->part) / f->part;
            x = hf * (CX[q] + (CX[q + 1] - CX[q]) * k), up = hf * (CU[q] + (CU[q + 1] - CU[q]) * k);
        }
        float p[3] = {o[0] + x * r[0], o[1] + x * r[1], o[2] - up};
        f->ok[i] = (uint8_t)projectf(p, &f->u[i], &f->v[i]);
    }
}
/* stroke it: all of it, the part round each corner, or the sides between those */
enum { F_ALL, F_CORNERS, F_SIDES };
static void frame_stroke(const frame_t *f, int what, float w, uint32_t c, const edge_t *e) {
    for (int i = 0; i < f->n; i++) {
        int k = i % f->part, j = (i + 1) % f->n;
        if (f->part == 4 && !f->ring && k == 1 && what != F_CORNERS) j = i + 2; /* a straight middle, in one piece */
        if (f->part == 4 && !f->ring && k == 2) continue;
        int side = k >= f->part / 4 && k < f->part - f->part / 4;
        if (what == (side ? F_CORNERS : F_SIDES)) continue;
        if (f->ok[i] && f->ok[j]) linee(f->u[i], f->v[i], f->u[j], f->v[j], w, c, e);
    }
}
/* rgb part of the way to white (k > 0) or black (k < 0), in 1/256 */
static uint32_t shade(uint32_t rgb, int k) {
    uint32_t o = 0;
    for (int s = 0; s < 24; s += 8) {
        int v = (rgb >> s) & 255;
        o |= (uint32_t)(k > 0 ? v + (255 - v) * k / 256 : v + v * k / 256) << s;
    }
    return o;
}

/* Far gates are drawn no smaller than this (px, half the side), or a course can't be found from across a field: a
   4 m gate 500 m off is 6 px. The distance over the next gate says how far it really is. Until 2026-12-13 nothing
   over 400 m was drawn at all. */
#define FAR_NEXT 16.0f
#define FAR_REST 8.0f
#define GATE_FAR 500.0f  /* m: gates further off than this are not drawn (but the next one is, when others are near) */
#define GATE_FAR_IN 480.0f /* ... and the whole course comes back at this, so it doesn't flick on and off at the limit */
/* The whole course is further off than that: one marker where its next gate is, with the title and the distance
   (the arrow at the edge points there when it is out of view). 1: drawn, so no gates. */
static int draw_far_course(void) {
    static int far;
    float near = 1e9f, c[3], d[3];
    for (int i = 0; i < g_ng; i++) {
        gate_c(i, d);
        near = fminf(near, sqrtf((d[0] - g_pos[0]) * (d[0] - g_pos[0]) + (d[1] - g_pos[1]) * (d[1] - g_pos[1]) + (d[2] - g_pos[2]) * (d[2] - g_pos[2])));
    }
    far = g_ng && near > (far ? GATE_FAR_IN : GATE_FAR);
    if (!far) return 0;
    gate_c(g_next < g_ng ? g_next : 0, c);
    for (int j = 0; j < 3; j++) c[j] -= g_pos[j];
    float u, v;
    if (!projectf(c, &u, &v)) return 1;
    tri(u - 15, v, u + 15, v, u, v - 19, 0xC0000000u), tri(u - 15, v, u + 15, v, u, v + 19, 0xC0000000u);
    tri(u - 11, v, u + 11, v, u, v - 14, UI(0xFF)), tri(u - 11, v, u + 11, v, u, v + 14, UI(0xFF));
    char s[CORE_COURSE_NAME + 24], nm[CORE_COURSE_NAME];
    int k = 0;
    for (const char *p = g_course_name[0] ? g_course_name : "COURSE"; *p && k < 18; p++) nm[k++] = *p >= 'a' && *p <= 'z' ? *p - 32 : *p;
    nm[k] = 0;
    float m = sqrtf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
    if (m < 995) snprintf(s, sizeof(s), "%s  %.0f M", nm, m);
    else snprintf(s, sizeof(s), m < 9950 ? "%s  %.1f KM" : "%s  %.0f KM", nm, m / 1000);
    int hw = text_w(3, s) / 2 + 9, y = (int)v - 28;
    panel((int)u - hw, y - 27, (int)u + hw, y + 6, 8, 0, 0x960C1014u);
    panel((int)u - hw, y - 27, (int)u + hw, y + 6, 8, 1.8f, UI(0xFF));
    text((int)u - text_w(3, s) / 2, y - 21, 3, 0xFFFFFFFFu, s);
    return 1;
}
/* the gate with the chequered banner: on a loop gate 1, the start and finish */
static int finish_gate(int gi) { return ROUTE ? g_route->finish(gi) : gi == 0; }
static void draw_gates(double t, int *next_dist_m) {
    *next_dist_m = -1;
    int far = draw_far_course();
    for (int k = g_ng - 1; k >= 0; k--) { /* last in the order first, so the next gate is drawn on top */
        int gi = (g_next + k) % g_ng, step = k < LADDER && !(ROUTE && g_route->behind(gi)) ? k : LADDER - 1;
        float c[3];
        gate_c(gi, c);
        for (int j = 0; j < 3; j++) c[j] -= g_pos[j];
        float dist = sqrtf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
        if (gi == g_next) *next_dist_m = (int)lrintf(dist);
        if (far || (dist > GATE_FAR && k)) continue;
        int flash = gi == g_flash_gate && t - g_flash_t < 0.35;
        /* A frame with bold corners and slimmer sides in the gate's colour, dark edges so it shows on sky and
           grass alike, and, close by, a second frame behind it (the far side, as the course is flown) joined at
           the corners, which shows how the gate is turned. The opening stays clear. */
        uint32_t rgb = flash ? 0xFFFFFFu : g_gates[gi].rgb & 0xFFFFFFu, la = flash ? 255u : LAD_A[step];
        float th = dist < 10 ? 11 : dist < 40 ? 9 : 6;
        if (!flash) th = th * LAD_TH[step] / 100, rgb = shade(rgb, -LAD_DK[step]);
        float hd = g_gates[gi].hdg, hf = fmaxf(g_gates[gi].half, dist * (k ? FAR_REST : FAR_NEXT) / g_f);
        float big = hf / g_gates[gi].half; /* 1 unless far off */
        if (big > 1) { /* edge on it would be a line: turned to face the pilot, bit by bit as it gets further off */
            float e = wrapf(atan2f(c[1], c[0]) - hd);
            if (fabsf(e) > (float)M_PI / 2) e -= copysignf((float)M_PI, e); /* front or back, whichever is nearer */
            hd = wrapf(hd + e * fminf(1, 2 * (big - 1)));
        }
        float r[3] = {-sinf(hd), cosf(hd), 0};
        int near = dist < 50 && step < 2;
        frame_t fr, bk;
        frame_make(&fr, c, hd, hf, g_gates[gi].ring, 0, dist);
        if (near) {
            uint32_t dim = (la * 3 / 4) << 24 | shade(rgb, -90);
            frame_make(&bk, c, hd, hf, g_gates[gi].ring, 0.2f * hf + 0.3f, dist + 4);
            frame_stroke(&bk, F_ALL, th * 0.4f, dim, 0);
            for (int q = 0; q < 4; q++) {
                int i = q * fr.part, j = q * bk.part;
                if (fr.ok[i] && bk.ok[j]) linef(fr.u[i], fr.v[i], bk.u[j], bk.v[j], th * 0.4f, dim);
            }
        }
        edge_t ed;
        edge_make(&ed, la << 24 | rgb, la / 2);
        frame_stroke(&fr, F_SIDES, th * 0.6f, la << 24 | rgb, &ed);
        frame_stroke(&fr, F_CORNERS, th * 1.3f, la << 24 | rgb, &ed);
        if (step == 0 && !flash) frame_stroke(&fr, F_CORNERS, th * 0.4f, la << 24 | shade(rgb, 170), 0); /* the next gate's corners glow */
        if (step == 0 && dist > 4) {
            /* the next gate stands on thin legs: where they meet the ground shows how far off it is */
            uint32_t leg = 0x70000000u | shade(rgb, 60);
            for (int q = -1; q <= 1; q += 2) {
                if (g_gates[gi].ring && q > 0) break;
                float x = g_gates[gi].ring ? 0 : q * hf;
                float a[3] = {c[0] + x * r[0], c[1] + x * r[1], c[2] + hf}, b[3] = {a[0], a[1], -g_pos[2]};
                if (b[2] - a[2] > 0.5f) seg3(a, b, 2, leg);
            }
        }
        if (finish_gate(gi)) {
            /* the finish: a chequered banner across the top, two rows of six squares */
            for (int row = 0; row < 2; row++)
                for (int i = 0; i < 6; i++) {
                    float x0 = -hf + i * hf / 3, x1 = x0 + hf / 3, z = c[2] - hf - (0.25f + row * 0.35f) * big;
                    float a[3] = {c[0] + x0 * r[0], c[1] + x0 * r[1], z}, b[3] = {c[0] + x1 * r[0], c[1] + x1 * r[1], z};
                    seg3n(a, b, (int)th + 3, (i + row) % 2 ? 0xFF181818u : 0xFFFFFFFFu, 1);
                }
        }
        /* number above the gate */
        float top[3] = {c[0], c[1], c[2] - hf - (finish_gate(gi) ? 1.4f : 0.9f) * big};
        int u, v;
        if (dist > 3 && (dist < 200 || step < 3) && project(top, &u, &v)) { /* far off the numbers would pile up */
            /* its number (or the route's own name for it); on the next one the distance too */
            char s[32], nm[12];
            if (!(ROUTE && g_route->label(gi, step, nm, sizeof(nm)))) snprintf(nm, sizeof(nm), "%d", gi + 1);
            if (step == 0) snprintf(s, sizeof(s), "%s  %d M", nm, (int)lrintf(dist));
            else snprintf(s, sizeof(s), "%s", nm);
            int sc = dist < 15 ? 6 : dist < 50 ? 4 : 3;
            if (step < 3) { /* the next three on a plate in the gate's colour */
                int hw = text_w(sc, s) / 2 + 3 * sc, pad = 2 * sc;
                panel(u - hw, v - 7 * sc - pad, u + hw, v + pad, 2.75f * sc, 0, (la * 150 / 255) << 24 | 0x0C1014u);
                panel(u - hw, v - 7 * sc - pad, u + hw, v + pad, 2.75f * sc, 0.6f * sc, la << 24 | rgb);
            }
            text(u - text_w(sc, s) / 2, v - 7 * sc, sc, (uint32_t)LAD_N[step] << 24 | (step ? 0xE0E0E0u : 0xFFFFFFu), s);
        }
    }
    if (g_ng && g_next < g_ng) {
        float c[3];
        gate_c(g_next, c);
        for (int j = 0; j < 3; j++) c[j] -= g_pos[j];
        edge_arrow(c, 0xE0000000u | (g_gates[g_next].rgb & 0xFFFFFFu));
    }
}

static void draw_ghost(double t) {
    if (!g_lap_on || g_nghost < 2 || !g_ng) return;
    float tau = (float)(t - g_lap_t0), c0[3];
    gate_c(0, c0);
    int k = 0;
    while (k + 1 < g_nghost && g_ghost[k + 1].t < tau) k++;
    if (k + 1 >= g_nghost) return; /* the ghost has finished */
    float u = (tau - g_ghost[k].t) / (g_ghost[k + 1].t - g_ghost[k].t + 1e-6f);
    if (u < 0) u = 0;
    float p[3];
    for (int j = 0; j < 3; j++) p[j] = c0[j] + g_ghost[k].p[j] + (g_ghost[k + 1].p[j] - g_ghost[k].p[j]) * u - g_pos[j];
    /* a trail of the last 1.5 s, then the ghost itself */
    int pu = 0, pv = 0, pok = 0;
    for (int i = k - 15 < 0 ? 0 : k - 15; i <= k; i++) {
        float q[3];
        for (int j = 0; j < 3; j++) q[j] = c0[j] + g_ghost[i].p[j] - g_pos[j];
        int uu, vv, ok = project(q, &uu, &vv);
        if (ok && pok) line(pu, pv, uu, vv, 4, 0x70C060FFu);
        pu = uu, pv = vv, pok = ok;
    }
    int gu, gv;
    float d = sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
    if (project(p, &gu, &gv)) {
        int r = (int)(g_f * atanf(0.6f / (d > 0.3f ? d : 0.3f)));
        disc(gu, gv, r < 12 ? 12 : r > 120 ? 120 : r, 0xC0E040FFu);
    }
}


static void text_c(int y, int sc, uint32_t c, const char *s) { text(W / 2 - text_w(sc, s) / 2, y, sc, c, s); }

#define HUD_INK 0xF0EDF6F8u
#define HUD_RAIL 0xB8BED5E0u
/* Keep the footer above the stock goggles' bottom readouts. */
#define HUD_FOOT_Y (H - 186)

static void hud_footer(const char *left, uint32_t left_color, const char *middle, uint32_t middle_color,
                       const char *right, uint32_t right_color) {
    const char *fields[] = {left, middle, right};
    const uint32_t colors[] = {left_color, middle_color, right_color};
    int width[3], content[3], count = 0, total = 0;
    for (; count < 3 && fields[count]; count++) {
        content[count] = text_w(4, fields[count]);
        width[count] = content[count] + 48;
        if (width[count] < 140) width[count] = 140;
        total += width[count];
    }
    int x = (W - total) / 2, y = HUD_FOOT_Y;
    panel(x, y, x + total, y + 44, 18, 0, 0x700C1014u);
    panel(x, y, x + total, y + 44, 18, 2, HUD_RAIL);
    for (int i = 0; i < count; i++) {
        if (i) linef(x, y + 8, x, y + 36, 2, HUD_RAIL);
        text(x + (width[i] - content[i]) / 2, y + 10, 4, colors[i], fields[i]);
        x += width[i];
    }
}

static void hud_mark(float ax, float ay, float bx, float by, uint32_t color) {
    linef(ax, ay, bx, by, 4, 0x800C1014u);
    linef(ax, ay, bx, by, 2, color);
}

static void hud_heading(void) {
    const int cx = W / 2, y = 96;
    float heading = fwd_hdg() * 180 / (float)M_PI;
    int first = (int)ceilf((heading - 53) / 5), last = (int)floorf((heading + 53) / 5);
    char current[12];
    snprintf(current, sizeof(current), "%03d", ((int)lrintf(heading) + 360) % 360);
    int current_width = text_w(5, current);
    for (int k = first; k <= last; k++) {
        float x = cx + (k * 5 - heading) * 9;
        if (fabsf(x - cx) < 11) continue;
        int major = k % 2 == 0;
        hud_mark(x, y, x, y + (major ? 15 : 8), HUD_RAIL);
        if (major) {
            char value[12];
            snprintf(value, sizeof(value), "%03d", (k * 5 + 360) % 360);
            int width = text_w(3, value);
            if (fabsf(x - cx) >= (current_width + width) * 0.5f + 12)
                text((int)lrintf(x) - width / 2, y - 26, 3, HUD_INK, value);
        }
    }
    text_c(y - 36, 5, HUD_INK, current);
    hud_mark(cx, y + 1, cx - 9, y + 17, HUD_INK);
    hud_mark(cx - 9, y + 17, cx + 9, y + 17, HUD_INK);
    hud_mark(cx + 9, y + 17, cx, y + 1, HUD_INK);
}

static void hud_bracket(int cx, const char *value, uint32_t color) {
    const int y = H / 2, half_h = 28;
    int width = text_w(5, value), half_w = width / 2 + 26;
    if (half_w < 106) half_w = 106;
    for (int side = -1; side <= 1; side += 2) {
        int x = cx + side * half_w, corner = x - side * 9, tip = x - side * 20;
        hud_mark(tip, y - half_h, corner, y - half_h, color);
        hud_mark(corner, y - half_h, x, y - half_h + 9, color);
        hud_mark(x, y - half_h + 9, x, y + half_h - 9, color);
        hud_mark(x, y + half_h - 9, corner, y + half_h, color);
        hud_mark(corner, y + half_h, tip, y + half_h, color);
    }
    hud_mark(cx - 12, y - 50, cx + 12, y - 50, HUD_RAIL);
    hud_mark(cx - 12, y + 50, cx + 12, y + 50, HUD_RAIL);
    text(cx - width / 2, y - 15, 5, color, value);
}

static void draw_flight_hud(double t, int cam) {
    const int margin = 215;
    char value[24];
    if (!cam && g_have_off && g_qn && t - g_qs[g_qhead].t <= 1) hud_heading();
    if (g_fn && t - g_fs[g_fhead].t <= 1.5) {
        snprintf(value, sizeof(value), "%d KMH", (int)lrintf(g_speed * 3.6f));
        hud_bracket(margin, value, HUD_INK);
    }
    if (g_pos_ok) {
        int feet = (int)lrintf(-g_pos[2] * 3.28084f);
        snprintf(value, sizeof(value), "%d FT", feet);
        hud_bracket(W - margin, value, feet > 180 ? 0xFFFF4040u : HUD_INK);
    }
}

/* circle of radius r round c (from the camera), in the plane of the unit vectors a and b */
static void circle3n(const float c[3], const float a[3], const float b[3], float r, int th, uint32_t col, int n) {
    float p0[3], p1[3];
    for (int k = 0; k <= n; k++) {
        float ang = k * 2 * (float)M_PI / n, ca = cosf(ang) * r, sa = sinf(ang) * r;
        for (int j = 0; j < 3; j++) p1[j] = c[j] + ca * a[j] + sa * b[j];
        if (k) seg3n(p0, p1, th, col, 2);
        memcpy(p0, p1, 12);
    }
}
static void circle3(const float c[3], const float a[3], const float b[3], float r, int th, uint32_t col) { circle3n(c, a, b, r, th, col, 24); }

/* training: the best lap's path as a trail of dots, to show where the fast line went */
static void draw_line(void) {
    if (g_nghost < 2 || !g_ng) return;
    float c0[3];
    gate_c(0, c0);
    for (int i = 0; i < g_nghost; i += 3) {
        float q[3];
        for (int j = 0; j < 3; j++) q[j] = c0[j] + g_ghost[i].p[j] - g_pos[j];
        float d = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
        int u, v;
        if (d > 120 || d < 1.5f || !project(q, &u, &v)) continue;
        int r = (int)(g_f * atanf(0.25f / d));
        disc(u, v, r < 3 ? 3 : r > 14 ? 14 : r, 0x9040E0FFu);
    }
}

static void draw_rings(double t) {
    if (g_mode != MODE_RINGS || (g_run != RUN_COUNT && g_run != RUN_GO)) return;
    float up[3] = {0, 0, -1}, c0[3] = {0, 0, 0};
    for (int k = 1; k >= 0; k--) { /* the next one first, dim, so the active ring draws on top */
        const ring_t *r = &g_ring[k];
        float c[3], rt[3] = {-sinf(r->hdg), cosf(r->hdg), 0};
        for (int j = 0; j < 3; j++) c[j] = r->c[j] - g_pos[j];
        float d = sqrtf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
        if (k) { circle3(c, rt, up, r->radius, 4, 0x7093BACCu); continue; }
        memcpy(c0, c, 12);
        circle3(c, rt, up, r->radius, d < 10 ? 12 : d < 40 ? 9 : 6, t - g_ring_flash_t < 0.3 ? 0xFFFFFFFFu : 0xE0CFE8F3u);
        circle3(c, rt, up, r->radius * 0.15f, 3, UI(0xF0)); /* the bullseye */
    }
    edge_arrow(c0, UI(0xE0));
}




static void score_str(char *s, size_t n, int mode, float v) {
    if (mode == MODE_RINGS) snprintf(s, n, "%.0f RING%s", v, v == 1 ? "" : "S");
    else if (g_modes[mode]->score) g_modes[mode]->score(s, n, v);
    else fmt_time(s, n, v);
}

static int g_menu; /* the goggles menu is open (see core_key) */

/* countdown, GO, the results panel, and how to start */
static void draw_overlay(double t, int cam) {
    char s[64], a[16];
    if (g_run == RUN_COUNT) {
        int k = (int)CD_SEC - (int)floor(t - g_cd_t0);
        snprintf(s, sizeof(s), "%d", k < 1 ? 1 : k);
        text_c(H / 2 - 240, 22, 0xFFFFD020u, s);
        return;
    }
    if (g_run == RUN_GO && g_mode != MODE_TRAIN && t - g_run_t0 < 0.8) {
        text_c(H / 2 - 240, 22, 0xFF40FF60u, "GO");
        return;
    }
    int results = g_run == RUN_DONE && t - g_done_t < RESULT_SEC;
    if (results) {
        int x0 = W / 2 - 470, x1 = W / 2 + 470, y0 = 250, y1 = 790;
        uint32_t acc = g_score_pb ? 0xFFFFD020u : UI(0xFF);
        panel(x0, y0, x1, y1, PANEL_CUT, 0, 0xC00C1014u);
        panel(x0, y0, x1, y1, PANEL_CUT, 3, acc);
        text_c(y0 + 40, 6, 0xFFFFFFFFu, AM->done_now ? AM->done_now() : AM->done);
        score_str(s, sizeof(s), g_mode, g_score);
        text_c(y0 + 130, 13, acc, s);
        float *pb = chal_pb();
        if (g_score_pb) snprintf(s, sizeof(s), "NEW BEST");
        else if (pb && *pb > 0) { score_str(a, sizeof(a), g_mode, *pb); snprintf(s, sizeof(s), "BEST %s", a); }
        else s[0] = 0;
        text_c(y0 + 250, 5, g_score_pb ? 0xFFFFD020u : 0xFFB0B0B0u, s);
        int y = y0 + 330;
        if (AM->result) y = AM->result(y);
        if (g_mode == MODE_RACE && !ROUTE) { /* lap times, four to a line */
            for (int i = 0; i < g_nrlap && i < 8; i += 4) {
                char ln[96] = "";
                for (int k = i; k < i + 4 && k < g_nrlap; k++) {
                    char one[24];
                    fmt_time(a, sizeof(a), g_rlap[k]);
                    snprintf(one, sizeof(one), "%s%d %s", k > i ? "   " : "", k + 1, a);
                    strncat(ln, one, sizeof(ln) - strlen(ln) - 1);
                }
                text_c(y, 3, 0xFFFFFFFFu, ln);
                y += 34;
            }
        }
        snprintf(s, sizeof(s), "TOP %.0f KMH", g_vmax * 3.6f);
        text_c(y + 10, 3, 0xFFB0B0B0u, s);
        text_c(y1 - 50, 3, 0xC0FFFFFFu, "MENU: DOUBLE PRESS BACK");
        return;
    }
    if ((g_run == RUN_IDLE || g_run == RUN_DONE) && !g_menu && !cam) {
        if (g_mode == MODE_FREE) {
            if (!g_ng && !g_course_pending) text_c(H - 230, 3, 0xC0FFFFFFu, "DROP OR LOAD GATES FROM THE MENU");
        } else {
            const char *help = AM->opt_help ? AM->opt_help(AM->opt) : AM->help;
            text_c(H - 266, 3, 0xC0FFFFFFu, help ? help : AM->help);
            text_c(H - 230, 3, UI(0xFF), "PRESS RC DIAL OR GOGGLES 5D TO START");
        }
    }
}

static void draw_course_footer(double t, int next_dist_m) {
    char progress[32], clock[24], detail[64];
    int race = g_mode == MODE_RACE;
    if (race && g_run != RUN_GO) {
        if (g_run == RUN_DONE) return;
        if (ROUTE) g_route->race_line(0, -1, detail, sizeof(detail));
        else snprintf(detail, sizeof(detail), "%d GATE%s   %d LAP%s", g_ng, g_ng == 1 ? "" : "S",
                      g_race_laps, g_race_laps > 1 ? "S" : "");
        hud_footer(detail, HUD_INK, NULL, 0, NULL, 0);
        return;
    }
    if (race && !ROUTE) {
        int lap = g_laps + 1 > g_race_laps ? g_race_laps : g_laps + 1;
        snprintf(progress, sizeof(progress), "LAP %d/%d", lap, g_race_laps);
    } else {
        snprintf(progress, sizeof(progress), "%s %d", lap_word(0), g_laps + 1);
    }
    if (race || g_lap_on) fmt_time(clock, sizeof(clock), t - (race ? g_run_t0 : g_lap_t0));
    else snprintf(clock, sizeof(clock), "-:--.-");
    uint32_t color = HUD_INK;
    if (t - g_last_split_at < 2.0) {
        snprintf(detail, sizeof(detail), "SPLIT %+.2f", g_last_split);
        if (g_last_split < -0.005f) color = 0xFF40FF60u;
        else if (g_last_split > 0.005f) color = 0xFFFF5050u;
    } else if (race && ROUTE) {
        g_route->race_line(1, next_dist_m, detail, sizeof(detail));
    } else if (next_dist_m >= 0) {
        snprintf(detail, sizeof(detail), "GATE %d/%d   %d M", g_next + 1, g_ng, next_dist_m);
    } else {
        snprintf(detail, sizeof(detail), "GATE %d/%d", g_next + 1, g_ng);
    }
    hud_footer(progress, HUD_INK, clock, HUD_INK, detail, color);
}

static void draw_hud(double t, int next_dist_m, int cam) {
    char s[64], a[16];
    int y = 130;
    if (g_mode == MODE_RACE && ROUTE) snprintf(s, sizeof(s), "%s", g_route->race);
    else if (g_mode == MODE_RACE) snprintf(s, sizeof(s), "RACE %d LAP%s", g_race_laps, g_race_laps > 1 ? "S" : "");
    else if (AM->nopt) snprintf(s, sizeof(s), "%s: %s", AM->tag, AM->opt_title[mode_opt() - 1]);
    else snprintf(s, sizeof(s), "%s", AM->tag);
    if (g_mode == MODE_RACE && (g_start_difficulty || g_difficulty))
        snprintf(s + strlen(s), sizeof(s) - strlen(s), "  %s", race_level_names[g_start_difficulty ? g_start_difficulty : g_difficulty]);
    if (s[0]) text(60, 54, 3, 0xC0FFFFFFu, s);
    int going = g_run == RUN_GO;
    float *pb = chal_pb();
    switch (g_mode) {
    case MODE_FREE:
    case MODE_TRAIN:
    case MODE_RACE:
        if (g_ng) draw_course_footer(t, next_dist_m);
        else if (g_mode != MODE_FREE) {
            text_c(y, 3, UI(0xFF), "NO GATES OUT.  PICK A COURSE IN THE MENU");
            y += 32;
        }
        break;
    case MODE_RINGS:
        if (going) {
            fmt_time(a, sizeof(a), g_rings_clock);
            snprintf(s, sizeof(s), "RINGS %d", g_rings_n);
            float c[3] = {g_ring[0].c[0] - g_pos[0], g_ring[0].c[1] - g_pos[1], g_ring[0].c[2] - g_pos[2]};
            char next[24];
            snprintf(next, sizeof(next), "NEXT %d M", (int)lrintf(sqrtf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2])));
            hud_footer(a, g_rings_clock < 5 ? 0xFFFF4040u : HUD_INK, s, HUD_INK, next, HUD_INK);
        }
        break;
    default:
        if (going && AM->hud) y = AM->hud(t, y);
        break;
    }
    /* the mode's record under the timers, while it isn't running */
    if (pb && *pb > 0 && (g_run == RUN_IDLE || g_run == RUN_COUNT)) {
        score_str(a, sizeof(a), g_mode, *pb);
        snprintf(s, sizeof(s), "RECORD %s", a);
        text_c(y, 3, 0xFFFFD020u, s);
        y += 32;
    }
    for (int i = 0; i < g_naddon; i++) if (g_addons[i]->hud_any) y = g_addons[i]->hud_any(t, y);
    draw_flight_hud(t, cam);
    if ((g_mode == MODE_FREE || g_mode == MODE_TRAIN) && g_ng && g_best > 0) {
        fmt_time(a, sizeof(a), g_best);
        snprintf(s, sizeof(s), "BEST %s", a);
        text(108, H / 2 + 78, 3, 0xFFFFD020u, s);
    }
    if ((g_mode == MODE_TRAIN || g_mode == MODE_RACE) && g_nhist) { /* recent laps, left, best in yellow */
        int ly = H / 2 + 113;
        text(108, ly, 3, 0xA0FFFFFFu, lap_word(2));
        for (int i = 0; i < g_nhist; i++) {
            ly += 30;
            fmt_time(a, sizeof(a), g_hist[i]);
            int best = g_best > 0 && fabs(g_hist[i] - g_best) < 0.006;
            text(108, ly, 3, best ? 0xFFFFD020u : i == 0 ? 0xFFFFFFFFu : 0xA0D0D0D0u, a);
        }
    }
    if (g_sub[0] && t - g_sub_t < 2.0) text_c(H / 2 + 200, 5, g_sub_col, g_sub);
    if (g_msg[0] && t - g_msg_t < 2.5) text_c(H / 2 - 220, 7, 0xFFFFFFFFu, g_msg);
}

/* ---------------- goggles menu ----------------
   A double press of the goggles' back button opens it; 5D up/down picks a row, left/right changes what is in it, a
   5D press chooses (and closes), back closes without changing anything. Every change happens on a key's release, so
   DJI's UI (which sees the opening presses) always gets whole presses, never a key left down. It closes by itself
   after MENU_IDLE s.
   VIDEO SYNC closes the panel and leaves one line at the bottom: 5D left/right moves the picture of the gates
   earlier or later against the video, live, until they keep still while the drone turns. */
#define MENU_IDLE 15.0
#define SYNC_IDLE 90.0
#define MENU_DBL 0.6
#define DIAL_TAP 0.5
#define MENU_DROP_M 10 /* a gate right where the drone is stands round the pilot, out of sight */
#define SYNC_STEP 0.005
#define SYNC_MAX 0.250
/* The goggles' own camera: off, small over the drone's video, or full screen with the drone's video small (passthrough:
   DJI's dial pressed twice or two taps on the goggles, see core_passthrough). Full screen, the gates and all else that is drawn into the drone's view are hidden: they belong to
   the drone's camera. */
static int g_cam_before;          /* what full screen goes back to */
static void cam_set(double t, int to, const char *why) {
    int was = core_pip(-1), on = core_pip(to);
    if (on == 2 && was != 2) g_cam_before = was;
    printf("camera: %s (%s)\n", on == 2 ? "full screen" : on ? "small" : "off", why);
    if (g_rec) fprintf(g_rec, "N %.3f pip %d\n", t - g_rec_t0, on);
}
/* passthrough: the camera full screen with the drone's video in the window, or back to what it was */
static double g_cam_t = -10;
void core_passthrough(double t, const char *why) {
    g_dial_start = g_dial_waiting = g_enter_start = 0;
    if (!core_pip || t - g_cam_t < 0.4) return; /* one wish told twice */
    g_cam_t = t;
    cam_set(t, core_pip(-1) == 2 ? g_cam_before : 2, why);
    if (core_beep) core_beep(1);
}

/* MI_FLAG: a mode's own setting (gg_addon.flag_label) */
enum { MI_MODE, MI_RACE_COURSE, MI_OPT, MI_DIFFICULTY, MI_FLAG, MI_DIAMETER, MI_COURSE, MI_ACTION, MI_SYNC, MI_PIP, MI_QUIT, MI_CLOSE, MI_N };
/* the course library, read again each time the menu opens */
static char g_lib_name[CORE_MAXCOURSES][CORE_COURSE_NAME], g_lib_path[CORE_MAXCOURSES][CORE_COURSE_PATH];
static int g_lib_n, g_lib_sel, g_lib_moved; /* moved: the pilot changed the COURSE row since the menu opened */
#include "race_library.h"
#include "race_variants.h"
#include "race_layout.h"
static int g_menu_difficulty;
static int g_menu_sel, g_menu_mode, g_menu_laps = 3, g_quit_arm, g_quit, g_syncing;
static int g_menu_opt[MAXMODE], g_menu_flag[MAXMODE]; /* what each mode's list and setting show */
static int g_menu_area;
#include "race_preview.h"
#define MM (g_modes[g_menu_mode]) /* the mode the menu shows */
static double g_menu_t, g_back_up_t = -10;

int core_menu_open(void) { return g_menu; }
static int camera_full(void) { return core_pip && core_pip(-1) == 2; }
static void dial_edge(double t, int down) {
    if (g_rc_dial_down == down) return;
    g_rc_dial_down = down;
    if (!down || (!g_menu && g_run == RUN_GO && !camera_full()))
        for (int i = 0; i < g_naddon; i++) if (g_addons[i]->dial) g_addons[i]->dial(t, down);
}
void core_dial(double t, int there) {
    if (there == g_dial_there) return;
    printf("dial: %s\n", there ? "there" : "gone");
    int au = 0;
    for (int i = 0; i < g_naddon; i++) if (g_addons[i]->dial_auto) au |= g_addons[i]->dial_auto();
    if (g_rec) fprintf(g_rec, "M %.3f dial %d %d\n", t - g_rec_t0, there, au); /* for the replay */
    g_dial_there = there;
    if (!there) {
        g_dial_start = g_dial_waiting = 0;
        dial_edge(t, 0);
    }
}
static int can_start_from_controls(void);
/* not let go while it is held, or DJI would get half a press */
int core_dial_wanted(void) {
    static int on;
    int mine = !camera_full() && AM->wants_dial && AM->wants_dial();
    /* Core leaves the dial with DJI to retain the double-click passthrough gesture. */
    return on = mine || (g_naddon && can_start_from_controls()) || (on && g_rc_dial_down);
}
int core_quit(void) { return g_quit; }
static int run_on(void) { return g_mode != MODE_FREE && (g_run == RUN_COUNT || g_run == RUN_GO); }

/* the second row belongs to the mode: laps, how the gates are flown (an add-on's), or the mode's own list; some modes have none */
static int menu_has_opt(void) {
    switch (g_menu_mode) {
    case MODE_RACE: return !race_preview()->route;
    case MODE_FREE: case MODE_TRAIN: return g_route && g_ng > 1;
    default: return MM->nopt > 0;
    }
}

static int menu_row(int i) { /* is it there */
    if (i == MI_RACE_COURSE || i == MI_DIFFICULTY) return g_menu_mode == MODE_RACE;
    if (i == MI_COURSE) return g_menu_mode != MODE_RACE;
    if (i == MI_DIAMETER) return g_menu_mode > MODE_RACE;
    if (i == MI_ACTION) return g_menu_mode == MODE_FREE || (g_menu_mode == g_mode && run_on());
    return i == MI_OPT ? menu_has_opt() : i == MI_FLAG ? MM->flag_label != NULL : 1;
}

static void menu_close(double t, const char *why) {
    if (!g_menu) return;
    g_menu = 0;
    if (g_syncing) {
        g_syncing = 0;
        printf("video sync: gates drawn %.0f ms back\n", g_delay * 1000);
        if (core_sync_save) core_sync_save((int)lrint(g_delay * 1000));
    }
    printf("menu: closed (%s)\n", why);
    if (g_rec) fprintf(g_rec, "N %.3f close %s\n", t - g_rec_t0, why);
}

/* the mode shown in the menu becomes the mode, with its laps or what is picked in its list */
static void menu_apply_mode(double t) {
    int k = g_menu_mode, opt = k == MODE_RACE ? g_menu_laps : MM->nopt ? g_menu_opt[k] + 1 : 0;
    printf("menu: mode %s %s\n", MODE_NAME(k), MM->nopt ? MM->opt_name[g_menu_opt[k]] : "");
    if (MM->flag && g_menu_flag[k] != *MM->flag) {
        *MM->flag = g_menu_flag[k];
        if (MM->flag_set) MM->flag_set(*MM->flag);
        chal_save();
    }
    mode_set(t, k, opt);
}
static int menu_mode_changed(void) {
    int k = g_menu_mode;
    return k != g_mode || (k == MODE_RACE && g_menu_laps != g_race_laps) || (MM->nopt && g_menu_opt[k] != MM->opt) ||
           (MM->flag && g_menu_flag[k] != *MM->flag);
}

static void menu_courses(void) { /* the courses on the goggles, with the one that is out picked */
    race_scan_library();
    g_lib_sel = 0, g_lib_moved = 0;
    char saved[CORE_COURSE_NAME];
    const char *name = g_course_name;
    if (g_course_pending && g_lib_n > 1) saved_course_header(saved), name = saved;
    for (int i = 0; i < g_lib_n; i++) {
        if (g_start_course[0] ? !strcmp(g_lib_path[i], g_start_course) : !strcmp(g_lib_name[i], name)) g_lib_sel = i;
    }
    g_menu_difficulty = g_start_course[0] ? g_start_difficulty : g_difficulty;
    if (!g_menu_difficulty && g_lib_n && !strcmp(name, g_lib_name[g_lib_sel]))
        g_menu_difficulty = race_library_level(g_lib_sel);
}
/* the course in the COURSE row is the one that is out (compared by title) */
static int menu_course_out(void) { return g_ng && g_lib_n && !strcmp(g_lib_name[g_lib_sel], g_course_name); }
static int menu_gate_mode(void) { return g_menu_mode == MODE_TRAIN || g_menu_mode == MODE_RACE; }
static int menu_place(double t) {
    printf("menu: course \"%s\" (%s)\n", g_lib_name[g_lib_sel], g_lib_path[g_lib_sel]);
    if (g_rec) fprintf(g_rec, "N %.3f course %s\n", t - g_rec_t0, g_lib_name[g_lib_sel]);
    if (!place_track(t, g_lib_path[g_lib_sel])) return 0;
    g_start_course[0] = 0;
    return 1;
}
/* Preview GPS courses immediately. Local courses take their position from the drone at the pilot's start press. */
static void menu_pick_course(double t) {
    if (!menu_gate_mode() || !g_lib_n || (g_ng && !g_lib_moved)) return;
    g_start_course[0] = 0;
    if (menu_course_out()) return;
    strcpy(g_start_course, g_lib_path[g_lib_sel]);
    if (track_is_gps(g_start_course)) menu_place(t);
}

static int place_start_course(double t) {
    if (!g_start_course[0]) return 1;
    printf("start: course %s\n", g_start_course);
    if (!place_track(t, g_start_course)) return 0;
    g_start_course[0] = 0;
    int d = g_start_difficulty;
    g_start_difficulty = 0;
    return g_mode != MODE_RACE || race_apply_level(t, d);
}

static void start_from_controls(double t) {
    run_abort(t, 1);
    if ((g_mode == MODE_TRAIN || g_mode == MODE_RACE) && !g_ng && !g_start_course[0]) {
        menu_courses();
        if (g_lib_n) strcpy(g_start_course, g_lib_path[g_mode == MODE_RACE ? race_library_root(g_lib_sel) : g_lib_sel]);
    }
    if (place_start_course(t)) run_start(t);
}

static void menu_choose(double t) {
    if (g_menu_mode == MODE_RACE && (g_menu_sel == MI_MODE || g_menu_sel == MI_RACE_COURSE ||
                                    g_menu_sel == MI_OPT || g_menu_sel == MI_DIFFICULTY)) {
        /* Confirm the four Race controls together. Browsing and Back never place a course. */
        if (g_lib_n && race_preview()->root >= 0) {
            int root = race_library_root(g_lib_sel);
            if (root != g_lib_sel && (!g_ng || menu_course_out())) g_lib_moved = 1;
            g_lib_sel = root;
            if (g_menu_sel == MI_RACE_COURSE && !(g_ng && !g_from.hash)) g_lib_moved = 1;
        }
        menu_apply_mode(t);
        menu_pick_course(t);
        if (g_start_course[0]) g_start_difficulty = g_menu_difficulty;
        else if (!race_apply_level(t, g_menu_difficulty)) { menu_close(t, "level unavailable"); return; }
        menu_close(t, "race");
        return;
    }
    switch (g_menu_sel) {
    case MI_MODE: menu_apply_mode(t); menu_pick_course(t); break;
    case MI_FLAG: menu_apply_mode(t); break;
    case MI_DIAMETER:
        g_area = g_menu_area;
        if (g_menu_mode != g_mode) menu_apply_mode(t);
        printf("menu: %s %d m\n", g_legacy_arena_radius ? "play radius" : "arena diameter", CH_DIAMETERS[g_area]);
        break;
    case MI_OPT:
        if (g_menu_mode == MODE_FREE || g_menu_mode == MODE_TRAIN) { /* how the laid-out gates are flown */
            if (g_menu_mode != g_mode) menu_apply_mode(t);
            if (g_route) g_route->menu_use(t);
        } else menu_apply_mode(t);
        break;
    case MI_COURSE:
        if (!g_lib_n) { printf("menu: no courses on the goggles (send them from the app)\n"); return; } /* stays open */
        if (!menu_place(t)) return; /* not placed (it says why in the goggles): stays open */
        break;
    case MI_ACTION:
        if (g_menu_mode == MODE_FREE) {
            if (menu_mode_changed()) menu_apply_mode(t);
            drop_gate(t, MENU_DROP_M, "menu");
        } else {
            printf("menu: stop run\n");
            run_abort(t, 0);
        }
        break;
    case MI_SYNC:
        g_syncing = 1;
        printf("menu: video sync\n");
        return; /* stays open, as one line */
    case MI_PIP:
        if (!core_pip) { printf("menu: goggles camera not available here\n"); return; } /* stays open */
        if (core_pip(-1) == 2) g_cam_before = !g_cam_before, printf("menu: camera PiP %s after full screen\n", g_cam_before ? "on" : "off");
        else cam_set(t, !core_pip(-1), "menu");
        break;
    case MI_QUIT:
        if (!g_quit_arm) { g_quit_arm = 1; printf("menu: quit? (press again to quit)\n"); return; } /* stays open */
        printf("menu: quit AR\n");
        g_quit = 1;
        break;
    default: break;
    }
    menu_close(t, g_menu_sel == MI_CLOSE ? "close" : g_menu_sel == MI_QUIT ? "quit" : "chosen");
}

static int cycle(int v, int n, int by) { return (v + n + by) % n; }
static int can_start_from_controls(void) {
    return !g_menu && g_mode != MODE_FREE && !run_on() && !camera_full();
}

void core_key(double t, int key, int down) {
    if (g_rec) fprintf(g_rec, "U %.3f %d %d\n", t - g_rec_t0, key, down); /* U: goggles button (K is a kill) */
    if (key == K_DIAL_LEFT || key == K_DIAL_RIGHT) {
        if (down == 1 && !g_menu && run_on() && !camera_full() && AM->dial_turn)
            AM->dial_turn(t, key == K_DIAL_LEFT ? -1 : 1);
        return;
    }
    if (key == K_DIAL) {
        if (down != 0 && down != 1) return;
        g_dial_there = 1;
        dial_edge(t, down);
        if (down) {
            int second = g_dial_waiting && t - g_dial_release_t < MENU_DBL;
            g_dial_waiting = 0;
            g_dial_start = !second && can_start_from_controls();
            g_dial_start_t = t;
        } else {
            int start = g_dial_start && t - g_dial_start_t < DIAL_TAP && can_start_from_controls();
            g_dial_start = 0;
            if (start && !g_naddon && core_pip) {
                g_dial_waiting = 1;
                g_dial_release_t = t;
            } else if (start) start_from_controls(t);
        }
        return;
    }
    if (key == K_ENTER && down == 1) g_enter_start = can_start_from_controls();
    if (down) return;                                   /* act on releases only (see above) */
    int start = key == K_ENTER && g_enter_start;
    if (key == K_ENTER) g_enter_start = 0;
    if (!g_menu) {
        if (start && can_start_from_controls()) { start_from_controls(t); return; }
        if (key != K_BACK) return;
        if (t - g_back_up_t < MENU_DBL) {               /* second release of a double press */
            g_menu = 1, g_menu_t = t, g_back_up_t = -10, g_syncing = 0;
            g_dial_start = g_dial_waiting = g_enter_start = 0;
            g_menu_sel = run_on() ? MI_ACTION : MI_MODE, g_quit_arm = 0; /* in a run the likely wish is to stop it */
            g_menu_mode = g_mode, g_menu_laps = g_race_laps;
            g_menu_area = g_area;
            if (g_route) g_route->menu_open();
            for (int i = 0; i < g_nmode; i++) g_menu_opt[i] = g_modes[i]->opt, g_menu_flag[i] = g_modes[i]->flag ? *g_modes[i]->flag : 0;
            menu_courses();
            printf("menu: opened (double press of back), %d course%s on the goggles\n", g_lib_n, g_lib_n == 1 ? "" : "s");
            if (g_rec) fprintf(g_rec, "N %.3f open\n", t - g_rec_t0);
            if (core_beep) core_beep(1);
        } else {
            g_back_up_t = t;
        }
        return;
    }
    g_menu_t = t;
    if (g_syncing) {
        int by = key == K_RIGHT || key == K_UP ? 1 : key == K_LEFT || key == K_DOWN ? -1 : 0;
        if (!by) { menu_close(t, "sync set"); return; }
        g_delay += by * SYNC_STEP;
        g_delay = g_delay < 0 ? 0 : g_delay > SYNC_MAX ? SYNC_MAX : g_delay;
        return;
    }
    if (key != K_ENTER) g_quit_arm = 0;               /* quitting needs two presses of 5D in, in a row, on QUIT */
    int by = key == K_RIGHT ? 1 : -1;
    switch (key) {
    case K_UP: case K_DOWN:
        do g_menu_sel = cycle(g_menu_sel, MI_N, key == K_DOWN ? 1 : -1); while (!menu_row(g_menu_sel));
        break;
    case K_LEFT: case K_RIGHT:
        if (g_menu_sel == MI_MODE) g_menu_mode = cycle(g_menu_mode, g_nmode, by);
        else if (g_menu_sel == MI_DIFFICULTY) g_menu_difficulty = cycle(g_menu_difficulty, 4, by);
        else if (g_menu_sel == MI_RACE_COURSE && g_lib_n) {
            g_lib_sel = race_library_root(g_lib_sel);
            do g_lib_sel = cycle(g_lib_sel, g_lib_n, by); while (race_library_level(g_lib_sel));
            g_lib_moved = 1;
        }
        else if (g_menu_sel == MI_COURSE && g_lib_n) g_lib_sel = cycle(g_lib_sel, g_lib_n, by), g_lib_moved = 1;
        else if (g_menu_sel == MI_FLAG) g_menu_flag[g_menu_mode] = !g_menu_flag[g_menu_mode];
        else if (g_menu_sel == MI_DIAMETER) g_menu_area = cycle(g_menu_area, N_CH_DIAMETERS, by);
        else if (g_menu_sel == MI_OPT) {
            if (g_menu_mode == MODE_RACE) { g_menu_laps += by; g_menu_laps = g_menu_laps < 1 ? 1 : g_menu_laps > MAXRL ? MAXRL : g_menu_laps; }
            else if (MM->nopt) g_menu_opt[g_menu_mode] = cycle(g_menu_opt[g_menu_mode], MM->nopt, by);
            else if (g_route) g_route->menu_flip();
        }
        break;
    case K_ENTER: menu_choose(t); break;
    case K_BACK: menu_close(t, "back"); break;
    }
}

static void draw_menu(double t) {
    if (!g_menu) return;
    if (t - g_menu_t > (g_syncing ? SYNC_IDLE : MENU_IDLE)) { menu_close(t, "idle"); return; }
    char s[80];
    if (g_syncing) {
        int x0 = W / 2 - 430, x1 = W / 2 + 430, y0 = H - 330;
        panel(x0, y0, x1, y0 + 118, PANEL_CUT, 0, 0xB80C1014u);
        panel(x0, y0, x1, y0 + 118, PANEL_CUT, 3, UI(0xC0));
        snprintf(s, sizeof(s), "VIDEO SYNC  < %.0f MS >", g_delay * 1000);
        text_c(y0 + 18, 5, 0xFFFFFFFFu, s);
        text_c(y0 + 62, 3, 0xE0FFFFFFu, "LOOK AT A GATE AND TURN. IT SWINGS WITH YOU: LESS");
        text_c(y0 + 88, 3, 0xE0FFFFFFu, "IT SWINGS AWAY EARLY: MORE.   5D PRESS: DONE");
        return;
    }
    const race_preview_t *preview = g_menu_mode == MODE_RACE ? race_preview() : NULL;
    int centre = W / 2 - (preview ? (PREVIEW_W + 24) / 2 : 0);
    int x0 = centre - 400, x1 = centre + 400, y0 = 190, row = 62, n = 0;
    for (int i = 0; i < MI_N; i++) n += menu_row(i);
    int y1 = y0 + 116 + n * row, y = y0 + 106;
    panel(x0, y0, x1, y1, PANEL_CUT, 0, 0xC80C1014u);
    panel(x0, y0, x1, y1, PANEL_CUT, 3, UI(0xC0));
    text(x0 + 50, y0 + 30, 5, 0xFFFFFFFFu, "GHOSTGATES");
    const char *version = g_naddon ? "V" GG_VERSION : "CORE V" GG_VERSION;
    text(x1 - 50 - text_w(3, version), y0 + 39, 3, HUD_RAIL, version);
    for (int i = 0; i < MI_N; i++) {
        if (!menu_row(i)) continue;
        const char *l = "", *v = 0; /* the row's name, and what is picked in it */
        char nm[CORE_COURSE_NAME];
        int pick = 1, changed = 0;
        switch (i) {
        case MI_MODE: l = "MODE", v = MM->title; break;
        case MI_OPT:
            if (g_menu_mode == MODE_RACE) { l = "LAPS"; snprintf(nm, sizeof(nm), "%d", g_menu_laps), v = nm, changed = g_menu_laps != g_race_laps; }
            else if (MM->nopt) l = MM->opt_label, v = MM->opt_title[g_menu_opt[g_menu_mode]], changed = g_menu_opt[g_menu_mode] != MM->opt;
            else if (g_route) changed = g_route->menu_row(&l, &v);
            break;
        case MI_FLAG: l = MM->flag_label, v = MM->flag_value[g_menu_flag[g_menu_mode]], changed = g_menu_flag[g_menu_mode] != *MM->flag; break;
        case MI_DIAMETER:
            l = g_legacy_arena_radius ? "PLAY RADIUS" : "ARENA DIAMETER";
            snprintf(nm, sizeof(nm), "%d M", CH_DIAMETERS[g_menu_area]);
            v = nm, changed = g_menu_area != g_area;
            break;
        case MI_DIFFICULTY:
            l = "DIFFICULTY", v = race_level_names[g_menu_difficulty];
            changed = g_menu_difficulty != (g_start_course[0] ? g_start_difficulty : g_difficulty);
            break;
        case MI_RACE_COURSE: case MI_COURSE: {
            l = "COURSE", pick = g_lib_n > 0;
            int shown = i == MI_RACE_COURSE ? preview->root : g_lib_n ? g_lib_sel : -1;
            const char *title = shown >= 0 ? g_lib_name[shown] : preview ? preview->name : "";
            if (!title[0]) { v = "NONE"; break; }
            int k = 0; /* upper case, cut to fit the row */
            for (const char *p = title; *p && k < (int)sizeof(nm) - 1; p++) nm[k++] = *p >= 'a' && *p <= 'z' ? *p - 32 : *p;
            nm[k] = 0;
            while (k > 1 && text_w(5, nm) > x1 - x0 - 380) { nm[--k] = 0; nm[k - 1] = '.'; }
            v = nm;
            break;
        }
        case MI_ACTION: l = g_menu_mode == MODE_FREE ? "DROP GATE AHEAD" : "STOP RUN"; break;
        case MI_SYNC: l = "VIDEO SYNC"; snprintf(nm, sizeof(nm), "%.0f MS", g_delay * 1000), v = nm, pick = 0; break;
        case MI_PIP: l = "CAMERA PIP", v = !core_pip ? "N/A" : (core_pip(-1) == 2 ? g_cam_before : core_pip(-1)) ? "ON" : "OFF", pick = 0; break;
        case MI_QUIT: l = g_quit_arm ? "QUIT: PRESS AGAIN" : "QUIT AR"; break;
        default: l = "CLOSE"; break;
        }
        int sel = i == g_menu_sel, red = i == MI_QUIT && g_quit_arm;
        if (sel) panel(x0 + 18, y - 14, x1 - 18, y + 44, 18, 0, red ? 0xFFD01020u : UI(0xFF));
        uint32_t c = sel ? (red ? 0xFFFFFFFFu : 0xFF000000u) : 0xFFFFFFFFu;
        text(x0 + 50, y, 5, v && !sel ? 0xFFB0B0B0u : c, l);
        if (v) {
            if (pick && (sel || (g_menu_mode == MODE_RACE && i <= MI_DIFFICULTY))) snprintf(s, sizeof(s), "< %s >", v);
            else snprintf(s, sizeof(s), "%s", v);
            text(x1 - 50 - text_w(5, s), y, 5, sel ? c : changed ? UI(0xFF) : 0xFFFFFFFFu, s);
        }
        y += row;
    }
    if (preview) draw_race_preview(preview, x1 + 24, y0);
    if (g_menu_sel == MI_DIFFICULTY) return;
    const char *oh = g_menu_sel == MI_OPT && MM->nopt && MM->opt_help ? MM->opt_help(g_menu_opt[g_menu_mode]) : 0;
    const char *h = g_menu_sel == MI_MODE ? MM->help
                  : g_menu_sel == MI_RACE_COURSE ? "CHOOSE THE COURSE TO RACE"
                  : oh ? oh
                  : g_menu_sel == MI_DIAMETER ? "CENTRED WHERE YOU START THE RUN"
                  : g_menu_sel == MI_FLAG && MM->flag_help ? MM->flag_help(g_menu_flag[g_menu_mode])
                  : g_menu_sel == MI_COURSE && g_lib_n ? (menu_course_out() ? "THIS COURSE IS OUT" : "NOT OUT YET")
                  : g_menu_sel == MI_ACTION && g_menu_mode == MODE_FREE ? "A GATE 10 M IN FRONT OF YOU"
                  : g_menu_sel == MI_SYNC ? "IF THE GATES MOVE WHEN YOU TURN" : "5D: MOVE / CHOOSE   BACK: CLOSE";
    text_c(y1 + 16, 3, 0xC0FFFFFFu, h);
    /* what is shown but not in use yet, and which button does it: back leaves everything as it was */
    if ((g_menu_sel == MI_MODE || g_menu_sel == MI_OPT || g_menu_sel == MI_FLAG) && (menu_mode_changed() || (g_menu_sel == MI_OPT && g_route && g_route->menu_changed())))
        text_c(y1 + 46, 3, UI(0xFF), "5D PRESS: USE IT   BACK: LEAVE IT");
    else if (g_menu_sel == MI_COURSE && g_lib_n && !menu_course_out()) text_c(y1 + 46, 3, UI(0xFF), "5D PRESS: LAY IT OUT");
    else if (g_menu_sel == MI_ACTION && g_menu_mode == MODE_FREE) text_c(y1 + 46, 3, UI(0xFF), "5D PRESS: DROP IT");
}

/* ---------------- frame ---------------- */
void core_cmd(double t, const char *m) {
    if (g_rec) fprintf(g_rec, "M %.3f %s\n", t - g_rec_t0, m);
    if (!strncmp(m, "clear", 5)) {
        race_original();
        g_start_difficulty = 0;
        g_course_pending = g_gates_pending = 0;
        g_ng = 0;
        g_p2p = 0;
        g_course_name[0] = 0;
        g_start_course[0] = 0;
        g_from.hash = 0;
        addons_course_clear();
        course_save();
        race_reset(1);
        printf("cmd clear: no gates\n");
        say(t, "CLEARED");
    } else if (!strncmp(m, "drop", 4)) {
        drop_gate(t, m[4] ? (float)atof(m + 5) : 0, "cmd");
    } else if (!strncmp(m, "place ", 6)) {
        if (place_track(t, m + 6)) g_start_course[0] = 0, g_start_difficulty = 0;
    } else if (!strncmp(m, "refresh", 7)) {
        core_refresh(t);
    } else if (!strncmp(m, "dial ", 5)) { /* from a recording: is the dial there (and an add-on's setting with it) */
        int there = 0;
        sscanf(m + 5, "%d", &there);
        g_dial_there = there;
        for (int i = 0; i < g_naddon; i++) if (g_addons[i]->cmd) g_addons[i]->cmd(t, m);
    } else if (!strncmp(m, "race", 4)) {
        race_reset(0);
        printf("cmd race: lap reset\n");
        say(t, "READY");
    } else if (!strncmp(m, "mode", 4)) {
        char nm[16] = "", opt[16] = "";
        int k = 0, o = 0;
        sscanf(m + 4, "%15s %15s", nm, opt);
        while (k < g_nmode && strcmp(nm, MODE_NAME(k))) k++;
        for (int i = 0; k < g_nmode && i < g_modes[k]->nopt; i++) if (!strcmp(opt, g_modes[k]->opt_name[i])) o = i + 1;
        if (k == MODE_RACE) o = atoi(opt);
        if (k == g_nmode) printf("cmd mode ?: %s\n", nm);
        else mode_set(t, k, o);
    } else if (!strncmp(m, "start", 5)) {
        run_abort(t, 1);
        if (place_start_course(t)) run_start(t);
    } else if (!strncmp(m, "abort", 5)) {
        run_abort(t, 0);
    } else if (!strncmp(m, "resetbest", 9)) {
        race_reset(1);
        g_pb_rings = 0;
        for (int i = 0; i < g_naddon; i++) if (g_addons[i]->chal_reset) g_addons[i]->chal_reset();
        chal_save();
        printf("cmd resetbest: lap, race and challenge records cleared\n");
        say(t, "RECORDS CLEARED");
    } else {
        int mine = 0;
        for (int i = 0; i < g_naddon && !mine; i++) mine = g_addons[i]->cmd && g_addons[i]->cmd(t, m);
        if (!mine) printf("cmd ?: %s\n", m);
    }
}

/* drone data lost (no gimbal data for 1 s, no GPS for 1.5 s: the gates then stay where they were on screen)
   or back: in the log only */
static void log_data(double t) {
    static int gim = -1, gps = -1;
    int a = g_qn && t - g_qs[g_qhead].t <= 1.0, b = g_fn && t - g_fs[g_fhead].t <= 1.5;
    if (a != gim) printf("ghostgates: gimbal data %s\n", a ? "on" : gim < 0 ? "not there yet" : "lost");
    if (b != gps) printf("ghostgates: GPS data %s\n", b ? "on" : gps < 0 ? "not there yet" : "lost");
    gim = a, gps = b;
}

int g_testpat;
/* GHOSTGATES_TEST: a fixed test card, no telemetry needed (does a recording or the display show plane 6?) */
static void test_card(double t) {
    uint32_t g = 0xFF00FF40u, y = 0xFFFFD000u;
    int m = 40;
    line(m, m, W - m, m, 8, g), line(W - m, m, W - m, H - m, 8, g);
    line(W - m, H - m, m, H - m, 8, g), line(m, H - m, m, m, 8, g);
    line(W / 2 - 60, H / 2, W / 2 + 60, H / 2, 4, g), line(W / 2, H / 2 - 60, W / 2, H / 2 + 60, 4, g);
    const char *s1 = "AR TEST HUD";
    text(W / 2 - text_w(10, s1) / 2, 140, 10, y, s1);
    char s2[32];
    snprintf(s2, sizeof(s2), "T %.1f", t);
    text(W / 2 - text_w(6, s2) / 2, H - 220, 6, 0xFFFFFFFFu, s2);
    float a = (float)fmod(t, 4.0) / 4 * 2 * (float)M_PI;
    disc(W / 2 + (int)(300 * cosf(a)), H / 2 + (int)(300 * sinf(a)), 30, 0xFFFF3030u);
}
static void frame_build(double t) {
    if (g_testpat) { test_card(t); return; }
    float q[4], Rg[3][3];
    log_data(t);
    memcpy(g_prev, g_pos, 12), g_prev_ok = g_pos_ok;
    if (!pose_at(t - g_delay, q, g_pos, &g_pos_ok)) { g_pos_ok = 0; draw_menu(t); return; }
    quat_mat(q, Rg);
    float c = cosf(g_yaw_off), s = sinf(g_yaw_off);
    for (int j = 0; j < 3; j++) {
        g_R[0][j] = c * Rg[0][j] - s * Rg[1][j];
        g_R[1][j] = s * Rg[0][j] + c * Rg[1][j];
        g_R[2][j] = Rg[2][j];
    }
    if (g_dial_waiting && t - g_dial_release_t >= MENU_DBL) {
        g_dial_waiting = 0;
        if (can_start_from_controls()) start_from_controls(t);
    }
    if (g_btn_drop) { /* free: a gate where the drone is now; other modes: start (or restart) the run */
        g_btn_drop = 0;
        if (g_mode == MODE_FREE) drop_gate(t, 0, "button");
        else { if (g_rec) fprintf(g_rec, "R %.3f button start\n", t - g_rec_t0); run_abort(t, 1); run_start(t); }
    }
    modes_step(t);
    race_step(t);
    for (int i = 0; i < g_naddon; i++) if (g_addons[i]->tick) g_addons[i]->tick(t);
    if (g_refresh_at > 0) { /* an edited course waits for the run to end, and for its result to be read */
        if (run_on()) g_refresh_at = t + 8;
        else if (t >= g_refresh_at) core_refresh(t);
    }

    int cam = camera_full(); /* the camera full screen: nothing that belongs in the drone's view */
    int nd = -1;
    if (g_pos_ok && !cam) {
        if (g_mode == MODE_FREE || g_mode == MODE_TRAIN || g_mode == MODE_RACE) {
            if (g_mode == MODE_TRAIN) draw_line();
            draw_ghost(t);
            draw_gates(t, &nd);
        }
        draw_rings(t);
        for (int i = 0; i < g_naddon; i++) {
            if (g_addons[i]->draw_any) g_addons[i]->draw_any(t);
            if (g_addons[i]->draw && is_mode(g_addons[i])) g_addons[i]->draw(t);
        }
    }
    draw_hud(t, nd, cam);
    draw_overlay(t, cam);
    draw_menu(t);
}
void core_frame(double t, uint32_t *px) {
    static uint32_t *last_px;
    if (px != last_px) { /* a new buffer: clear it all once; after that only what the last frame drew */
        memset(px, 0, (size_t)W * H * 4);
        for (int y = 0; y < H; y++) g_dx0[y] = W, g_dx1[y] = -1;
        last_px = px;
    }
    g_px = px;
    if (!g_gpx) font_init();
    g_nops = g_nedges = g_nchars = 0;
    frame_build(t);
    draw_all();
}

static const char *addons_log(void) {
    for (int i = 0; i < g_naddon; i++) {
        const char *s = g_addons[i]->log_any ? g_addons[i]->log_any() : 0;
        if (s) return s;
    }
    return "";
}
void core_log(double t, double fps) {
    char a[16] = "-";
    if (g_best > 0) fmt_time(a, sizeof(a), g_best);
    static const char *const RUN[] = {"idle", "countdown", "go", "done"};
    printf("ghostgates: %.0f fps, gim %d fc %d | pos N %.1f E %.1f up %.1f m | yaw off %.1f%s | %s %s | gates %d%s next %d laps %d best %s%s%s\n",
           fps, g_gim_n, g_fc_n, g_pos[0], g_pos[1], -g_pos[2], g_yaw_off * 180 / M_PI,
           g_been_air && -g_pos[2] <= AIR_M ? " (held)" : "", MODE_NAME(g_mode), RUN[g_run], g_ng, ROUTE ? g_route->log_tag : "", g_next + 1, g_laps, a,
           addons_log(), g_posfilter ? "" : " | raw GPS");
    (void)t;
}

/* the status file is put together in memory; ghostgates.c writes it on another thread (core_write) */
struct sbuf_s { char s[24576]; int n; };
static sbuf_t g_sb;
static void sb(sbuf_t *b, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    int k = vsnprintf(b->s + b->n, sizeof(b->s) - b->n, fmt, a);
    va_end(a);
    if (k > 0 && b->n + k < (int)sizeof(b->s)) b->n += k; /* what doesn't fit is left out whole */
}
void (*core_write)(const char *path, const char *data, size_t n);
void (*core_sync_save)(int ms);
void core_status(double t) {
    if (!g_status_path) return;
    sbuf_t *f = &g_sb;
    f->n = 0;
    float cam_hdg = atan2f(g_R[1][0], g_R[0][0]) * 180 / (float)M_PI;
    sb(f, "T %.1f\n", t - g_rec_t0);
    sb(f, "M %s %d %d\n", MODE_NAME(g_mode), g_run, mode_opt());
    if (g_mode == MODE_RACE && g_difficulty) sb(f, "LEVEL %s\n", race_level_names[g_difficulty]);
    if (g_course_pending && g_mode == MODE_FREE) sb(f, "I 1\n"); /* instruments only */
    if (ROUTE) sb(f, "%s", g_route->status);
    if (g_course_name[0] && g_ng) sb(f, "K %s\n", g_course_name); /* K: the course's title */
    if (g_pos_ok) sb(f, "D %.1f %.1f %.1f %.0f %.1f\n", g_pos[0], g_pos[1], -g_pos[2], cam_hdg, g_speed);
    /* C: the run's numbers. race: secs laps target | rings: clock rings 0 | free, train: lap secs laps 0 | add-ons: their
       own. secs -1 = not running */
    double el = g_run == RUN_GO ? t - g_run_t0 : -1;
    switch (g_mode) {
    case MODE_RACE: sb(f, "C %.1f %d %d\n", el, g_laps, g_race_laps); break;
    case MODE_RINGS: sb(f, "C %.1f %d 0\n", g_run == RUN_GO ? g_rings_clock : -1.0f, g_rings_n); break;
    case MODE_FREE: case MODE_TRAIN: sb(f, "C %.1f %d 0\n", g_lap_on ? t - g_lap_t0 : -1.0, g_laps); break;
    default:
        if (AM->status) AM->status(f, t, el);
        else sb(f, "C %.1f %d 0\n", g_lap_on ? t - g_lap_t0 : -1.0, g_laps);
        break;
    }
    if (g_mode == MODE_RINGS && (g_run == RUN_COUNT || g_run == RUN_GO))
        for (int k = 0; k < 2; k++)
            sb(f, "R %.1f %.1f %.1f %.0f %.1f %d\n", g_ring[k].c[0], g_ring[k].c[1], -g_ring[k].c[2],
                    g_ring[k].hdg * 180 / M_PI, 2 * g_ring[k].radius, k == 0);
    if (g_nhist) {
        sb(f, "A");
        for (int i = 0; i < g_nhist; i++) sb(f, " %.2f", g_hist[i]);
        sb(f, "\n");
    }
    float *pb = chal_pb();
    sb(f, "B %.2f\n", pb ? *pb : (float)g_best);
    if (g_run == RUN_DONE) sb(f, "X %.2f %d %.1f\n", g_score, g_score_pb, g_vmax * 3.6f);
    for (int i = 0; i < g_ng; i++) {
        float c[3];
        gate_c(i, c);
        sb(f, "G %d %.1f %.1f %.1f %.0f %d %.1f\n", i + 1, c[0], c[1], g_gates[i].h, g_gates[i].hdg * 180 / M_PI,
                i == g_next, 2 * g_gates[i].half);
    }
    int left = -1;
    for (int i = 0; i < g_naddon; i++) {
        if (g_addons[i]->status_any) g_addons[i]->status_any(f);
        if (g_addons[i]->left && left < 0) left = g_addons[i]->left();
    }
    sb(f, "L %d %.1f %.1f %.1f %d\n", g_laps, g_lap_on ? t - g_lap_t0 : -1.0, g_best, g_last_lap, left);
    if (core_write) { core_write(g_status_path, f->s, (size_t)f->n); return; }
    char tmp[320];
    snprintf(tmp, sizeof(tmp), "%s.tmp", g_status_path);
    FILE *o = fopen(tmp, "w");
    if (!o) return;
    fwrite(f->s, 1, (size_t)f->n, o);
    fclose(o);
#ifdef _WIN32
    remove(g_status_path); /* Windows rename does not replace */
#endif
    rename(tmp, g_status_path);
}

/* ---------------- add-ons ----------------
   The full version's extra modes, in src/addons/, are built into this file when they are there: they use what is above
   as their own. GhostGates Core (the free version) is built without them. */
#if defined(__has_include)
#if __has_include("addons/addons.c")
#define GG_ADDONS 1
#include "addons/addons.c"
#endif
#endif
#ifndef GG_ADDONS
static void addons_init(void) {}
#endif
