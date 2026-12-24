/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
#include <string.h>
#include "navcore.h"

#define OFF_DIST 25.0
#define OFF_TIME 3.0
#define WRONG_WAY_DEG 120.0
#define RECALC_QUIET 10.0
#define SPEED_WINDOW 1.5

const char *nav_strerror(int err)
{
    switch (err) {
    case NAV_ERR_NOMEM: return "out of memory";
    case NAV_ERR_NOSNAP: return "no road within 250 m of the destination";
    case NAV_ERR_NOROUTE: return "no route found";
    case NAV_ERR_TOOLONG: return "route longer than the route buffer";
    default: return nav_graph_error(err);
    }
}

int nav_init(nav_t *nav, const void *graph_buf, size_t graph_size, const nav_config_t *cfg)
{
    int err, cap = cfg && cfg->route_cap > 0 ? cfg->route_cap : NAV_DEFAULT_ROUTE_CAP;
    memset(nav, 0, sizeof *nav);
    err = nav_graph_init(&nav->g, graph_buf, graph_size);
    if (err)
        return err;
    nav->alloc_bytes = nav->g.alloc_bytes;
    nav_matcher_init(&nav->matcher, &nav->g);
    if ((err = nav_router_init(&nav->router, &nav->g, cap)) != 0)
        goto fail;
    nav->alloc_bytes += nav->router.alloc_bytes;
    if ((err = nav_route_alloc(&nav->route, cap, &nav->alloc_bytes)) != 0)
        goto fail;
    if ((err = nav_mwork_init(&nav->mwork, cap)) != 0)
        goto fail;
    nav->alloc_bytes += nav->mwork.alloc_bytes;
    nav->ms = (nav_maneuver_t *)NAV_MALLOC((size_t)cap * sizeof(nav_maneuver_t));
    nav->done = (uint8_t *)NAV_MALLOC((size_t)cap);
    nav->alloc_bytes += (size_t)cap * (sizeof(nav_maneuver_t) + 1);
    if (!nav->ms || !nav->done) {
        err = NAV_ERR_NOMEM;
        goto fail;
    }
    nav->street = NAV_NONE;
    nav->last_recalc = -1e9;
    nav->ann_start = -1;
    nav_speaker_reset(&nav->sink);
    return 0;
fail:
    nav_free(nav);
    return err;
}

void nav_free(nav_t *nav)
{
    nav_graph_free(&nav->g);
    nav_router_free(&nav->router);
    nav_route_free(&nav->route);
    nav_mwork_free(&nav->mwork);
    if (nav->ms) NAV_FREE(nav->ms);
    if (nav->done) NAV_FREE(nav->done);
    nav->ms = NULL;
    nav->done = NULL;
}

void nav_set_destination(nav_t *nav, double x, double y)
{
    nav->dest.x = x;
    nav->dest.y = y;
    nav->dest.place = nav->places ? biz_place_at(nav->places, x, y) : -1;
    nav->have_dest = 1;
    nav->have_route = 0;
    nav->done_flag = 0;
    nav->s = 0.0;
    nav->has_off = 0;
    nav->last_recalc = -1e9;
    nav->reroutes = 0;
    nav_speaker_reset(&nav->sink);
}

int nav_done(const nav_t *nav) { return nav->done_flag; }

static double speed_update(nav_t *nav, double now, double x, double y)
{
    int last;
    double t0, x0, y0, dt;
    if (nav->hist_n > 0) {
        last = (nav->hist_head + nav->hist_n - 1) % NAV_SPEED_HIST;
        if (now < nav->hist_t[last])
            nav->hist_n = 0;                 /* clock went backwards: start a new window */
    }
    if (nav->hist_n == NAV_SPEED_HIST) {     /* full (never at 4 Hz with a 1.5 s window) */
        nav->hist_head = (nav->hist_head + 1) % NAV_SPEED_HIST;
        nav->hist_n--;
    }
    last = (nav->hist_head + nav->hist_n) % NAV_SPEED_HIST;
    nav->hist_t[last] = now; nav->hist_x[last] = x; nav->hist_y[last] = y;
    nav->hist_n++;
    while (nav->hist_n > 2 && now - nav->hist_t[(nav->hist_head + 1) % NAV_SPEED_HIST] >= SPEED_WINDOW) {
        nav->hist_head = (nav->hist_head + 1) % NAV_SPEED_HIST;
        nav->hist_n--;
    }
    t0 = nav->hist_t[nav->hist_head];
    x0 = nav->hist_x[nav->hist_head];
    y0 = nav->hist_y[nav->hist_head];
    dt = now - t0;
    if (dt >= 0.4)
        nav->speed = py_hypot(x - x0, y - y0) / dt;
    return nav->speed;
}

