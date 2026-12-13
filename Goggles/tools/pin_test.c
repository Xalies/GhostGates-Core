/*
 * pin_test: how well do the gates stay pinned? Flies a simulated drone whose pose is known exactly (turns,
 * banks, a tilted camera on a tilt-only gimbal, like the Avata) through the real core, with telemetry that
 * arrives as late and as unevenly as measured on the goggles, and compares every frame's pose with the truth.
 *
 * Measured on captures of 2026-12-08 (the drone's own 100 ms clock against the arrival): half the messages come
 * up to 18 ms later than the quickest ones, 1 in 10 over 36 ms, 1 in 100 over 90 ms.
 *
 *   pin_test            prints, per flight, the error in pixels and degrees, and how far the compass offset strays
 *
 * Includes the core's source, to see its pose. -DCORE=\"file\" picks another version; -DOLD for one from before
 * the sample clock (arguments of core_gimbal and core_fc). Exit 1 if a limit at the end is passed (not with OLD).
 */
#ifndef CORE
#define CORE "../src/ghostgates_core.c"
#endif
#include CORE

#define GYRO0 0.7   /* the gimbal's arbitrary yaw zero */
#define LATE_G 0.030 /* s, the quickest messages are this late */
#define LATE_F 0.034

static uint32_t rs2 = 777;
static double ur(void) { rs2 = rs2 * 1664525u + 1013904223u; return ((rs2 >> 8) + 0.5) / 16777216.0; }
static double gs(void) { return sqrt(-2 * log(ur())) * cos(2 * M_PI * ur()); }
static double lateness(void) { /* the measured spread, over the quickest */
    double u = ur();
    if (u < 0.5) return 0.018 * u / 0.5;
    if (u < 0.9) return 0.018 + 0.018 * (u - 0.5) / 0.4;
    if (u < 0.99) return 0.036 + 0.054 * (u - 0.9) / 0.09;
    return 0.090 + 0.05 * (u - 0.99) / 0.01;
}

typedef struct { double n, e, h, vn, ve, vu, yaw, pitch, roll, tilt; } pose_t; /* tilt: gimbal against level */
/* flights: 0 hover and look round, 1 fast banked S-turns, 2 a 60 m circle at speed, 3 stop-and-go yaw flicks, 4 as 0, and the
   FC's heading is 131 deg out until its compass locks at 12 s (as on 2026-12-13) */
static const char *const FL[5] = {"look round", "banked S-turns", "fast circle", "yaw flicks", "compass locks"};
static void truth(int k, double t, pose_t *p) {
    memset(p, 0, sizeof(*p));
    p->h = 12, p->tilt = 0.12;
    double ramp = t < 6 ? 0 : t < 8 ? (t - 6) / 2 : 1; /* still for 6 s */
    if (k == 0 || k == 4) {
        p->yaw = ramp * 1.2 * sin(0.9 * t), p->pitch = 0.03 * sin(t), p->roll = 0.04 * sin(1.3 * t);
        p->h = 12 + 0.5 * sin(0.4 * t), p->vu = 0.2 * cos(0.4 * t);
    } else if (k == 1) {
        double w = 1.1, yr = ramp * 1.3 * cos(w * t);
        p->yaw = ramp * 1.3 / w * sin(w * t);
        p->roll = yr * 0.55, p->pitch = -0.25 * ramp, p->tilt = -0.30; /* camera looks 17 deg down from level */
        p->vn = 9 * ramp, p->ve = 3 * ramp * cos(w * t);
        p->n = t < 6 ? 0 : t < 8 ? 9 * (t - 6) * (t - 6) / 4 : 9 + 9 * (t - 8);
        p->e = ramp * 3 / w * sin(w * t);
    } else if (k == 2) {
        double w = t < 6 ? 0 : 0.40, a = t < 6 ? 0 : w * (t - 6);
        p->n = 30 * sin(a), p->e = 30 - 30 * cos(a), p->vn = 30 * w * cos(a), p->ve = 30 * w * sin(a);
        p->yaw = a, p->roll = t < 6 ? 0 : 0.45, p->pitch = t < 6 ? 0 : -0.2, p->tilt = t < 6 ? 0.1 : -0.35;
    } else { /* every 2 s a 70 degree flick in 0.45 s */
        double c = floor(t / 2), u = (t - 2 * c) / 0.45;
        double s = u >= 1 ? 1 : u * u * (3 - 2 * u);
        double a = ((int)c & 1) ? 1.22 : 0, b = ((int)c & 1) ? 0 : 1.22;
        p->yaw = t < 6 ? 0 : a + (b - a) * s;
        p->roll = t < 6 || u >= 1 ? 0 : 0.5 * sin(M_PI * u);
    }
}
static void m3(double pitch, double roll, double yaw, double R[3][3]) { /* body to NED, yaw pitch roll */
    double cp = cos(pitch), sp = sin(pitch), cr = cos(roll), sr = sin(roll), cy = cos(yaw), sy = sin(yaw);
    R[0][0] = cp * cy, R[0][1] = sr * sp * cy - cr * sy, R[0][2] = cr * sp * cy + sr * sy;
    R[1][0] = cp * sy, R[1][1] = sr * sp * sy + cr * cy, R[1][2] = cr * sp * sy - sr * cy;
    R[2][0] = -sp, R[2][1] = sr * cp, R[2][2] = cr * cp;
}
/* the camera: it shares the body's right axis (the gimbal only tilts), its forward axis is `tilt` above level */
static void cam(const pose_t *p, double yaw_zero, double R[3][3]) {
    double B[3][3];
    m3(p->pitch, p->roll, p->yaw - yaw_zero, B);
    double a = p->tilt - p->pitch, c = cos(a), s = sin(a); /* turn about the body's y */
    for (int i = 0; i < 3; i++) {
        double x = B[i][0], z = B[i][2];
        R[i][0] = c * x - s * z, R[i][1] = B[i][1], R[i][2] = s * x + c * z;
    }
}
static void m2q(double R[3][3], float q[4]) {
    double w = sqrt(fmax(0, 1 + R[0][0] + R[1][1] + R[2][2])) / 2;
    if (w > 0.1) {
        q[0] = (float)w, q[1] = (float)((R[2][1] - R[1][2]) / (4 * w)), q[2] = (float)((R[0][2] - R[2][0]) / (4 * w)), q[3] = (float)((R[1][0] - R[0][1]) / (4 * w));
    } else {
        double z = sqrt(fmax(0, 1 - R[0][0] - R[1][1] + R[2][2])) / 2;
        q[3] = (float)z, q[0] = (float)((R[1][0] - R[0][1]) / (4 * z)), q[1] = (float)((R[0][2] + R[2][0]) / (4 * z)), q[2] = (float)((R[1][2] + R[2][1]) / (4 * z));
    }
}

