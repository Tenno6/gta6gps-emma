/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
#include <string.h>
#include "announcer.h"

#define PREP_TIME 20.0
#define PREP_MIN (300 * NAV_FT)
#define PREP_MAX (2640 * NAV_FT)
#define EARLY_TIME 45.0
#define EARLY_MIN_SPEED 15.0
#define NOW_TIME 5.0
#define NOW_MIN 35.0
#define THEN_TIME 8.0
#define THEN_MIN 100.0
#define LEAD 0.5
#define CONT_AFTER0 10.0
#define CONT_AFTER1 250.0
#define CONT_MIN 140.0
#define ARRIVE_TIME 10.0
#define ARRIVED_DIST 10.0
#define STOP_REARM 20.0

const char *nav_call_name(int call)
{
    static const char *const n[] = {"status", "continue", "early", "prepare", "now", "approach", "arrived"};
    return call >= 0 && call <= CALL_ARRIVED ? n[call] : "?";
}

void nav_announcer_reset(nav_announcer_t *a, const nav_graph_t *g, const nav_route_t *r, const nav_maneuver_t *ms,
                         int nms, int place, uint8_t *done)
{
    a->g = g; a->route = r; a->ms = ms; a->nms = nms; a->place = place;
    a->done = done;
    memset(done, 0, (size_t)nms);
    a->arrived = 0; a->started = 0;
    a->stopped = 0; a->stopped_since = 0;
    a->rearm = -1;
}

static double ladder_m(int ft) { return ft * NAV_FT; }

static double prep_dist(double v) { return py_min(py_max(v * PREP_TIME, PREP_MIN), PREP_MAX); }

static int next_index(const nav_announcer_t *a, double s)
{
    int i;
    for (i = 0; i < a->nms; i++)
        if (a->ms[i].s > s + 2.0 || a->ms[i].kind == MK_ARRIVE)
            return i;
    return a->nms - 1;
}

static const nav_maneuver_t *then_of(const nav_announcer_t *a, int i, double v)
{
    if (i + 1 < a->nms) {
        const nav_maneuver_t *m = &a->ms[i], *m2 = &a->ms[i + 1];
        if (m2->kind != MK_ARRIVE && m2->kind != MK_CONTINUE && m->kind != MK_CONTINUE
            && m2->s - m->s <= py_max(v * THEN_TIME, THEN_MIN))
            return m2;
    }
    return NULL;
}

static void callout(nav_callout_t *c, double now, int call, int mid, double d, double v, int ft, int prio)
{
    c->t = now; c->call = call; c->mid = mid; c->dist_m = d; c->speed = v; c->spoken_ft = ft;
    c->priority = prio;
}

/* 'Continue onto X' - with 'for N' when the next maneuver is far (uses a continue-for clip). */
static void continue_onto(nav_announcer_t *a, int i, const nav_maneuver_t *m, nav_phrase_t *ph)
{
    const nav_maneuver_t *nxt = i + 1 < a->nms ? &a->ms[i + 1] : NULL;
    if (nxt && nxt->s - m->s >= 400) {
        char st[96], w[32];
        int ft = nav_phr_cont(a->g, m->street_to, nxt->s - m->s, ph);
        nav_street_str(a->g, m->street_to, st, sizeof st);
        nav_ft_words(ft, w, sizeof w);
        ph->text[0] = 0;
        nav_app(ph->text, sizeof ph->text, "Continue onto ");
        nav_app(ph->text, sizeof ph->text, st);
        nav_app(ph->text, sizeof ph->text, " for ");
        nav_app(ph->text, sizeof ph->text, w);
        a->done[nxt->id] |= DONE_CONTINUE;
        return;
    }
    nav_phr_now(a->g, m, NULL, ph);
}

