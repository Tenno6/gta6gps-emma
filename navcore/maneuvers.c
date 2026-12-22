/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
#include <string.h>
#include "maneuvers.h"

#define W 20.0
#define NAME_LOOK 150.0
#define MERGE_DIST 30.0
#define SAME_STREET_DIST 60.0
#define ARRIVE_SWALLOW 15.0
#define A_STRAIGHT 20.0
#define A_SLIGHT 45.0
#define MIN_RUN 45.0
#define HW_MIN_RUN 40.0
#define RAMP_MAX 1500.0
#define FAKE_JUNCTION 0x2000u
#define FORK_NEAR 25.0

const char *nav_kind_name(int kind)
{
    switch (kind) {
    case MK_STRAIGHT: return "straight";
    case MK_DEPART: return "depart";
    case MK_TURN: return "turn";
    case MK_SLIGHT: return "slight";
    case MK_UTURN: return "uturn";
    case MK_EXIT: return "exit";
    case MK_MERGE: return "merge";
    case MK_CONTINUE: return "continue";
    case MK_ARRIVE: return "arrive";
    default: return "None";
    }
}

int nav_mwork_init(nav_mwork_t *w, int cap)
{
    size_t c = (size_t)cap;
    memset(w, 0, sizeof *w);
    w->cap = cap;
    w->names = (int32_t *)NAV_MALLOC(c * 4);
    w->run_name = (int32_t *)NAV_MALLOC(c * 4);
    w->run_i0 = (int32_t *)NAV_MALLOC(c * 4);
    w->run_i1 = (int32_t *)NAV_MALLOC(c * 4);
    w->hw = (uint8_t *)NAV_MALLOC(c);
    w->ramp = (uint8_t *)NAV_MALLOC(c);
    w->seglen = (double *)NAV_MALLOC(c * sizeof(double));
    w->cl = (nav_mcl_t *)NAV_MALLOC(c * sizeof(nav_mcl_t));
    w->alloc_bytes = c * (16 + 2 + sizeof(double) + sizeof(nav_mcl_t));
    if (!w->cl || !w->names || !w->run_name || !w->run_i0 || !w->run_i1 || !w->hw || !w->ramp || !w->seglen) {
        nav_mwork_free(w);
        return NAV_ERR_NOMEM;
    }
    return 0;
}

void nav_mwork_free(nav_mwork_t *w)
{
    if (w->cl) NAV_FREE(w->cl);
    if (w->names) NAV_FREE(w->names);
    if (w->run_name) NAV_FREE(w->run_name);
    if (w->run_i0) NAV_FREE(w->run_i0);
    if (w->run_i1) NAV_FREE(w->run_i1);
    if (w->hw) NAV_FREE(w->hw);
    if (w->ramp) NAV_FREE(w->ramp);
    if (w->seglen) NAV_FREE(w->seglen);
    memset(w, 0, sizeof *w);
}

static int street_or(const nav_graph_t *g, uint32_t a, uint32_t b)
{
    int s = nav_street(g, a);
    return s != NAV_NONE ? s : nav_street(g, b);
}

/* 1. raw street name per route point */
static void node_names(const nav_graph_t *g, const nav_route_t *r, int32_t *names)
{
    int i, nseg = r->n - 1;
    for (i = 0; i < r->n; i++) {
        if (r->node[i] >= 0)
            names[i] = nav_street(g, (uint32_t)r->node[i]);
        else {
            uint32_t e = r->seg_edge[i < nseg - 1 ? i : nseg - 1];
            names[i] = street_or(g, ETO(g, e), EFROM(g, e));
        }
    }
}

