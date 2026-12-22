/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
#include <stdio.h>
#include <string.h>
#include "phrases.h"

/* append with silent truncation (keeps -Wformat-truncation quiet and never overflows) */
void nav_app(char *buf, size_t n, const char *s)
{
    size_t l = strlen(buf);
    while (*s && l + 1 < n)
        buf[l++] = *s++;
    buf[l] = 0;
}

const int NAV_TURN_LADDER[11] = {100, 200, 300, 400, 500, 600, 700, 800, 900, 1320, 2640};
const int NAV_CONTINUE_LADDER[10] = {500, 1320, 2640, 5280, 10560, 15840, 21120, 26400, 31680, 36960};
const int NAV_ARRIVE_LADDER[3] = {100, 200, 300};

static const char *const STATUS_TEXT[] = {
    "Starting route", "Recalculating route", "Calculating route", "Signal lost", "Signal established",
    "Signal reestablished"
};

int nav_clip_get(int kind, int a, int side, int side2, int ft)
{
    int i;
    for (i = 0; i < nav_n_clip_keys; i++) {
        const nav_clip_key_t *k = &nav_clip_keys[i];
        if (k->kind == kind && k->a == a && k->side == side && k->side2 == side2 && k->ft == ft)
            return k->clip;
    }
    return -1;
}

const char *nav_side_name(int side)
{
    return side == NAV_SIDE_LEFT ? "left" : side == NAV_SIDE_RIGHT ? "right" : NULL;
}

static const char *side_py(int side)        /* "%s" % side in Python prints None */
{
    const char *s = nav_side_name(side);
    return s ? s : "None";
}

int nav_street_str(const nav_graph_t *g, int32_t st, char *buf, size_t n)
{
    int id;
    if (st == NAV_NONE)
        return snprintf(buf, n, "None");
    id = st & 0xFFFF;
    if ((uint32_t)id >= g->n_names)
        return snprintf(buf, n, "?");
    if (st & NAV_STREET_RAMP)
        return snprintf(buf, n, "the %.*s ramp", (int)g->name_len[id], g->name_ptr[id]);
    return snprintf(buf, n, "%.*s", (int)g->name_len[id], g->name_ptr[id]);
}

int nav_ft_words(int ft, char *buf, size_t n)
{
    if (ft == 1320)
        return snprintf(buf, n, "a quarter mile");
    if (ft == 2640)
        return snprintf(buf, n, "half a mile");
    if (ft >= 5280) {
        int k = ft / 5280;
        return snprintf(buf, n, "%d mile%s", k, k == 1 ? "" : "s");
    }
    return snprintf(buf, n, "%d feet", ft);
}

int nav_round_ladder_nearest(double dist_m, const int *ladder, int n)
{
    double ft = dist_m / NAV_FT, best = 0;
    int i, bi = 0;
    for (i = 0; i < n; i++) {
        double k = fabs((double)ladder[i] - ft) / (double)ladder[i];
        if (i == 0 || k < best) {
            best = k;
            bi = i;
        }
    }
    return ladder[bi];
}

int nav_round_ladder_floor(double dist_m, const int *ladder, int n)
{
    double ft = dist_m / NAV_FT;
    int i, r = -1;
    for (i = 0; i < n; i++)
        if ((double)ladder[i] <= ft)
            r = ladder[i];
    return r;
}

static int point_in_poly(double x, double y, const nav_poly_t *p)
{
    int inside = 0, i, j = p->nv - 1;
    const double (*v)[2] = nav_poly_verts + p->v0;
    for (i = 0; i < p->nv; i++) {
        double xi = v[i][0], yi = v[i][1], xj = v[j][0], yj = v[j][1];
        if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi)
            inside = !inside;
        j = i;
    }
    return inside;
}

int nav_place_at(double x, double y)
{
    int i, k, best = -1;
    double best_area = 0;
    for (i = 0; i < nav_n_places; i++) {
        const nav_place_t *p = &nav_places[i];
        const double *b = p->bbox;
        int hit = 0;
        if (!(b[0] <= x && x <= b[2] && b[1] <= y && y <= b[3]))
            continue;
        for (k = 0; k < p->npoly && !hit; k++)
            hit = point_in_poly(x, y, &nav_polys[p->poly0 + k]);
        if (hit) {
            double area = (b[2] - b[0]) * (b[3] - b[1]);
            if (best < 0 || area < best_area) {
                best = i;
                best_area = area;
            }
        }
    }
    return best;
}

static void onto(const nav_graph_t *g, const nav_maneuver_t *m, char *buf, size_t n)
{
    char s[96];
    if (m->street_to == NAV_NONE) {
        buf[0] = 0;
        return;
    }
    nav_street_str(g, m->street_to, s, sizeof s);
    snprintf(buf, n, " onto %s", s);
}

