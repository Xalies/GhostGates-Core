/*
 * ghostgates core: telemetry filters, course, race (passes, laps, ghost), challenges, drawing into a
 * 1920x1080 ARGB buffer. No DJI libraries, sockets or clocks: the goggles main (ghostgates.c) and the PC
 * replay (tools/ghostgates_replay.c) both drive it with explicit times in seconds.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define W 1920
#define H 1080

/* setup */
void core_init(const char *course_path, int bench, int posfilter, float f_px_per_rad, double delay_s);
void core_set_origin(double lat0, double lon0); /* replay: fix the origin before the first sample */
void core_replay_legacy_arena(int legacy_radius); /* replay: recorded arena choices were radii before the diameter change */
void core_add_gate_ned(float n, float e, float h, float hdg_deg, float size_m); /* replay: recorded gates */

/* inputs */
/* t: when the message arrived. ms: the drone's own clock in it (04/05 payload +12), tick: the FC's 50 Hz counter
   (03/43 payload +40, 1 to 255 round and round); -1 when there is none (recordings from before 2026-12-13) */
void core_gimbal(double t, long long ms, const float q[4]);
void core_fc(double t, int tick, double lat, double lon, const int16_t v[7]); /* 03/43: h vn ve vd pitch roll yaw */
void core_pose_reset(void); /* tests: forget all telemetry */
void core_button(double t, int down); /* old RC shutter double tap: only the replay of older flights uses it */
/* Keep the IDs for flight replay. Older recordings used 8 for a single shot. */
enum { K_BACK = 1, K_ENTER, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_DIAL, K_DIAL_LEFT = 9, K_DIAL_RIGHT };
void core_key(double t, int key, int down);
void core_dial(double t, int there);         /* 1: the goggles have the RC's dial (only while an RC that has one is on) */
int core_dial_wanted(void);        /* 1 while a mode uses the dial: ghostgates.c then keeps it from DJI's UI */
int core_quit(void);               /* 1 once QUIT AR was chosen in the menu: ghostgates.c ends, ghostgates.sh restores DJI */
int core_menu_open(void);          /* 1 while the menu is open: ghostgates.c then keeps the buttons from DJI's UI */
/* clear | drop [m] | place <file> | race | mode <name> [laps, or a choice from the mode's list] | start | abort
   | resetbest; add-ons may know more */
void core_cmd(double t, const char *m);

/* outputs */
void core_frame(double t, uint32_t *px); /* draw one frame (and run passes, laps, the challenges) */
void core_dirty(const int16_t **x0, const int16_t **x1); /* per row, the x range the last frame drew (x0 > x1: none) */
int core_threads(int n);                 /* draw on n threads, 1 to 4 (the caller's is one of them; 1 without this);
                                            returns how many it is */
extern void (*core_rows)(int y0, int y1); /* called when rows y0 to y1 - 1 of a frame are drawn, on the thread that drew
                                            them, several at a time: ghostgates.c copies them to the display there; or NULL */
void core_log(double t, double fps);     /* one status line on stdout */
void core_status(double t);              /* write the spotter status file (if a path is set) */

extern FILE *g_rec;                /* flight recorder, or NULL */
extern double g_rec_t0;            /* recorder times are relative to this */
extern const char *g_status_path;  /* spotter file for the app's map, or NULL */
extern const char *g_results_path; /* finished runs are appended here, or NULL */
extern const char *g_session;      /* run name for the results file (date-time), or NULL */
extern void (*core_beep)(int n);   /* n short chirps; NULL = silent */
/* The goggles' course library (courses/ on the goggles, filled by the app): up to max titles and file paths,
   returns how many. NULL = no library (the menu's COURSE row says so). */
#define CORE_COURSE_NAME 48
#define CORE_COURSE_PATH 200
#define CORE_MAXCOURSES 32
extern int (*core_courses)(char names[][CORE_COURSE_NAME], char paths[][CORE_COURSE_PATH], int max);
extern int (*core_pip)(int set);   /* goggles camera: 0 off, 1 small window, 2 full screen (the drone small), or -1 to ask; returns the state.
                                      NULL = not available (the menu item says so) */
void core_passthrough(double t, const char *why); /* the goggles camera full screen with the drone's video in the window, or
                                                   back (DJI's Real View asked for: the dial pressed twice, two taps on the goggles) */
extern void (*core_write)(const char *path, const char *data, size_t n); /* replaces a file, later, elsewhere; NULL: at once */
extern void (*core_sync_save)(int ms); /* keep the delay picked with VIDEO SYNC in the menu; or NULL */
extern int g_fc_n, g_gim_n;
extern int g_testpat;          /* draw a fixed test card instead of the AR */