static void smooth_names(const nav_route_t *r, nav_mwork_t *w)
{
    int32_t *names = w->names;
    int pass, i, k, nr;
    for (pass = 0; pass < 3; pass++) {
        int changed = 0;
        nr = 0;
        for (i = 0; i < r->n; i++) {
            if (names[i] == NAV_NONE)
                continue;
            if (nr && w->run_name[nr - 1] == names[i])
                w->run_i1[nr - 1] = i;
            else {
                w->run_name[nr] = names[i];
                w->run_i0[nr] = i;
                w->run_i1[nr] = i;
                nr++;
            }
        }
        for (k = 0; k < nr; k++) {
            double span;
            int32_t nm = w->run_name[k];
            if (k == nr - 1 || k == 0)
                continue;
            span = r->cum[w->run_i0[k + 1]] - r->cum[w->run_i1[k - 1]];
            if (span < MIN_RUN + 2 * W || (w->run_name[k - 1] == w->run_name[k + 1]
                                           && r->cum[w->run_i1[k]] - r->cum[w->run_i0[k]] < 2 * MIN_RUN)) {
                int j;
                for (j = w->run_i0[k]; j <= w->run_i1[k]; j++)
                    if (names[j] == nm)
                        names[j] = NAV_NONE;
                changed = 1;
            }
        }
        if (!changed)
            break;
    }
}

static int32_t name_back(const nav_route_t *r, const int32_t *names, int i)
{
    int j = i;
    while (j >= 0 && r->cum[i] - r->cum[j] <= NAME_LOOK) {
        if (names[j] != NAV_NONE && j != i)
            return names[j];
        j--;
    }
    return NAV_NONE;
}

static int32_t name_ahead(const nav_route_t *r, const int32_t *names, int i)
{
    int j = i + 1;
    while (j < r->n && r->cum[j] - r->cum[i] <= NAME_LOOK) {
        if (names[j] != NAV_NONE)
            return names[j];
        j++;
    }
    return NAV_NONE;
}

/* CPython 3.12 sum() over floats (Neumaier compensated) */
static double py_sum(const double *v, int n)
{
    double f = 0.0, c = 0.0;
    int i;
    for (i = 0; i < n; i++) {
        double x = v[i], t = f + x;
        if (fabs(f) >= fabs(x))
            c += (f - t) + x;
        else
            c += (x - t) + f;
        f = t;
    }
    if (c != 0.0 && nav_isfinite(c))
        f += c;
    return f;
}

static void segment_roads(const nav_graph_t *g, const nav_route_t *r, nav_mwork_t *w)
{
    int nseg = r->n - 1, k, pass, q, step;
    const int32_t *names = w->names;
    for (k = 0; k < nseg; k++) {
        w->hw[k] = (uint8_t)nav_is_highway(g, ETO(g, r->seg_edge[k]));
        w->seglen[k] = r->cum[k + 1] - r->cum[k];
    }
    for (pass = 0; pass < 2; pass++) {
        k = 0;
        while (k < nseg) {
            int j = k;
            while (j < nseg && w->hw[j] == w->hw[k])
                j++;
            if (0 < k && j < nseg && py_sum(w->seglen + k, j - k) < HW_MIN_RUN)
                for (q = k; q < j; q++)
                    w->hw[q] = (uint8_t)!w->hw[q];
            k = j;
        }
    }
    for (k = 0; k < nseg; k++)
        w->ramp[k] = 0;
    for (k = 0; k < nseg; k++) {
        int32_t hname;
        if (!w->hw[k])
            continue;
        hname = names[k + 1];
        for (step = 1; step >= -1; step -= 2) {
            double dist = 0.0;
            q = k + step;
            while (0 <= q && q < nseg && !w->hw[q] && dist < RAMP_MAX) {
                uint32_t n = ETO(g, r->seg_edge[q]);
                int32_t nm = names[q + 1] != NAV_NONE ? names[q + 1] : nav_street(g, n);
                if ((hname != NAV_NONE && nm == hname) || (g->nodes[n].flags & (NF_HWY_SLIP | NF_HWY_EXIT))
                    || nm == NAV_NONE) {
                    w->ramp[q] = 1;
                    dist += w->seglen[q];
                    q += step;
                } else
                    break;
            }
        }
    }
}

static int32_t after_ramp_name(const nav_route_t *r, const int32_t *names, int i, int32_t hname)
{
    int j = i + 1;
    while (j < r->n && r->cum[j] - r->cum[i] <= RAMP_MAX + NAME_LOOK) {
        if (names[j] != NAV_NONE && names[j] != hname)
            return names[j];
        j++;
    }
    return NAV_NONE;
}

