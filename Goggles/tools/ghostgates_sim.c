/*
 * ghostgates_sim: play every mode through the real core with a simulated drone, no flight needed. The drone
 * reads the core's own status file (the one the app's map reads) ten times a second and flies at what
 * the mode shows: the next gate, the active ring (and what an add-on's mode shows). Telemetry goes in
 * like the goggles' (10 Hz gimbal quaternion with an arbitrary yaw zero, FC fixes with 0.3 m GPS noise),
 * frames are drawn at 50 Hz, and frames are saved as PPM at the interesting moments.
 *
 *   ghostgates_sim race|train|rings|free|p2p|menu|place|placegps|placering|ladder <out_dir> [stop_at_s]
 *
 * p2p: the race loop as a point-to-point track (without the add-on for it, flown as a loop, the line kept).
 * menu: pictures of the goggles menu, its rows and VIDEO SYNC. SEED=n: other noise, QUICK=1: no pictures.
 * The add-ons' modes have scenarios of their own in tools/addons/sim_addons.c (the full version).
 *
 * place: the drone takes off facing east and lays out the race loop with "place" (a ghostgates-pc track file),
 * then races it; the loop must come out turned 90 degrees, its north along the camera.
 * placegps: the same with a "# gps:" line; the loop must land at its GPS place, not turned.
 * placering: the place loop with gates 1, 2 and 4 as rings ("ring" after the size); it must still race.
 *
 * ladder: hover before eight gates in a winding line and take a picture with them all green, then with
 * colours from GhostGates PC's editor (how the gates fade with their place in the order).
 *
 * stop_at_s ends the run early, leaving status.txt as it was then (handy for the app's demo screens).
 *
 * Builds with any C compiler (tools/build_sim.ps1 builds it with the NDK to run on an Android phone).
 */
#define _USE_MATH_DEFINES
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/ghostgates_core.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define EARTH_R 6371000.0
#define GYRO_ZERO 0.70f /* rad: the gimbal's yaw zero is arbitrary */

static float pn, pe, ph, vn, ve, vu, hdg; /* drone: metres north, east, up; m/s; heading rad */
static uint32_t rs = 12345;
static float urand(void) { rs = rs * 1664525u + 1013904223u; return ((rs >> 8) + 0.5f) / 16777216.0f; }
static float gauss(void) { return sqrtf(-2 * logf(urand())) * cosf(2 * (float)M_PI * urand()); }

/* ---- status file ---- */
typedef struct {
    char mode[16];
    int run, ng, nr, nextg;
    float g[32][7], r[2][6];
} st_t;
static st_t st;
static const char *g_stat;
static void sim_status(const char *l); /* an add-on's status line; NULL: a new status file */

static void read_status(void) {
    memset(&st, 0, sizeof(st));
    st.nextg = -1;
    sim_status(NULL);
    FILE *f = fopen(g_stat, "r");
    if (!f) return;
    char l[256];
    while (fgets(l, sizeof(l), f)) {
        float *g = st.g[st.ng], *r = st.r[st.nr];
        if (l[0] == 'M') sscanf(l, "M %15s %d", st.mode, &st.run);
        else if (l[0] == 'G' && st.ng < 32 &&
                 sscanf(l, "G %f %f %f %f %f %f %f", &g[0], &g[1], &g[2], &g[3], &g[4], &g[5], &g[6]) == 7) {
            if (g[5] > 0.5f) st.nextg = st.ng;
            st.ng++;
        } else if (l[0] == 'R' && st.nr < 2 &&
                   sscanf(l, "R %f %f %f %f %f %f", &r[0], &r[1], &r[2], &r[3], &r[4], &r[5]) == 6) st.nr++;
        else sim_status(l);
    }
    fclose(f);
}