void nav_phr_maneuver_core(const nav_graph_t *g, const nav_maneuver_t *m, char *buf, size_t n)
{
    char o[112], s[96];
    switch (m->kind) {
    case MK_TURN:
        onto(g, m, o, sizeof o);
        snprintf(buf, n, "turn %s%s", side_py(m->side), o);
        break;
    case MK_SLIGHT:
        onto(g, m, o, sizeof o);
        snprintf(buf, n, "make a slight %s%s", side_py(m->side), o);
        break;
    case MK_UTURN:
        snprintf(buf, n, "make a U-turn");
        break;
    case MK_EXIT:
        snprintf(buf, n, "take the exit on the %s", side_py(m->side));
        break;
    case MK_MERGE:
        onto(g, m, o, sizeof o);
        snprintf(buf, n, "merge %s%s", m->side != NAV_SIDE_NONE ? side_py(m->side) : "", o);
        break;
    case MK_CONTINUE:
        nav_street_str(g, m->street_to, s, sizeof s);
        snprintf(buf, n, "continue onto %s", s);
        break;
    default:
        snprintf(buf, n, "%s", nav_kind_name(m->kind));
    }
}

/* Clip for maneuver m with an optional distance (ladder step, -1 = none) prefix. */
static int basic_clip(const nav_maneuver_t *m, int ft)
{
    switch (m->kind) {
    case MK_TURN:
        return nav_clip_get(CK_TURN, 0, m->side, NAV_SIDE_NONE, ft);
    case MK_SLIGHT:
        return nav_clip_get(CK_SLIGHT, 0, m->side, NAV_SIDE_NONE, ft);
    case MK_MERGE:
        return m->side != NAV_SIDE_NONE ? nav_clip_get(CK_SLIGHT, 0, m->side, NAV_SIDE_NONE, ft)
                                        : nav_clip_get(CK_CONTINUE, 0, NAV_SIDE_NONE, NAV_SIDE_NONE, -1);
    case MK_EXIT:
        if (ft < 0)
            return nav_clip_get(CK_EXIT, 0, m->side, NAV_SIDE_NONE, -1);
        if (ft == 500)
            return nav_clip_get(CK_EXIT, 0, m->side, NAV_SIDE_NONE, 500);
        return nav_clip_get(CK_SLIGHT, 0, m->side, NAV_SIDE_NONE, ft);
    case MK_UTURN:
        return ft < 0 ? nav_clip_get(CK_UTURN, 0, NAV_SIDE_NONE, NAV_SIDE_NONE, -1) : -1;
    case MK_CONTINUE:
        return ft < 0 ? nav_clip_get(CK_CONTINUE, 0, NAV_SIDE_NONE, NAV_SIDE_NONE, -1) : -1;
    default:
        return -1;
    }
}

int nav_phr_prepare(const nav_graph_t *g, const nav_maneuver_t *m, double dist_m, const nav_maneuver_t *then_m,
                    nav_phrase_t *out)
{
    int ft = nav_round_ladder_nearest(dist_m, NAV_TURN_LADDER, 11);
    char w[32], c[NAV_TEXT_MAX], c2[NAV_TEXT_MAX];
    nav_ft_words(ft, w, sizeof w);
    nav_phr_maneuver_core(g, m, c, sizeof c);
    out->text[0] = 0;
    nav_app(out->text, sizeof out->text, "In ");
    nav_app(out->text, sizeof out->text, w);
    nav_app(out->text, sizeof out->text, ", ");
    nav_app(out->text, sizeof out->text, c);
    if (then_m) {
        nav_phr_maneuver_core(g, then_m, c2, sizeof c2);
        nav_app(out->text, sizeof out->text, ", then ");
        nav_app(out->text, sizeof out->text, c2);
    }
    out->clip = basic_clip(m, ft);
    return ft;
}

static void cap_first(char *s)
{
    if (s[0] >= 'a' && s[0] <= 'z')
        s[0] = (char)(s[0] - 'a' + 'A');
}