static int classify(double a, int *side)
{
    double aa = fabs(a);
    *side = a > 0 ? NAV_SIDE_LEFT : NAV_SIDE_RIGHT;
    if (aa >= A_SLIGHT)
        return MK_TURN;
    if (aa >= A_STRAIGHT)
        return MK_SLIGHT;
    *side = NAV_SIDE_NONE;
    return MK_STRAIGHT;
}

/* Bearings (relative to a_in) of the other drivable branches at route node i; returns count and
 * (via callback-free loops below) the two derived predicates. */
static int straightest(const nav_graph_t *g, const nav_route_t *r, int i, double a_in, double a)
{
    uint32_t n = (uint32_t)r->node[i], e;
    int32_t prev = i > 0 ? r->node[i - 1] : -1, nxt = i + 1 < r->n ? r->node[i + 1] : -1;
    for (e = g->nodes[n].first; e < g->nodes[n].first + g->nodes[n].nout; e++) {
        uint32_t t = ETO(g, e);
        double x;
        if ((int32_t)t == prev || (int32_t)t == nxt || !nav_routable(g, e))
            continue;
        x = nav_angdiff(a_in, nav_edge_bearing(g, e));
        if (!(fabs(a) + 25 < fabs(x)))
            return 0;
    }
    return 1;
}

static int branch_side(const nav_graph_t *g, const nav_route_t *r, int i, double a_in, double a)
{
    uint32_t n = (uint32_t)r->node[i], e;
    int32_t prev = i > 0 ? r->node[i - 1] : -1, nxt = i + 1 < r->n ? r->node[i + 1] : -1;
    int have = 0;
    double other = 0;
    for (e = g->nodes[n].first; e < g->nodes[n].first + g->nodes[n].nout; e++) {
        uint32_t t = ETO(g, e);
        double x;
        if ((int32_t)t == prev || (int32_t)t == nxt || !nav_routable(g, e))
            continue;
        x = nav_angdiff(a_in, nav_edge_bearing(g, e));
        if (!have || fabs(x) < fabs(other)) {     /* min(alts, key=abs): first minimum */
            other = x;
            have = 1;
        }
    }
    if (!have)
        return a <= 0 ? NAV_SIDE_RIGHT : NAV_SIDE_LEFT;
    return a > other ? NAV_SIDE_LEFT : NAV_SIDE_RIGHT;
}

static nav_maneuver_t mk(int kind, double s, int side, double angle, int32_t from, int32_t to, int32_t node)
{
    nav_maneuver_t m;
    m.kind = kind; m.s = s; m.side = side; m.angle = angle;
    m.street_from = from; m.street_to = to; m.node = node; m.id = -1;
    return m;
}

/* C24 (a)/(g)6: at a straight-looking node, the side of our branch if it is a FORK, else NAV_SIDE_NONE. */
static int fork_side(const nav_graph_t *g, const nav_route_t *r, int i, double a_in, double a, int32_t nfrom,
                     int32_t nto, int hw_in, int hw_out)
{
    uint32_t n = (uint32_t)r->node[i], e;
    int32_t prev = i > 0 ? r->node[i - 1] : -1, nxt = i + 1 < r->n ? r->node[i + 1] : -1;
    int any = 0, all_minor = 1, all_pos = 1, all_neg = 1;
    if (g->deg[n] < 3 || fabs(a) >= A_STRAIGHT)
        return NAV_SIDE_NONE;
    if ((nfrom != NAV_NONE && nto != NAV_NONE && nfrom == nto) || (hw_in && hw_out)
        || (g->nodes[n].flags & FAKE_JUNCTION))
        return NAV_SIDE_NONE;
    for (e = g->nodes[n].first; e < g->nodes[n].first + g->nodes[n].nout; e++) {
        uint32_t t = ETO(g, e);
        double x;
        if ((int32_t)t == prev || (int32_t)t == nxt || !nav_routable(g, e))
            continue;
        x = nav_angdiff(a_in, nav_edge_bearing(g, e));
        if (fabs(x) <= fabs(a) + FORK_NEAR) {
            any = 1;
            if (!nav_is_minor(g, t))
                all_minor = 0;
            if (!(x - a > 0))
                all_pos = 0;
            if (!(x - a < 0))
                all_neg = 0;
        }
    }
    if (!any || all_minor)
        return NAV_SIDE_NONE;
    if (all_pos)
        return NAV_SIDE_RIGHT;
    if (all_neg)
        return NAV_SIDE_LEFT;
    return NAV_SIDE_NONE;
}