/* ---- autopilot: desired velocity ---- */
static int g_brake = 1; /* slow down near the aim point (off when chasing something that moves) */
static void aim_at(float n, float e, float u, float spd, float d[3]) {
    float dn = n - pn, de = e - pe, l = sqrtf(dn * dn + de * de);
    float k = l > 0.01f ? (g_brake ? fminf(spd, l * 1.2f) : spd) / l : 0;
    d[0] = dn * k, d[1] = de * k;
    d[2] = fmaxf(-3, fminf(3, (u - ph) * 1.2f));
}
/* through a gate or ring at (n e up) facing heading hdeg: line up on its axis, then go through */
static void through(const float *c, float hdeg, float spd, float d[3]) {
    float a = hdeg * (float)M_PI / 180, dn = cosf(a), de = sinf(a);
    float rn = pn - c[0], re = pe - c[1], s = rn * dn + re * de <= 0 ? 1.f : -1.f;
    float along = s * (rn * dn + re * de);
    float k = along < -3 ? along * 0.4f : 10;
    aim_at(c[0] + s * dn * k, c[1] + s * de * k, c[2], spd, d);
}

/* add-on modes (tools/addons/sim_addons.c, the full version): their status lines, how the drone flies them, their scenarios */
#if defined(__has_include)
#if __has_include("addons/sim_addons.c")
#define GG_ADDONS 1
#include "addons/sim_addons.c"
#endif
#endif
#ifndef GG_ADDONS
static void sim_status(const char *l) { (void)l; }
static int sim_autopilot(float spd, float d[3], int go) { (void)spd, (void)d, (void)go; return 0; } /* 1: flown */
static void sim_init(const char *sc) { (void)sc; }
static float sim_speed(const char *sc, float spd) { (void)sc; return spd; }
static int sim_mode(const char *sc, char *m, size_t n) { (void)sc, (void)m, (void)n; return 0; } /* 1: m is the mode command */
static int sim_start(const char *sc, double t) { (void)sc, (void)t; return 0; } /* 1: started its own way */
static void sim_step(double t, int frame) { (void)t, (void)frame; }
static int sim_turn(float dt, int frame, double t) { (void)dt, (void)frame, (void)t; return 0; } /* 1: turned the camera */
static void sim_look(float *want) { (void)want; }
static void sim_end(const char *sc, double t, double t_go, double *t_done, double *next_shot, double *tmax) {
    (void)sc, (void)t, (void)t_go, (void)t_done, (void)next_shot, (void)tmax;
}
#endif

static void autopilot(float spd, float d[3]) {
    d[0] = d[1] = 0, d[2] = (10 - ph) * 0.8f; /* default: hover at 10 m */
    int go = st.run == 2;
    if (!strcmp(st.mode, "rings") && st.nr && (go || st.run == 1)) {
        if (go) through(st.r[0], st.r[0][3], spd, d);
    } else if (sim_autopilot(spd, d, go)) {
    } else if ((!strcmp(st.mode, "race") && go) || !strcmp(st.mode, "train") || !strcmp(st.mode, "free")) {
        if (st.nextg >= 0) {
            float *g = st.g[st.nextg], c[3] = {g[1], g[2], g[3]};
            through(c, g[4], spd, d);
        }
    }
}

/* ---- frames ---- */
static void save_ppm(const char *path, const uint32_t *px) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    unsigned char *row = malloc(W * 3);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint32_t c = px[y * W + x];
            unsigned a = c >> 24, r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
            /* a sky-to-ground backdrop, so the overlay can be judged against both */
            unsigned br = y < H / 2 ? 120 : 70, bg = y < H / 2 ? 150 : 90, bb = y < H / 2 ? 190 : 60;
            row[x * 3] = (unsigned char)((r * a + br * (255 - a)) / 255);
            row[x * 3 + 1] = (unsigned char)((g * a + bg * (255 - a)) / 255);
            row[x * 3 + 2] = (unsigned char)((b * a + bb * (255 - a)) / 255);
        }
        fwrite(row, 1, W * 3, f);
    }
    free(row);
    fclose(f);
}

