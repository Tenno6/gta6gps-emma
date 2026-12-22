/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* Announcement scheduler: when to say what (navproto/announcer.py). */
#ifndef ANNOUNCER_H
#define ANNOUNCER_H
#include "phrases.h"

enum { CALL_STATUS = 0, CALL_CONTINUE, CALL_EARLY, CALL_PREPARE, CALL_NOW, CALL_APPROACH, CALL_ARRIVED };

/* bits of calls already made per maneuver */
#define DONE_NOW 1u
#define DONE_PREPARE 2u
#define DONE_EARLY 4u
#define DONE_CONTINUE 8u
#define DONE_APPROACH 16u

typedef struct {
    double t;               /* time the callout was decided */
    int call;               /* CALL_* */
    int mid;                /* maneuver id, -1 for status */
    nav_phrase_t phrase;
    double dist_m, speed;
    int spoken_ft;          /* -1 = none */
    int priority;
} nav_callout_t;

typedef struct {
    const nav_graph_t *g;
    const nav_route_t *route;
    const nav_maneuver_t *ms;
    int nms;
    int place;
    uint8_t *done;          /* per maneuver, capacity = route cap */
    int arrived, started;
    int stopped;            /* stopped_since valid */
    double stopped_since;
    int rearm;              /* maneuver id whose "now" repeats on moving off, -1 = none */
} nav_announcer_t;

const char *nav_call_name(int call);
/* done must hold nms bytes; it is cleared here. */
void nav_announcer_reset(nav_announcer_t *a, const nav_graph_t *g, const nav_route_t *r, const nav_maneuver_t *ms,
                         int nms, int place, uint8_t *done);
/* start_status: ST_* or -1. Writes up to 2 callouts, returns the count. */
int nav_announcer_update(nav_announcer_t *a, double now, double s, double v, int start_status, nav_callout_t *out);

#endif
