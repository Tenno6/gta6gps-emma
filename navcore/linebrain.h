/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* linebrain.h -- SPEC-9 section 3: the API the host (census/stage9) and the brain are built against. */
#ifndef LINEBRAIN_H
#define LINEBRAIN_H
#include <stddef.h>
#include <stdint.h>

typedef struct { double t, wall, x, y, z, fwd_x, fwd_y; int ped_ok, in_vehicle; int wp_status;      /* 0 ok, 1 none, 2 refused */
                 int has_wp; double wp_x, wp_y; } lb_row;
typedef struct { const char *why;             /* NULL = a reading is present, else the refusal reason (nav8 wording) */
                 int have_flag, have_n; uint32_t flag, n;
                 const float *pts; int npts;   /* npts x {x,y,z,w} */
                 float togo, off, gap, dest[4], snap[3]; } lb_reading;
typedef struct { uint32_t seq; const char *kind; int mid; int nclip; const char *clip[3]; /* ids as in calls.jsonl */
                 double dur; char text[256]; } lb_say;
typedef void (*lb_log_fn)(void *u, const char *file, const char *json_line);   /* "calls","lines","log" */
typedef struct lb lb_t;
enum { LB_NOT_HELD = 0, LB_SPEAK = 1, LB_PAUSED = 2, LB_CLAIMED = 3 };   /* mode of a tick */

lb_t *lb_new(const void *graph, size_t graph_len, lb_log_fn log, void *u);     /* the only place that allocates */
int  lb_tick(lb_t *, const lb_row *, const lb_reading *, int mode, lb_say *out);   /* 1 = say this now */
int  lb_replay(lb_t *, double now, lb_say *out);    /* a menu cut the last say: re-checked, 1 = say this instead, 0 = no longer valid */
void lb_busy(lb_t *, double until);                 /* the last say really ends at `until` */
int  lb_business(lb_t *, const void *table, size_t len);    /* businesses.bin for the arrival lines, kept by the caller; 0 = taken, -1 = not one */
void lb_reset(lb_t *);                              /* new game launch: as after lb_new, nothing allocated; seq goes on counting */
int  lb_has_line(const lb_t *);                     /* there is something to say: a line to a waypoint not yet reached, or a call in the queue */
int  lb_quiet(const lb_t *);                        /* arrived and said so, the same waypoint still set, the car within 660 ft of it: the game's lines stay held, nothing is said */
int  lb_finished(const lb_t *);                     /* destination cleared or arrived, nothing playing or waiting */
double lb_noline_s(const lb_t *);                   /* seconds in a vehicle without an accepted line */

#endif