static void cl_add(nav_mcl_t *c, const nav_maneuver_t *m, int decision, int first)
{
    if (!first) {
        c->s_last = m->s;
        c->lone_cont = 0;
    }
    if (decision && fabs(m->angle) > c->strong_a) {
        c->strong_a = fabs(m->angle);
        c->strong_s = m->s;
        c->strong_node = m->node;
    }
    if (m->kind == MK_TURN) {
        if (m->side == NAV_SIDE_LEFT)
            c->turn_l = 1;
        else
            c->turn_r = 1;
    }
    if (m->kind == MK_TURN || m->kind == MK_SLIGHT || m->kind == MK_UTURN)
        c->has_dir = 1;
    if ((m->kind == MK_EXIT || m->kind == MK_MERGE) && c->em_kind == MK_NONE) {
        c->em_kind = m->kind;
        c->em_side = m->side;
        c->em_s = m->s;
        c->em_node = m->node;
    }
}

static void cl_init(nav_mcl_t *c, const nav_maneuver_t *m, int decision)
{
    memset(c, 0, sizeof *c);
    c->s0 = c->s_last = c->run_s = m->s;
    c->strong_a = -1.0;
    c->strong_s = m->s;
    c->strong_node = m->node;
    c->em_kind = MK_NONE;
    c->em_side = NAV_SIDE_NONE;
    c->em_node = -1;
    c->lone_cont = m->kind == MK_CONTINUE && !decision;
    cl_add(c, m, decision, 1);
}