static int plan(nav_t *nav, const nav_match_t *m, int start_status)
{
    int err = nav_router_route(&nav->router, m->edge, m->t, &nav->dest, &nav->route);
    if (err)
        return err;
    nav->nms = nav_build_maneuvers(&nav->g, &nav->route, &nav->mwork, nav->ms);
    nav_announcer_reset(&nav->ann, &nav->g, &nav->route, nav->ms, nav->nms, nav->dest.place, nav->done);
    nav->ann_start = start_status;
    nav->s = 0.0;
    nav->has_off = 0;
    nav->have_route = 1;
    return 0;
}

static nav_event_t *push_ev(nav_t *nav, int type, double t)
{
    nav_event_t *e;
    if (nav->nev >= NAV_MAX_EVENTS)          /* cannot happen: <= 1 + 1 + 2 per tick */
        return NULL;
    e = &nav->ev[nav->nev++];
    e->type = type;
    e->t = t;
    e->reroute = 0;
    e->off = 0;
    e->wrong_way = 0;
    return e;
}

int nav_tick(nav_t *nav, double now, double x, double y, double z, double heading, int in_vehicle,
             const nav_event_t **events)
{
    double v, s, off, hd;
    int wrong_way, err, i, nc;
    nav_speak_t sp;
    nav_callout_t cs[2];
    nav_match_t m;

    nav->nev = 0;
    *events = nav->ev;
    v = speed_update(nav, now, x, y);
    m = nav_matcher_update(&nav->matcher, x, y, z, heading);
    nav->match = m;
    nav->street = nav_matcher_street(&nav->matcher);
    if (nav_speaker_tick(&nav->sink, now, &sp)) {
        nav_event_t *e = push_ev(nav, EV_SPEAK, now);
        if (e) e->speak = sp;
    }
    if (nav->done_flag || !nav->have_dest)
        return nav->nev;
    if (!nav->have_route) {
        if (!m.valid || !in_vehicle)
            return nav->nev;
        if ((err = plan(nav, &m, ST_STARTING)) != 0) {
            nav->last_error = err;
            nav->done_flag = 1;
            return err;
        }
        push_ev(nav, EV_ROUTE, now);
    }
    nav_route_locate(&nav->route, x, y, heading, nav->s, &s, &off, &hd);
    wrong_way = hd > WRONG_WAY_DEG && v > 3.0;
    if (off > OFF_DIST || wrong_way) {
        if (!nav->has_off) {
            nav->has_off = 1;
            nav->off_since = now;
        }
        if (now - nav->off_since > OFF_TIME && m.valid && in_vehicle) {
            int quiet = now - nav->last_recalc < RECALC_QUIET;
            nav_event_t *e;
            nav->last_recalc = now;
            nav->reroutes++;
            if ((err = plan(nav, &m, quiet ? -1 : ST_RECALCULATING)) != 0) {
                nav->last_error = err;
                nav->done_flag = 1;
                return err;
            }
            e = push_ev(nav, EV_ROUTE, now);
            if (e) {
                e->reroute = 1;
                e->off = off;
                e->wrong_way = wrong_way;
            }
            /* python re-locates here but discards the result (self.s stays 0 after plan) */
        } else
            return nav->nev;             /* hold announcements while (possibly) off route */
    } else {
        nav->has_off = 0;
        nav->s = s < nav->s ? py_max(nav->s - 5.0, s) : s;
    }
    if (!in_vehicle)
        return nav->nev;
    nc = nav_announcer_update(&nav->ann, now, nav->s, v, nav->ann_start, cs);
    for (i = 0; i < nc; i++)
        if (nav_speaker_say(&nav->sink, &cs[i], now, &sp)) {
            nav_event_t *e = push_ev(nav, EV_SPEAK, now);
            if (e) e->speak = sp;
        }
    nav->ann_start = -1;
    if (nav->ann.arrived)
        nav->done_flag = 1;
    return nav->nev;
}