static int g_beeps;
static void beep_count(int n) { g_beeps += n; }

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: ghostgates_sim race|train|rings|... out_dir\n"); return 2; }
    const char *sc = argv[1], *out = argv[2];
    static char course[400], tmp[420], stat[420], res[420];
    snprintf(course, sizeof(course), "%s/sim_course.txt", out);
    snprintf(stat, sizeof(stat), "%s/status.txt", out);
    snprintf(res, sizeof(res), "%s/results.txt", out);
    remove(course);
    snprintf(tmp, sizeof(tmp), "%s.best", course), remove(tmp);
    snprintf(tmp, sizeof(tmp), "%s.chal", course), remove(tmp);
    g_stat = stat, g_status_path = stat, g_results_path = res, g_session = "sim";
    core_beep = beep_count;
    if (getenv("SEED")) rs += (uint32_t)atoi(getenv("SEED")) * 7919;
    int quick = getenv("QUICK") != NULL;
    core_init(course, 0, 1, 814, 0.08);
    core_set_origin(0, 0);
    sim_init(sc);
    int gps_track = !strcmp(sc, "placegps");
    int ring_track = !strcmp(sc, "placering");
    int placing = !strcmp(sc, "place") || gps_track || ring_track;
    int p2p = !strcmp(sc, "p2p"), menu = !strcmp(sc, "menu");
    if (p2p) placing = 1;
    int gates = !strcmp(sc, "race") || !strcmp(sc, "train") || placing || menu;
    if (placing) hdg = (float)M_PI / 2; /* camera east: the track's north must end up east */
    if (gates && !placing) { /* a four-gate loop, flown north, east, south, west */
        core_add_gate_ned(15, 0, 10, 0, 4);
        core_add_gate_ned(40, 25, 10, 90, 4);
        core_add_gate_ned(15, 50, 10, 180, 4);
        core_add_gate_ned(-10, 25, 10, 270, 4);
    }
    int ladder = !strcmp(sc, "ladder");
    uint32_t *px = malloc((size_t)W * H * 4);
    double t = 0, tmax = argc > 3 && atof(argv[3]) > 0 ? atof(argv[3]) : 400, t_done = -1, t_go = -1, t_cd = -1,
           next_shot = 1e9;
    int prev_run = 0, laps_seen = 0, shots = 0;
    float d[3] = {0, 0, 0}, spd = sim_speed(sc, 7);
    for (int frame = 1; t < tmax; frame++) {
        t = frame * 0.02;
        /* the script */
        if (placing && frame == 220) { /* the same loop as a ghostgates-pc track, placed from the hovering drone */
            snprintf(tmp, sizeof(tmp), "%s/track.txt", out);
            FILE *f = fopen(tmp, "w");
            fprintf(f, "# ghostgates-pc course: north east up(m) heading(deg) size(m)\n# name: sim loop\n");
            /* a GPS track whose Home Point is 30 m north, 20 m east of the sim origin: whatever the drone
               faces, gate 1 must land at n 45 e 20 heading 0 */
            if (gps_track) fprintf(f, "# gps: %.9f %.9f\n", 30 / EARTH_R * 180 / M_PI, 20 / EARTH_R * 180 / M_PI);
            if (p2p) fprintf(f, "# route: point\n");
            if (ring_track) /* rings 4 m across, except a square gate 3 to show both */
                fprintf(f, "N 15 0 10 0 4 ring\nN 40 25 10 90 4 ring\nN 15 50 10 180 4\nN -10 25 10 270 4 ring\n");
            else
                fprintf(f, "N 15 0 10 0 4\nN 40 25 10 90 4\nN 15 50 10 180 4\nN -10 25 10 270 4\n");
            fclose(f);
            char m[440];
            snprintf(m, sizeof(m), "place %s", tmp);
            core_cmd(t, m);
            core_status(t);
            read_status();
            printf("sim place: drone at n %.1f e %.1f, %d gates\n", pn, pe, st.ng);
            for (int i = 0; i < st.ng; i++)
                printf("sim place: gate %d at n %.1f e %.1f up %.1f heading %.0f\n", i + 1, st.g[i][1], st.g[i][2], st.g[i][3], st.g[i][4]);
        }
        if (ladder && (frame == 250 || frame == 320)) { /* a GPS track at the sim origin, plain, then coloured */
            static const char *const COL[8] = {"", " #20D0FF", " #FF8C1A", " #FF4FD0", " #FFE820", " #FF4040", " ring #A070FF", " #5090FF"};
            snprintf(tmp, sizeof(tmp), "%s/track.txt", out);
            FILE *f = fopen(tmp, "w");
            fprintf(f, "# name: ladder\n# gps: 0.0000001 0.0000001\n");
            for (int i = 0; i < 8; i++)
                fprintf(f, "N %.2f %.2f %.1f %.1f 4.0%s\n", 12 + 13.f * i, 7 * sinf(i * 1.1f) + 0.5f * i, 10 + (i % 3) * 1.5f,
                        20 * cosf(i * 1.1f), frame == 250 ? "" : COL[i]);
            fclose(f);
            char m[440];
            snprintf(m, sizeof(m), "place %s", tmp);
            core_cmd(t, m);
        }
        if (ladder && (frame == 319 || frame == 480)) { /* past the "TRACK 8 GATES" message */
            snprintf(tmp, sizeof(tmp), "%s/ladder_%s.ppm", out, frame == 319 ? "1_green" : "2_colours");
            save_ppm(tmp, px);
            if (frame == 480) break;
        }
        if (menu) { /* what the pilot presses, one key each 0.4 s; a picture after the ones with a name */
            static const struct { int key; const char *shot; } KEY[] = {
                {K_BACK, 0}, {K_BACK, "1_free"}, {K_DOWN, 0}, {K_RIGHT, "2_route"}, {K_UP, 0}, {K_RIGHT, 0}, {K_RIGHT, "3_race"},
                {K_RIGHT, 0}, {K_RIGHT, 0}, {K_RIGHT, 0}, {K_RIGHT, 0}, {K_DOWN, 0}, {K_RIGHT, 0}, {K_RIGHT, 0}, {K_RIGHT, "4_draw"},
                {K_DOWN, 0}, {K_DOWN, 0}, {K_DOWN, 0}, {K_ENTER, 0}, {K_RIGHT, 0}, {K_RIGHT, "5_sync"}, {K_ENTER, "6_closed"},
                {K_BACK, 0}, {K_BACK, 0}, {K_LEFT, 0}, {K_DOWN, 0}, {K_RIGHT, "7_dogfight"}, {0, 0}};
            int k = (frame - 250) / 20;
            if (frame >= 250 && KEY[k].key && (frame - 250) % 20 == 0) core_key(t, KEY[k].key, 0);
            if (frame >= 250 && KEY[k].shot && (frame - 250) % 20 == 15) {
                snprintf(tmp, sizeof(tmp), "%s/menu_%s.ppm", out, KEY[k].shot);
                save_ppm(tmp, px);
                printf("sim menu: %s\n", KEY[k].shot);
            }
            if (frame >= 250 && !KEY[k].key) break;
        }
        if (frame == 250 && !ladder && !menu) {
            char m[32];
            if (!strcmp(sc, "race") || placing) snprintf(m, sizeof(m), "mode race 2");
            else if (!strcmp(sc, "train")) snprintf(m, sizeof(m), "mode train");
            else if (!sim_mode(sc, m, sizeof(m))) snprintf(m, sizeof(m), "mode %s", sc);
            core_cmd(t, m);
        }
        if (frame == 350 && !ladder && !menu) {
            if (!sim_start(sc, t)) core_cmd(t, "start");
        }
        if (frame % 5 == 0) { /* 10 Hz: steer, move, telemetry */
            core_status(t);
            read_status();
            if (!strcmp(sc, "train")) spd = 6 + laps_seen; /* faster each lap: new bests, green splits */
            autopilot(frame < 200 ? 0 : spd, d);
            if (ladder) d[0] = d[1] = 0, d[2] = (10 - ph) * 0.8f; /* hover */
            if (frame < 200) d[2] = (10 - ph) * 0.8f; /* take off to 10 m */
        }
        float dt = 0.02f, amax = 6;
        float dv[3] = {d[0] - vn, d[1] - ve, d[2] - vu}, l = sqrtf(dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2]);
        float k = l > amax * dt ? amax * dt / l : 1;
        vn += dv[0] * k, ve += dv[1] * k, vu += dv[2] * k;
        pn += vn * dt, pe += ve * dt, ph += vu * dt;
        if (ph < 0) ph = 0, vu = 0;
        sim_step(t, frame);
        if (sim_turn(dt, frame, t)) {
        } else if (vn * vn + ve * ve > 2.25f) { /* turn the camera towards where it is going, smoothly */
            float want = atan2f(ve, vn);
            sim_look(&want);
            float e = want - hdg;
            while (e > (float)M_PI) e -= 2 * (float)M_PI;
            while (e < -(float)M_PI) e += 2 * (float)M_PI;
            hdg += e * fminf(1, 4 * dt);
        }
        if (frame % 5 == 0) {
            float y2 = (hdg - GYRO_ZERO) / 2, q[4] = {cosf(y2), 0, 0, sinf(y2)};
            core_gimbal(t, 5000 + frame * 20LL, q);
            float hd = hdg * 180 / (float)M_PI;
            while (hd < 0) hd += 360;
            int16_t v[7] = {(int16_t)lrintf(ph * 10), (int16_t)lrintf(vn * 10), (int16_t)lrintf(ve * 10),
                            (int16_t)lrintf(-vu * 10), 0, 0, (int16_t)lrintf(hd * 10)};
            double lat = (pn + 0.3f * gauss()) / EARTH_R, lon = (pe + 0.3f * gauss()) / EARTH_R;
            core_fc(t, 1 + frame % 255, lat == 0 && lon == 0 ? 1e-9 : lat, lon, v);
        }
        core_frame(t, px);
        /* moments worth a picture: countdown, after GO, every 12 s while going, the results */
        if (st.run != prev_run) {
            if (st.run == 1) t_cd = t, next_shot = t + 1.2;
            if (st.run == 2) t_go = t, next_shot = t + (gates ? 9 : 5);
            if (st.run == 3) t_done = t, next_shot = t + 1.5;
            printf("t %6.1f  run %d -> %d\n", t, prev_run, st.run);
            prev_run = st.run;
        }
        if (!strcmp(sc, "train")) { /* training has no end: watch the laps */
            FILE *f = fopen(stat, "r");
            char l[256];
            int laps = laps_seen;
            while (f && fgets(l, sizeof(l), f)) sscanf(l, "C %*f %d", &laps);
            if (f) fclose(f);
            laps_seen = laps;
            if (laps_seen >= 4 && t_done < 0) t_done = t, tmax = t + 4;
            static int prev_next = -1, took;
            if (laps_seen >= 2 && st.nextg != prev_next && prev_next >= 0 && !took) next_shot = t + 0.4, took = 1;
            prev_next = st.nextg; /* lap 3: a picture just after a gate, with the split and accuracy */
        }
        sim_end(sc, t, t_go, &t_done, &next_shot, &tmax);
        if (t >= next_shot) {
            char p[460];
            snprintf(p, sizeof(p), "%s/%s_%02d.ppm", out, sc, ++shots);
            if (!quick) save_ppm(p, px);
            printf("t %6.1f  shot %s\n", t, p);
            if (st.run == 3 && t - t_done < 4) next_shot = t + 6;          /* the panel, then after it */
            else if (st.run == 3) next_shot = 1e9, tmax = t + 0.5;
            else next_shot = t + 12;
        }
        if (t_done < 0 && t_go > 0 && t - t_go > 300) { printf("sim: run did not finish in 300 s\n"); break; }
    }
    printf("sim %s: %.1f s, countdown at %.1f, go at %.1f, done at %.1f, %d beeps, %d shots\n", sc, t, t_cd, t_go,
           t_done, g_beeps, shots);
    FILE *f = fopen(res, "r");
    char l[256];
    while (f && fgets(l, sizeof(l), f)) printf("result: %s", l);
    if (f) fclose(f);
    free(px);
    return 0;
}