int nav_build_maneuvers(const nav_graph_t *g, const nav_route_t *r, nav_mwork_t *w, nav_maneuver_t *ms)
{
    int32_t *names = w->names;
    int i, nout = 0, nclean, nrb;
    node_names(g, r, names);
    smooth_names(r, w);
    segment_roads(g, r, w);

    /* 2-4: candidates, clustered on the fly (the cluster step only looks at out[-1]) */
    for (i = 1; i < r->n - 1; i++) {
        int32_t n = r->node[i], nfrom, nto;
        double s, a_in, a_out, a;
        int hw_in, hw_out, ramp_in, ramp_out, decision, kind, side;
        nav_maneuver_t m;
        if (n < 0)
            continue;
        s = r->cum[i];
        if (s < 1 || r->length - s < 1)
            continue;
        a_in = nav_route_bearing_at(r, s - W, s);
        a_out = nav_route_bearing_at(r, s, s + W);
        a = nav_angdiff(a_in, a_out);
        nfrom = name_back(r, names, i);
        nto = name_ahead(r, names, i);
        hw_in = w->hw[i - 1]; hw_out = w->hw[i];
        ramp_in = w->ramp[i - 1]; ramp_out = w->ramp[i];
        decision = g->deg[n] >= 3;
        kind = classify(a, &side);
        if (r->node[i + 1] >= 0 && r->node[i + 1] == r->node[i - 1])
            kind = MK_UTURN;
        if (hw_in && !hw_out) {
            kind = MK_EXIT;
            if (fabs(a) < A_STRAIGHT)
                side = branch_side(g, r, i, a_in, a);
            nto = after_ramp_name(r, names, i, nfrom);
        } else if (hw_out && !hw_in) {
            kind = MK_MERGE;
            if (side == NAV_SIDE_NONE)
                side = branch_side(g, r, i, a_in, a);
        } else if (ramp_in && ramp_out) {
            kind = MK_NONE;
        } else if (kind == MK_TURN || kind == MK_SLIGHT || kind == MK_UTURN) {
            if (!decision && kind != MK_UTURN)
                kind = MK_NONE;
            else if (kind == MK_TURN && fabs(a) >= 150 && nfrom != NAV_NONE && nto == nfrom)
                kind = MK_UTURN;
            else if (nfrom != NAV_NONE && nto == nfrom && kind != MK_UTURN && fabs(a) < 60
                     && straightest(g, r, i, a_in, a))
                kind = MK_NONE;
        } else if (kind == MK_STRAIGHT) {
            int fk = fork_side(g, r, i, a_in, a, nfrom, nto, hw_in, hw_out);
            if (fk != NAV_SIDE_NONE) {
                kind = MK_SLIGHT;                 /* C24 (a): a fork is a slight turn */
                side = fk;
            } else
                kind = (nfrom != NAV_NONE && nto != NAV_NONE && nto != nfrom) ? MK_CONTINUE : MK_NONE;
        }
        if (kind != MK_NONE && ramp_out && !ramp_in && !hw_in && nto != NAV_NONE)
            nto = nto | NAV_STREET_RAMP;
        if (kind == MK_NONE)
            continue;
        m = mk(kind, s, side, a, nfrom, nto, n);
        /* cluster close candidates (C24 (b)/(g)1-14; state in w->cl, one per entry of ms) */
        {
            nav_mcl_t *st = NULL;
            nav_maneuver_t p;
            int close = 0, k2, vk, side2, at_node;
            double aa, at;
            memset(&p, 0, sizeof p);
            if (nout > 0) {
                double gap;
                st = &w->cl[nout - 1];
                p = ms[nout - 1];
                gap = m.s - st->s_last;
                close = gap < MERGE_DIST || (gap < SAME_STREET_DIST && m.street_to != NAV_NONE
                                             && m.street_to == p.street_to);
            }
            if (close && m.kind == MK_CONTINUE && !decision && st->has_dir) {
                if (p.street_to == NAV_NONE)          /* (g)1: absorbed, no s_last / angle-window update */
                    ms[nout - 1].street_to = m.street_to;
                continue;
            }
            if (close && st->lone_cont && m.kind == MK_TURN) {
                nout--;                               /* (g)1: a lone straight continue just before a turn is replaced */
                close = 0;
            }
            if (close && st->em_kind != MK_NONE && m.kind == MK_TURN && m.s - st->em_s > MERGE_DIST)
                close = 0;                            /* (g)12 */
            if (close && m.kind == MK_TURN && (m.side == NAV_SIDE_LEFT ? st->turn_r : st->turn_l)) {
                aa = nav_angdiff(nav_route_bearing_at(r, st->s0 - W, st->s0), nav_route_bearing_at(r, m.s, m.s + W));
                if (!(fabs(aa) >= 150 && p.street_from != NAV_NONE && m.street_to == p.street_from))
                    close = 0;                        /* (g)11 */
            }
            if (!close) {
                ms[nout] = m;
                cl_init(&w->cl[nout], &m, decision);
                nout++;
                continue;
            }
            cl_add(st, &m, decision, 0);
            aa = nav_angdiff(nav_route_bearing_at(r, st->s0 - W, st->s0), nav_route_bearing_at(r, m.s, m.s + W));
            k2 = classify(aa, &side2);
            if (st->em_kind != MK_NONE) {
                k2 = st->em_kind; side2 = st->em_side;
            } else if (k2 == MK_STRAIGHT) {
                k2 = (p.street_from != NAV_NONE && m.street_to != NAV_NONE && m.street_to != p.street_from)
                    ? MK_CONTINUE : MK_NONE;
            } else if (fabs(aa) >= 150 && p.street_from != NAV_NONE && m.street_to == p.street_from) {
                k2 = MK_UTURN;
            }
            vk = k2;                                  /* the kind V3 would have made (for the running s below) */
            if (st->turn_l != st->turn_r && (k2 == MK_TURN || k2 == MK_SLIGHT || k2 == MK_CONTINUE || k2 == MK_NONE)) {
                k2 = MK_TURN;                         /* (g)5/(g)10 */
                side2 = st->turn_l ? NAV_SIDE_LEFT : NAV_SIDE_RIGHT;
            }
            if (st->em_kind != MK_NONE) {
                at = st->run_s; at_node = st->em_node;      /* (g)4: s as V3 left it, the exit/merge member's node */
            } else {
                st->run_s = vk == MK_CONTINUE ? m.s : (st->run_s + m.s) / 2;
                if (k2 == MK_CONTINUE) {
                    at = st->s_last; at_node = m.node;
                } else {
                    at = st->strong_s; at_node = st->strong_node;
                }
            }
            if (k2 != MK_NONE)
                ms[nout - 1] = mk(k2, at, side2, aa, p.street_from,
                                  p.kind == MK_EXIT ? p.street_to : m.street_to, at_node);
            else
                nout--;
        }
    }
    /* drop "continue onto" that repeats the previous street */
    nclean = 0;
    for (i = 0; i < nout; i++) {
        if (ms[i].kind == MK_CONTINUE && nclean > 0 && ms[nclean - 1].street_to == ms[i].street_to)
            continue;
        ms[nclean++] = ms[i];
    }
    /* roundabouts: collapse a run of roundabout nodes into one maneuver */
    nrb = 0;
    for (i = 0; i < nclean; i++) {
        nav_maneuver_t m = ms[i];
        int in_rb = m.node >= 0 && (g->nodes[m.node].flags & NF_ROUNDABOUT);
        if (in_rb && nrb > 0 && ms[nrb - 1].node >= 0 && (g->nodes[ms[nrb - 1].node].flags & NF_ROUNDABOUT)
            && m.s - ms[nrb - 1].s < 120) {
            nav_maneuver_t p = ms[--nrb];
            double aa = nav_angdiff(nav_route_bearing_at(r, p.s - W, p.s), nav_route_bearing_at(r, m.s, m.s + W));
            int side2, k2 = classify(aa, &side2);
            if (k2 == MK_STRAIGHT) {
                k2 = MK_CONTINUE;
                side2 = NAV_SIDE_NONE;
            }
            ms[nrb++] = mk(k2, m.s, side2, aa, p.street_from, m.street_to, m.node);
        } else
            ms[nrb++] = m;
    }
    while (nrb > 0 && r->length - ms[nrb - 1].s < ARRIVE_SWALLOW && ms[nrb - 1].kind != MK_TURN
           && ms[nrb - 1].kind != MK_UTURN)
        nrb--;
    {
        int32_t from;
        if (nrb > 0)
            from = ms[nrb - 1].street_to;
        else
            from = names[0] != NAV_NONE ? names[0] : name_ahead(r, names, 0);
        ms[nrb++] = mk(MK_ARRIVE, r->length, r->arrive_side, 0.0, from, NAV_NONE, -1);
    }
    for (i = 0; i < nrb; i++)
        ms[i].id = i;
    return nrb;
}

