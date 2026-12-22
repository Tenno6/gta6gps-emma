/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
#include "matcher.h"

#define M_RADIUS 40.0
#define HEAD_W 0.25
#define Z_FREE 3.0
#define Z_W 4.0
#define ILLEGAL_PEN 12.0
#define MINOR_PEN 3.0
#define KEEP_MARGIN 4.0
#define SWITCH_COUNT 2

void nav_matcher_init(nav_matcher_t *m, const nav_graph_t *g)
{
    m->g = g;
    m->cur.valid = 0;
    m->pending = -1;
    m->pending_n = 0;
}

nav_match_t nav_matcher_score(const nav_graph_t *g, uint32_t e, double x, double y, double z, double heading)
{
    nav_match_t r;
    double t, d = nav_project(g, e, x, y, &t), s;
    s = d + HEAD_W * fabs(nav_angdiff(nav_edge_bearing(g, e), heading));
    if (!nav_isnan(z))
        s += Z_W * py_max(0.0, fabs(nav_edge_z(g, e, t) - z) - Z_FREE);
    if (!(g->edges[e].flags & EF_LEGAL))
        s += ILLEGAL_PEN;
    if (nav_is_minor(g, ETO(g, e)))
        s += MINOR_PEN;
    r.valid = 1; r.edge = e; r.t = t; r.dist = d; r.score = s;
    return r;
}

static int connected(const nav_graph_t *g, uint32_t e1, uint32_t e2)
{
    return ETO(g, e1) == EFROM(g, e2) || EFROM(g, e1) == ETO(g, e2) || EFROM(g, e1) == EFROM(g, e2)
        || ETO(g, e1) == ETO(g, e2);
}

nav_match_t nav_matcher_update(nav_matcher_t *m, double x, double y, double z, double heading)
{
    const nav_graph_t *g = m->g;
    nav_near_it it;
    uint32_t e;
    nav_match_t best, cur;
    best.valid = 0;
    /* candidates() sorted by score (stable) -> cands[0] == first strict minimum in grid order */
    nav_near_begin(&it, g, x, y, M_RADIUS);
    while (nav_near_next(&it, &e)) {
        nav_match_t c = nav_matcher_score(g, e, x, y, z, heading);
        if (c.dist <= M_RADIUS && (!best.valid || c.score < best.score))
            best = c;
    }
    if (!best.valid) {
        m->cur.valid = 0;
        return best;
    }
    if (m->cur.valid) {
        cur = nav_matcher_score(g, m->cur.edge, x, y, z, heading);
        if (cur.dist <= M_RADIUS && cur.score <= best.score + KEEP_MARGIN) {
            m->cur = cur;
            m->pending = -1;
            m->pending_n = 0;
            return cur;
        }
        if (!connected(g, m->cur.edge, best.edge)) {
            if (m->pending == (int32_t)best.edge)
                m->pending_n++;
            else {
                m->pending = (int32_t)best.edge;
                m->pending_n = 1;
            }
            if (m->pending_n < SWITCH_COUNT && cur.dist <= M_RADIUS) {
                m->cur = cur;
                return cur;
            }
        }
    }
    m->cur = best;
    m->pending = -1;
    m->pending_n = 0;
    return best;
}

int nav_matcher_street(const nav_matcher_t *m)
{
    int s;
    if (!m->cur.valid)
        return NAV_NONE;
    s = nav_street(m->g, ETO(m->g, m->cur.edge));
    return s != NAV_NONE ? s : nav_street(m->g, EFROM(m->g, m->cur.edge));
}