typedef struct { double at, t; int kind; float q[4]; int16_t v[7]; double lat, lon; } msg_t;
static int msg_cmp(const void *a, const void *b) { double x = ((const msg_t *)a)->at, y = ((const msg_t *)b)->at; return x < y ? -1 : x > y; }
static double pc(double *v, int n, double f) { return v[(int)(f * (n - 1))]; }
static int dcmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

typedef struct { float R[3][3], p[3]; double t; } out_t;

static int run(int k, double limit_p95, double limit_jump) {
    enum { SECS = 40 };
    static msg_t ms[SECS * 20 + 8];
    static out_t out[SECS * 100];
    static uint32_t px[W * H];
    int nm = 0, no = 0;
    double lastg = 0, lastf = 0;
    for (int i = 0; i < SECS * 10; i++) {
        pose_t p;
        double R[3][3], tg = i * 0.1, tf = i * 0.1 + 0.037;
        truth(k, tg, &p);
        cam(&p, GYRO0, R);
        msg_t *g = &ms[nm++];
        g->kind = 0, g->t = tg, g->at = fmax(lastg, tg + LATE_G + lateness()), lastg = g->at;
        m2q(R, g->q);
        truth(k, tf, &p);
        msg_t *f = &ms[nm++];
        f->kind = 1, f->t = tf, f->at = fmax(lastf, tf + LATE_F + lateness()), lastf = f->at;
        static double gn, ge; /* GPS wanders slowly, with a little noise */
        gn += 0.02 * gs() - 0.005 * gn, ge += 0.02 * gs() - 0.005 * ge;
        f->lat = (p.n + gn) / EARTH_R + 1e-7, f->lon = (p.e + ge) / EARTH_R + 1e-7;
        double hd = p.yaw * 180 / M_PI + (k == 4 && tf < 12 ? 131 : 0);
        while (hd > 180) hd -= 360;
        while (hd < -180) hd += 360;
        int16_t v[7] = {(int16_t)lrint(p.h * 10), (int16_t)lrint(p.vn * 10), (int16_t)lrint(p.ve * 10), (int16_t)lrint(-p.vu * 10),
                        (int16_t)lrint(p.pitch * 1800 / M_PI), (int16_t)lrint(p.roll * 1800 / M_PI), (int16_t)lrint(hd * 10)};
        memcpy(f->v, v, sizeof(v));
    }
    qsort(ms, nm, sizeof(ms[0]), msg_cmp);
    int im = 0;
    g_qn = g_fn = 0, g_have_off = g_been_air = 0, g_have_origin = 0, g_pos_ok = 0;
#ifndef OLD
    core_pose_reset();
#endif
    core_set_origin(0, 0);
    double off0 = GYRO0, stray = 0;
    for (double t = 1; t < SECS - 1; t += 0.0103) {
        while (im < nm && ms[im].at <= t) {
            const msg_t *m = &ms[im++];
#ifdef OLD
            double at = t; /* it was stamped when the frame loop read it */
            if (m->kind) core_fc(at, m->lat, m->lon, m->v);
            else core_gimbal(at, m->q);
#else
            if (m->kind) core_fc(m->at, 1 + (int)lrint(m->t * 50) % 255, m->lat, m->lon, m->v);
            else core_gimbal(m->at, 5000 + lrint(m->t * 1000), m->q);
#endif
        }
        core_frame(t, px);
        if (t < (k == 4 ? 12.7 : 9)) continue;
        stray = fmax(stray, fabs(wrapf((float)(g_yaw_off - off0))));
        out_t *o = &out[no++];
        o->t = t;
        memcpy(o->R, g_R, sizeof(g_R)), memcpy(o->p, g_pos, 12);
    }
    /* A constant delay is what VIDEO SYNC in the menu takes out, so compare with the truth at the best constant one.
       The compass offset's error counts. Error: where a point 15 m ahead of the true camera lands, in pixels. */
    static double e[SECS * 100], jump[SECS * 100], hop[SECS * 100];
    double best = 1e300, bl = 0, b50 = 0, b95 = 0, b99 = 0, j99 = 0, jm = 0;
    for (double L = 0.02; L < 0.22; L += 0.004) {
        double s2 = 0;
        static double uu[SECS * 100], vv[SECS * 100];
        for (int i = 0; i < no; i++) {
            pose_t p;
            double R[3][3];
            truth(k, out[i].t - L, &p);
            cam(&p, 0, R);
            /* direction only: GPS wander moves everything together and is not what is tested here */
            double d[3] = {R[0][0], R[1][0], R[2][0]}, b[3];
            for (int j = 0; j < 3; j++) b[j] = out[i].R[0][j] * d[0] + out[i].R[1][j] * d[1] + out[i].R[2][j] * d[2];
            uu[i] = 814 * atan2(b[1], b[0]), vv[i] = 814 * atan2(b[2], hypot(b[0], b[1]));
            e[i] = hypot(uu[i], vv[i]), s2 += e[i] * e[i];
        }
        if (s2 >= best) continue;
        best = s2, bl = L;
        for (int i = 0; i < no; i++) jump[i] = i ? hypot(uu[i] - uu[i - 1], vv[i] - vv[i - 1]) : 0;
        qsort(e, no, sizeof(double), dcmp), qsort(jump, no, sizeof(double), dcmp);
        b50 = pc(e, no, .5), b95 = pc(e, no, .95), b99 = pc(e, no, .99), j99 = pc(jump, no, .99), jm = jump[no - 1];
    }
    /* position: how far a frame's step is from the step flown, in cm (the slow wander of GPS itself is left out) */
    for (int i = 1; i < no; i++) {
        pose_t a, b;
        truth(k, out[i - 1].t - bl, &a), truth(k, out[i].t - bl, &b);
        double n = out[i].p[0] - out[i - 1].p[0] - (b.n - a.n), x = out[i].p[1] - out[i - 1].p[1] - (b.e - a.e);
        hop[i - 1] = 100 * hypot(hypot(n, x), out[i].p[2] - out[i - 1].p[2] + (b.h - a.h));
    }
    qsort(hop, no - 1, sizeof(double), dcmp);
    printf("%-15s error px: half under %5.1f, 95%% under %5.1f, 99%% under %5.1f | frame-to-frame jump px: 99%% under %4.1f, worst %5.1f | position hop cm: 99%% under %4.1f, worst %4.1f | compass offset strays %4.1f deg | at %.0f ms\n",
           FL[k], b50, b95, b99, j99, jm, pc(hop, no - 1, .99), hop[no - 2], stray * 180 / M_PI, bl * 1000);
    return b95 > limit_p95 || j99 > limit_jump || stray > 0.02;
}

int main(void) {
    core_init("pin_course.txt", 0, 1, 814, 0.08);
    int bad = 0;
    static const double P95[5] = {4, 5, 3, 40, 4}, J99[5] = {2, 2, 2, 20, 2};
    for (int k = 0; k < 5; k++) bad |= run(k, P95[k], J99[k]);
#ifdef OLD
    bad = 0;
#endif
    printf("pin_test: %s\n", bad ? "FAILED" : "ok");
    return bad;
}