void nav_phr_now(const nav_graph_t *g, const nav_maneuver_t *m, const nav_maneuver_t *then_m, nav_phrase_t *out)
{
    char c[NAV_TEXT_MAX], c2[NAV_TEXT_MAX];
    nav_phr_maneuver_core(g, m, c, sizeof c);
    cap_first(c);
    out->clip = basic_clip(m, -1);
    if (then_m) {
        int imm = then_m->kind == MK_TURN || then_m->kind == MK_SLIGHT;
        nav_phr_maneuver_core(g, then_m, c2, sizeof c2);
        out->text[0] = 0;
        nav_app(out->text, sizeof out->text, c);
        nav_app(out->text, sizeof out->text, ", then ");
        nav_app(out->text, sizeof out->text, imm ? "immediately " : "");
        nav_app(out->text, sizeof out->text, c2);
        if ((m->kind == MK_TURN || m->kind == MK_EXIT) && then_m->kind == MK_TURN) {
            int f2 = nav_clip_get(CK_THEN, m->kind, m->side, then_m->side, -1);
            if (f2 >= 0)
                out->clip = f2;
        }
    } else {
        out->text[0] = 0;
        nav_app(out->text, sizeof out->text, c);
    }
}

int nav_phr_cont(const nav_graph_t *g, int32_t street, double dist_m, nav_phrase_t *out)
{
    int ft = nav_round_ladder_nearest(dist_m, NAV_CONTINUE_LADDER, 10);
    char w[32], s[96];
    nav_ft_words(ft, w, sizeof w);
    if (street == NAV_NONE)
        snprintf(s, sizeof s, "this road");
    else
        nav_street_str(g, street, s, sizeof s);
    snprintf(out->text, sizeof out->text, "Continue on %s for %s", s, w);
    out->clip = nav_clip_get(CK_CONTINUE, 0, NAV_SIDE_NONE, NAV_SIDE_NONE, ft);
    return ft;
}

int nav_phr_arrive_in(int side, double dist_m, nav_phrase_t *out)
{
    int ft = nav_round_ladder_floor(dist_m, NAV_ARRIVE_LADDER, 3);
    char w[32];
    if (ft < 0)
        ft = 100;
    nav_ft_words(ft, w, sizeof w);
    if (side != NAV_SIDE_NONE)
        snprintf(out->text, sizeof out->text, "In %s, your destination will be on the %s", w, side_py(side));
    else
        snprintf(out->text, sizeof out->text, "In %s, you will arrive at your destination", w);
    out->clip = nav_clip_get(CK_ARRIVE_IN, 0, side, NAV_SIDE_NONE, ft);
    return ft;
}

void nav_phr_arrived(int place, int side, nav_phrase_t *out)
{
    if (place >= 0 && nav_places[place].clip >= 0) {
        snprintf(out->text, sizeof out->text, "You have arrived at %s", nav_places[place].text);
        out->clip = nav_places[place].clip;
        return;
    }
    if (side != NAV_SIDE_NONE)
        snprintf(out->text, sizeof out->text, "You have arrived at your destination, on the %s", side_py(side));
    else
        snprintf(out->text, sizeof out->text, "You have arrived at your destination");
    out->clip = nav_clip_get(CK_ARRIVED, 0, NAV_SIDE_NONE, NAV_SIDE_NONE, -1);
}

void nav_phr_status(int status, nav_phrase_t *out)
{
    snprintf(out->text, sizeof out->text, "%s", STATUS_TEXT[status]);
    out->clip = nav_clip_get(CK_STATUS, status, NAV_SIDE_NONE, NAV_SIDE_NONE, -1);
}

void nav_maneuver_describe(const nav_graph_t *g, const nav_maneuver_t *m, char *buf, size_t n)
{
    char o[112], s[96];
    onto(g, m, o, sizeof o);
    switch (m->kind) {
    case MK_TURN:
        snprintf(buf, n, "Turn %s%s", side_py(m->side), o);
        break;
    case MK_SLIGHT:
        snprintf(buf, n, "Make a slight %s turn%s", side_py(m->side), o);
        break;
    case MK_UTURN:
        snprintf(buf, n, "Make a U-turn");
        break;
    case MK_EXIT:
        if (m->street_to != NAV_NONE) {
            nav_street_str(g, m->street_to, s, sizeof s);
            snprintf(buf, n, "Take the exit on the %s toward %s", side_py(m->side), s);
        } else
            snprintf(buf, n, "Take the exit on the %s", side_py(m->side));
        break;
    case MK_MERGE:
        snprintf(buf, n, "Merge %s%s", m->side != NAV_SIDE_NONE ? side_py(m->side) : "", o);
        break;
    case MK_CONTINUE:
        nav_street_str(g, m->street_to, s, sizeof s);
        snprintf(buf, n, "Continue onto %s", s);
        break;
    case MK_ARRIVE:
        if (m->side != NAV_SIDE_NONE)
            snprintf(buf, n, "Arrive at destination on the %s", side_py(m->side));
        else
            snprintf(buf, n, "Arrive at destination");
        break;
    default:
        snprintf(buf, n, "%s", nav_kind_name(m->kind));
    }
}