int nav_announcer_update(nav_announcer_t *a, double now, double s, double v, int start_status, nav_callout_t *out)
{
    int n = 0, i;
    double raw_v = v, lead, d, prev_s, d_now;
    const nav_maneuver_t *m, *then_m;
    if (a->arrived)
        return 0;
    if (v < 1.0) {
        if (!a->stopped) {
            a->stopped = 1;
            a->stopped_since = now;
        }
    } else
        a->stopped = 0;
    v = py_max(v, 1.0);
    lead = v * LEAD;
    if (!a->started) {
        a->started = 1;
        if (start_status >= 0) {
            callout(&out[n], now, CALL_STATUS, -1, 0, v, -1, 2);
            nav_phr_status(start_status, &out[n].phrase);
            n++;
        }
    }
    i = next_index(a, s);
    m = &a->ms[i];
    d = m->s - s;
    prev_s = i > 0 ? a->ms[i - 1].s : 0.0;
    d_now = py_max(v * NOW_TIME, NOW_MIN);

    /* ---- arrival ---- */
    if (m->kind == MK_ARRIVE) {
        int appr;
        if (d <= py_max(ARRIVED_DIST, v * 1.0) || s >= a->route->length - 3) {
            a->arrived = 1;
            callout(&out[n], now, CALL_ARRIVED, m->id, d, v, -1, 3);
            nav_phr_arrived(a->place, m->side, &out[n].phrase);
            return n + 1;
        }
        appr = nav_round_ladder_floor(py_min(py_max(v * ARRIVE_TIME, 100 * NAV_FT), 300 * NAV_FT),
                                      NAV_ARRIVE_LADDER, 3);
        if (appr < 0)
            appr = 100;
        if (appr < 100)
            appr = 100;
        if (!(a->done[m->id] & DONE_APPROACH) && d <= ladder_m(appr) + lead && d > 20) {
            int ft;
            a->done[m->id] |= DONE_APPROACH;
            callout(&out[n], now, CALL_APPROACH, m->id, d, v, -1, 2);
            ft = nav_phr_arrive_in(m->side, d, &out[n].phrase);
            out[n].spoken_ft = ft;
            return n + 1;
        }
    }
    /* ---- after-turn "continue for N" ---- */
    if (!(a->done[m->id] & DONE_CONTINUE) && CONT_AFTER0 <= s - prev_s && s - prev_s <= CONT_AFTER1) {
        double prep = prep_dist(v);
        if (d >= CONT_MIN && d - prep > v * 8) {
            int32_t street;
            int ft;
            a->done[m->id] |= DONE_CONTINUE | DONE_EARLY;
            street = i > 0 ? a->ms[i - 1].street_to : m->street_from;
            callout(&out[n], now, CALL_CONTINUE, m->id, d, v, -1, 1);
            ft = nav_phr_cont(a->g, street != NAV_NONE ? street : m->street_from, d, &out[n].phrase);
            out[n].spoken_ft = ft;
            return n + 1;
        }
    }
    if (m->kind == MK_ARRIVE)
        return n;
    then_m = then_of(a, i, v);
    /* ---- now ---- */
    if (d <= d_now + lead) {
        if (a->stopped && now - a->stopped_since > STOP_REARM && (a->done[m->id] & DONE_NOW))
            a->rearm = m->id;
        if (a->rearm == m->id && raw_v > 2.5) {
            a->rearm = -1;
            a->done[m->id] &= (uint8_t)~DONE_NOW;
        }
        if (!(a->done[m->id] & DONE_NOW) && a->rearm != m->id) {
            a->done[m->id] |= DONE_NOW | DONE_PREPARE | DONE_EARLY | DONE_CONTINUE;
            callout(&out[n], now, CALL_NOW, m->id, d, v, -1, 2);
            if (m->kind == MK_CONTINUE)
                continue_onto(a, i, m, &out[n].phrase);
            else {
                nav_phr_now(a->g, m, then_m, &out[n].phrase);
                if (then_m)
                    a->done[then_m->id] |= DONE_PREPARE | DONE_EARLY | DONE_CONTINUE;
            }
            n++;
        }
        return n;
    }
    if (m->kind == MK_CONTINUE)
        return n;
    /* ---- prepare / early ---- */
    {
        int prep_ft = nav_round_ladder_floor(prep_dist(v), NAV_TURN_LADDER, 11);
        int early_ft = -1;
        if (v >= EARLY_MIN_SPEED) {
            early_ft = nav_round_ladder_floor(py_min(v * EARLY_TIME, PREP_MAX), NAV_TURN_LADDER, 11);
            if (early_ft <= 0 || early_ft < 2 * prep_ft)
                early_ft = -1;
        }
        if (early_ft > 0 && !(a->done[m->id] & DONE_EARLY) && s - prev_s >= CONT_AFTER0
            && ladder_m(prep_ft) + v * 6 < d && d <= ladder_m(early_ft) + lead) {
            int ft;
            a->done[m->id] |= DONE_EARLY;
            callout(&out[n], now, CALL_EARLY, m->id, d, v, -1, 1);
            ft = nav_phr_prepare(a->g, m, d, NULL, &out[n].phrase);
            out[n].spoken_ft = ft;
            return n + 1;
        }
        if (!(a->done[m->id] & DONE_PREPARE) && d <= ladder_m(prep_ft) + lead) {
            a->done[m->id] |= DONE_PREPARE | DONE_EARLY;
            if (d - d_now > v * 4 && d >= 100 * NAV_FT - lead) {
                int ft;
                callout(&out[n], now, CALL_PREPARE, m->id, d, v, -1, 1);
                ft = nav_phr_prepare(a->g, m, d + lead, then_m, &out[n].phrase);
                out[n].spoken_ft = ft;
                n++;
            }
        }
    }
    return n;
}