/* ---- shared with gameline.c (the same functions maneuvers.py gives gameline.py) ---- */
void nav_mw_names(const nav_graph_t *g, const nav_route_t *r, nav_mwork_t *w)
{
    node_names(g, r, w->names);
    smooth_names(r, w);
    segment_roads(g, r, w);
}
void nav_mw_raw_names(const nav_graph_t *g, const nav_route_t *r, int32_t *out) { node_names(g, r, out); }
int32_t nav_mw_name_back(const nav_route_t *r, const int32_t *names, int i) { return name_back(r, names, i); }
int32_t nav_mw_name_ahead(const nav_route_t *r, const int32_t *names, int i) { return name_ahead(r, names, i); }
int32_t nav_mw_after_ramp_name(const nav_route_t *r, const int32_t *names, int i, int32_t hname)
{
    return after_ramp_name(r, names, i, hname);
}
int nav_mw_straightest(const nav_graph_t *g, const nav_route_t *r, int i, double a_in, double a)
{
    return straightest(g, r, i, a_in, a);
}
int nav_mw_branch_side(const nav_graph_t *g, const nav_route_t *r, int i, double a_in, double a)
{
    return branch_side(g, r, i, a_in, a);
}
int nav_mw_fork_side(const nav_graph_t *g, const nav_route_t *r, int i, double a_in, double a, int32_t nfrom,
                     int32_t nto, int hw_in, int hw_out)
{
    return fork_side(g, r, i, a_in, a, nfrom, nto, hw_in, hw_out);
}
