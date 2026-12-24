/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* navcore public API: the per-tick navigator (navproto/navigator.py) over the core modules.
 *
 *   nav_t *nav = ...;                       // caller-owned storage (sizeof(nav_t))
 *   nav_init(nav, graph_buf, graph_size, NULL);         // all allocation happens here
 *   nav_set_destination(nav, x, y);
 *   every ~250 ms:  n = nav_tick(nav, t, x, y, z, heading_deg, in_vehicle, &ev);
 *                   for each ev[i]: EV_SPEAK -> play nav_clips[ev[i].speak.c.phrase.clip].file
 *                                   EV_ROUTE -> (re)planned route, see nav->route / nav->ms
 *   nav_free(nav);
 *
 * Frame: world metres, x east, y north, z up; heading in degrees, 0 = east, 90 = north
 * (atan2(fwd_y, fwd_x)); t in seconds on any monotonic clock.
 */
#ifndef NAVCORE_H
#define NAVCORE_H
#include "matcher.h"
#include "router.h"
#include "maneuvers.h"
#include "phrases.h"
#include "announcer.h"
#include "speaker.h"
#include "business.h"

#define NAV_DEFAULT_ROUTE_CAP 4096    /* max route points; the longest route on the map is ~430 */
#define NAV_SPEED_HIST 64
#define NAV_MAX_EVENTS 8

enum { EV_SPEAK = 1, EV_ROUTE };

typedef struct {
    int type;               /* EV_* */
    double t;
    nav_speak_t speak;      /* EV_SPEAK: what = SPK_PLAY / SPK_LOG_ONLY / SPK_DROPPED */
    int reroute;            /* EV_ROUTE: 0 = first route, 1 = off-route reroute */
    double off;             /* EV_ROUTE reroute: distance from the old route (m) */
    int wrong_way;
} nav_event_t;

typedef struct {
    int route_cap;          /* 0 = NAV_DEFAULT_ROUTE_CAP */
} nav_config_t;

typedef struct {
    nav_graph_t g;
    nav_matcher_t matcher;
    nav_router_t router;
    nav_route_t route;
    nav_mwork_t mwork;
    nav_maneuver_t *ms;
    int nms;
    uint8_t *done;
    nav_announcer_t ann;
    nav_speaker_t sink;
    nav_dest_t dest;
    const biz_table_t *places;  /* the outlines, NULL = arrivals never name a place */
    int have_dest, have_route, done_flag;
    int ann_start;          /* ST_* or -1 */
    double s;
    int has_off;
    double off_since, last_recalc;
    int reroutes;
    double speed;
    int street;             /* street id under the player, NAV_NONE */
    nav_match_t match;
    double hist_t[NAV_SPEED_HIST], hist_x[NAV_SPEED_HIST], hist_y[NAV_SPEED_HIST];
    int hist_head, hist_n;
    nav_event_t ev[NAV_MAX_EVENTS];
    int nev;
    int last_error;
    size_t alloc_bytes;
} nav_t;

/* graph_buf: the navgraph.bin image (4-byte aligned, must outlive nav). Returns 0 or < 0. */
int nav_init(nav_t *nav, const void *graph_buf, size_t graph_size, const nav_config_t *cfg);
void nav_free(nav_t *nav);
/* New destination (world x, y); the route is planned on the next tick in a vehicle. */
void nav_set_destination(nav_t *nav, double x, double y);
/* One position sample. z = NAV_UNKNOWN (NaN) if unknown. Returns the number of events (>= 0) or < 0 on a routing
 * error (NAV_ERR_*; navigation stops). *events points into nav and is valid until the next call. */
int nav_tick(nav_t *nav, double t, double x, double y, double z, double heading, int in_vehicle,
             const nav_event_t **events);
int nav_done(const nav_t *nav);              /* arrived */
const char *nav_strerror(int err);

#endif
