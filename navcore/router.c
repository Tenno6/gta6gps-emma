/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
#include <string.h>
#include "router.h"

#define NOTHROUGH_MULT 4.0
#define AVOID_MULT 3.0
#define TURN_LEFT_S 0.0
#define TURN_RIGHT_S 0.0  /* V3: was 4.0 */
#define TURN_SLIGHT_S 0.0 /* V3: was 1.0 */
#define UTURN_S 60.0
#define JUNCTION_S 0.0    /* V3: was 2.0 */
#define H_SPEED 35.0
#define SNAP_RADIUS 250.0
#define MINOR_SNAP_PEN 30.0
#define START_BACK 12.0
#define BIG 1e18

/* ------------------------------------------------------------------ route storage */
int nav_route_alloc(nav_route_t *r, int cap, size_t *bytes)
{
    size_t c = (size_t)cap;
    memset(r, 0, sizeof *r);
    r->cap = cap;
    r->px = (double *)NAV_MALLOC(c * sizeof(double));
    r->py = (double *)NAV_MALLOC(c * sizeof(double));
    r->pz = (double *)NAV_MALLOC(c * sizeof(double));
    r->cum = (double *)NAV_MALLOC(c * sizeof(double));
    r->node = (int32_t *)NAV_MALLOC(c * sizeof(int32_t));
    r->seg_edge = (uint32_t *)NAV_MALLOC(c * sizeof(uint32_t));
    if (bytes)
        *bytes += c * (4 * sizeof(double) + sizeof(int32_t) + sizeof(uint32_t));
    if (!r->px || !r->py || !r->pz || !r->cum || !r->node || !r->seg_edge) {
        nav_route_free(r);
        return NAV_ERR_NOMEM;
    }
    return 0;
}

void nav_route_free(nav_route_t *r)
{
    if (r->px) NAV_FREE(r->px);
    if (r->py) NAV_FREE(r->py);
    if (r->pz) NAV_FREE(r->pz);
    if (r->cum) NAV_FREE(r->cum);
    if (r->node) NAV_FREE(r->node);
    if (r->seg_edge) NAV_FREE(r->seg_edge);
    memset(r, 0, sizeof *r);
}

int nav_router_init(nav_router_t *rt, const nav_graph_t *g, int route_cap)
{
    size_t n;
    memset(rt, 0, sizeof *rt);
    rt->g = g;
    rt->n = g->n_edges + 2;
    n = rt->n;
    rt->gval = (double *)NAV_MALLOC(n * sizeof(double));
    rt->fkey = (double *)NAV_MALLOC(n * sizeof(double));
    rt->parent = (int32_t *)NAV_MALLOC(n * sizeof(int32_t));
    rt->stamp = (uint32_t *)NAV_MALLOC(n * sizeof(uint32_t));
    rt->hpos = (int32_t *)NAV_MALLOC(n * sizeof(int32_t));
    rt->heap = (uint32_t *)NAV_MALLOC(n * sizeof(uint32_t));
    rt->path = (uint32_t *)NAV_MALLOC((size_t)route_cap * sizeof(uint32_t));
    rt->path_cap = route_cap;
    rt->alloc_bytes = n * (2 * sizeof(double) + 4 * 4) + (size_t)route_cap * 4;
    if (!rt->gval || !rt->fkey || !rt->parent || !rt->stamp || !rt->hpos || !rt->heap || !rt->path) {
        nav_router_free(rt);
        return NAV_ERR_NOMEM;
    }
    memset(rt->stamp, 0, n * sizeof(uint32_t));
    rt->gen = 0;
    return 0;
}

void nav_router_free(nav_router_t *rt)
{
    if (rt->gval) NAV_FREE(rt->gval);
    if (rt->fkey) NAV_FREE(rt->fkey);
    if (rt->parent) NAV_FREE(rt->parent);
    if (rt->stamp) NAV_FREE(rt->stamp);
    if (rt->hpos) NAV_FREE(rt->hpos);
    if (rt->heap) NAV_FREE(rt->heap);
    if (rt->path) NAV_FREE(rt->path);
    memset(rt, 0, sizeof *rt);
}

/* ------------------------------------------------------------------ costs */
double nav_angle_cost(double a)
{
    if (a > 45) return TURN_LEFT_S;
    if (a < -45) return TURN_RIGHT_S;
    if (fabs(a) > 20) return TURN_SLIGHT_S;
    return 0.0;
}

static double turn_cost(const nav_graph_t *g, uint32_t e, uint32_t f)
{
    uint32_t n = ETO(g, e);
    if (ETO(g, f) == EFROM(g, e))
        return UTURN_S;
    if (g->deg[n] < 3)
        return 0.0;
    return JUNCTION_S + nav_angle_cost(nav_angdiff(nav_edge_bearing(g, e), nav_edge_bearing(g, f)));
}

static double edge_cost(const nav_graph_t *g, uint32_t f, double frac)
{
    uint32_t b = ETO(g, f);
    uint32_t fb = g->nodes[b].flags, fa = g->nodes[EFROM(g, f)].flags;
    double c = ELEN(g, f) * frac / nav_speed_ms(g, b);
    if ((fb & NF_NOTHROUGH) && !(fa & NF_NOTHROUGH))
        c *= NOTHROUGH_MULT;
    else if (fb & NF_NOTHROUGH)
        c *= 1.5;
    if (fb & NF_AVOIDGPS)
        c *= AVOID_MULT;
    return c;
}

/* ------------------------------------------------------------------ indexed heap
 * Python pushes (f, g, edge, is_goal) tuples onto a lazy heapq and skips stale entries. A heap with
 * decrease-key pops the same sequence of live entries (the order is a total order on the tuple),
 * and the stale entries Python skips or re-expands are no-ops, so the search is identical while
 * the memory stays bounded by n_edges + 2. */
static uint32_t key_edge(const nav_router_t *rt, uint32_t i)
{
    return i < rt->n - 2 ? i : (uint32_t)rt->tgt_edge[i - (rt->n - 2)];
}

static int hless(const nav_router_t *rt, uint32_t i, uint32_t j)
{
    uint32_t ei, ej;
    int gi, gj;
    if (rt->fkey[i] != rt->fkey[j]) return rt->fkey[i] < rt->fkey[j];
    if (rt->gval[i] != rt->gval[j]) return rt->gval[i] < rt->gval[j];
    ei = key_edge(rt, i); ej = key_edge(rt, j);
    if (ei != ej) return ei < ej;
    gi = i >= rt->n - 2; gj = j >= rt->n - 2;
    return gi < gj;
}

static void hswap(nav_router_t *rt, uint32_t a, uint32_t b)
{
    uint32_t t = rt->heap[a];
    rt->heap[a] = rt->heap[b];
    rt->heap[b] = t;
    rt->hpos[rt->heap[a]] = (int32_t)a;
    rt->hpos[rt->heap[b]] = (int32_t)b;
}

static void hup(nav_router_t *rt, uint32_t p)
{
    while (p > 0) {
        uint32_t q = (p - 1) / 2;
        if (!hless(rt, rt->heap[p], rt->heap[q]))
            break;
        hswap(rt, p, q);
        p = q;
    }
}

static void hdown(nav_router_t *rt, uint32_t p)
{
    for (;;) {
        uint32_t l = 2 * p + 1, r = l + 1, m = p;
        if (l < rt->heap_n && hless(rt, rt->heap[l], rt->heap[m])) m = l;
        if (r < rt->heap_n && hless(rt, rt->heap[r], rt->heap[m])) m = r;
        if (m == p)
            break;
        hswap(rt, p, m);
        p = m;
    }
}

static double get_g(const nav_router_t *rt, uint32_t i)
{
    return rt->stamp[i] == rt->gen ? rt->gval[i] : BIG;
}

/* best_g[i] = gv; parent[i] = par; push (f, gv, edge, goal) */
static void relax(nav_router_t *rt, uint32_t i, double gv, double f, int32_t par)
{
    if (rt->stamp[i] != rt->gen) {
        rt->stamp[i] = rt->gen;
        rt->hpos[i] = -1;
    }
    rt->gval[i] = gv;
    rt->fkey[i] = f;
    rt->parent[i] = par;
    if (rt->hpos[i] < 0) {
        rt->heap[rt->heap_n] = i;
        rt->hpos[i] = (int32_t)rt->heap_n;
        rt->heap_n++;
        if (rt->heap_n > rt->max_heap)
            rt->max_heap = rt->heap_n;
    }
    hup(rt, (uint32_t)rt->hpos[i]);     /* key only ever decreases */
}

static uint32_t hpop(nav_router_t *rt)
{
    uint32_t top = rt->heap[0];
    rt->heap_n--;
    if (rt->heap_n > 0) {
        rt->heap[0] = rt->heap[rt->heap_n];
        rt->hpos[rt->heap[0]] = 0;
        hdown(rt, 0);
    }
    rt->hpos[top] = -1;
    return top;
}

static int tgt_index(const nav_router_t *rt, uint32_t e)
{
    int k;
    for (k = 0; k < rt->n_tgt; k++)
        if (rt->tgt_edge[k] == (int32_t)e)
            return k;
    return -1;
}

/* ------------------------------------------------------------------ route object */
static int build_route(const nav_graph_t *g, const uint32_t *edges, int ne, double t0,
                       const nav_dest_t *dest, double px, double py, double pz, nav_route_t *r)
{
    uint32_t e0 = edges[0], a = EFROM(g, e0), b = ETO(g, e0);
    int i, n = 1;
    double cross, off, qx, qy, ppx, ppy;
    if ((ne == 1 ? 2 : ne + 1) > r->cap)
        return NAV_ERR_TOOLONG;
    r->px[0] = NX(g, a) + (NX(g, b) - NX(g, a)) * t0;
    r->py[0] = NY(g, a) + (NY(g, b) - NY(g, a)) * t0;
    r->pz[0] = NZ(g, a) + (NZ(g, b) - NZ(g, a)) * t0;
    r->node[0] = -1;
    if (ne == 1) {
        r->px[1] = px; r->py[1] = py; r->pz[1] = pz; r->node[1] = -1;
        r->seg_edge[0] = e0;
        n = 2;
    } else {
        for (i = 0; i < ne; i++) {
            uint32_t e = edges[i];
            if (i == ne - 1) {
                r->px[n] = px; r->py[n] = py; r->pz[n] = pz; r->node[n] = -1;
            } else {
                uint32_t nd = ETO(g, e);
                r->px[n] = NX(g, nd); r->py[n] = NY(g, nd); r->pz[n] = NZ(g, nd);
                r->node[n] = (int32_t)nd;
            }
            r->seg_edge[n - 1] = e;
            n++;
        }
    }
    r->n = n;
    r->cum[0] = 0.0;
    for (i = 1; i < n; i++)
        r->cum[i] = r->cum[i - 1] + py_hypot(r->px[i] - r->px[i - 1], r->py[i] - r->py[i - 1]);
    r->length = r->cum[n - 1];
    r->eta = 0.0;
    for (i = 0; i < n - 1; i++)
        r->eta += (r->cum[i + 1] - r->cum[i]) / nav_speed_ms(g, ETO(g, r->seg_edge[i]));
    /* _finish: which side of the road is the destination on, seen in the direction of arrival? */
    ppx = r->px[n - 2]; ppy = r->py[n - 2];
    qx = r->px[n - 1]; qy = r->py[n - 1];
    if (py_hypot(qx - ppx, qy - ppy) < 0.5 && n > 2) {
        ppx = r->px[n - 3]; ppy = r->py[n - 3];
    }
    cross = (qx - ppx) * (dest->y - qy) - (qy - ppy) * (dest->x - qx);
    off = py_hypot(dest->x - qx, dest->y - qy);
    r->arrive_side = off < 8 ? NAV_SIDE_NONE : (cross > 0 ? NAV_SIDE_LEFT : NAV_SIDE_RIGHT);
    r->dest_offset = off;
    return 0;
}

static int snap_destination(const nav_graph_t *g, double x, double y, uint32_t *edge, double *t)
{
    nav_near_it it;
    uint32_t e;
    int found = 0;
    double best = 0;
    nav_near_begin(&it, g, x, y, SNAP_RADIUS);
    while (nav_near_next(&it, &e)) {
        double tt, d, pen;
        uint32_t b;
        if (!nav_routable(g, e))
            continue;
        d = nav_project(g, e, x, y, &tt);
        b = ETO(g, e);
        pen = (nav_is_minor(g, b) || (g->nodes[b].flags & NF_NOTHROUGH)) ? MINOR_SNAP_PEN : 0;
        if (!found || d + pen < best) {
            best = d + pen;
            *edge = e;
            *t = tt;
            found = 1;
        }
    }
    return found ? 0 : NAV_ERR_NOSNAP;
}

int nav_router_route(nav_router_t *rt, uint32_t start_edge, double start_t, const nav_dest_t *dest,
                     nav_route_t *out)
{
    const nav_graph_t *g = rt->g;
    uint32_t ge, goal_slot = 0, e, u, f, gbase = rt->n - 2;
    double gt, px, py, pz, tx, ty, g0;
    int32_t rv;
    int k, found = 0, ne, err;
    uint32_t a0;

    err = snap_destination(g, dest->x, dest->y, &ge, &gt);
    if (err)
        return err;
    rt->n_tgt = 0;
    rt->tgt_edge[rt->n_tgt] = (int32_t)ge; rt->tgt_t[rt->n_tgt++] = gt;
    rv = nav_reverse_edge(g, ge);
    if (rv >= 0 && nav_routable(g, (uint32_t)rv)) {
        if (tgt_index(rt, (uint32_t)rv) >= 0)
            rt->tgt_t[tgt_index(rt, (uint32_t)rv)] = 1.0 - gt;
        else {
            rt->tgt_edge[rt->n_tgt] = rv; rt->tgt_t[rt->n_tgt++] = 1.0 - gt;
        }
    }
    k = tgt_index(rt, ge);
    if (k >= 0 && !(rt->tgt_t[k] != 0.0) && !nav_routable(g, ge)) {   /* never true: snap picks routable */
        rt->tgt_edge[k] = rt->tgt_edge[rt->n_tgt - 1];
        rt->tgt_t[k] = rt->tgt_t[rt->n_tgt - 1];
        rt->n_tgt--;
    }
    {
        double ax = NX(g, EFROM(g, ge)), ay = NY(g, EFROM(g, ge));
        double bx = NX(g, ETO(g, ge)), by = NY(g, ETO(g, ge));
        px = ax + (bx - ax) * gt;
        py = ay + (by - ay) * gt;
        pz = nav_edge_z(g, ge, gt);
    }
    tx = px; ty = py;
#define H(edge) (py_hypot(NX(g, ETO(g, (edge))) - tx, NY(g, ETO(g, (edge))) - ty) / H_SPEED)

    /* same-edge trip */
    k = tgt_index(rt, start_edge);
    if (k >= 0 && rt->tgt_t[k] >= start_t) {
        rt->path[0] = start_edge;
        return build_route(g, rt->path, 1, start_t, dest, px, py, pz, out);
    }

    rt->gen++;
    if (rt->gen == 0) {                    /* wrapped: clear stamps */
        memset(rt->stamp, 0, rt->n * sizeof(uint32_t));
        rt->gen = 1;
    }
    rt->heap_n = 0;
    rt->settled = 0;
    rt->max_heap = 0;
    g0 = edge_cost(g, start_edge, 1.0 - start_t);
    relax(rt, start_edge, g0, g0 + H(start_edge), -1);
    a0 = EFROM(g, start_edge);
    if (start_t * ELEN(g, start_edge) <= START_BACK && g->deg[a0] >= 3) {
        double b0 = nav_edge_bearing(g, start_edge);
        for (f = g->nodes[a0].first; f < g->nodes[a0].first + g->nodes[a0].nout; f++) {
            double a, gf;
            if (f == start_edge || !nav_routable(g, f) || tgt_index(rt, f) >= 0)
                continue;
            a = nav_angdiff(b0, nav_edge_bearing(g, f));
            if (fabs(a) > 150)
                continue;
            gf = nav_angle_cost(a) + edge_cost(g, f, 1.0);
            if (gf < get_g(rt, f))
                relax(rt, f, gf, gf + H(f), -1);
        }
    }
    while (rt->heap_n > 0) {
        uint32_t i = hpop(rt);
        double gc;
        int only_back = 1;
        if (i >= gbase) {
            found = 1;
            goal_slot = i;
            break;
        }
        e = i;
        gc = rt->gval[e];
        rt->settled++;
        u = ETO(g, e);
        for (f = g->nodes[u].first; f < g->nodes[u].first + g->nodes[u].nout; f++)
            if (nav_routable(g, f) && ETO(g, f) != EFROM(g, e)) {
                only_back = 0;
                break;
            }
        for (f = g->nodes[u].first; f < g->nodes[u].first + g->nodes[u].nout; f++) {
            double tc, ng;
            if (!nav_routable(g, f))
                continue;
            if (ETO(g, f) == EFROM(g, e) && !only_back)
                continue;
            tc = turn_cost(g, e, f);
            k = tgt_index(rt, f);
            if (k >= 0) {
                ng = gc + tc + edge_cost(g, f, rt->tgt_t[k]);
                if (ng < get_g(rt, gbase + (uint32_t)k))
                    relax(rt, gbase + (uint32_t)k, ng, ng, (int32_t)e);
            }
            ng = gc + tc + edge_cost(g, f, 1.0);
            if (ng < get_g(rt, f))
                relax(rt, f, ng, ng + H(f), (int32_t)e);
        }
    }
#undef H
    if (!found)
        return NAV_ERR_NOROUTE;
    {
        uint32_t goal = (uint32_t)rt->tgt_edge[goal_slot - gbase];
        int32_t p;
        int i, j;
        ne = 0;
        rt->path[ne++] = goal;
        p = rt->parent[goal_slot];
        while (p != -1) {
            if (ne >= rt->path_cap)
                return NAV_ERR_TOOLONG;
            rt->path[ne++] = (uint32_t)p;
            p = rt->parent[p];
        }
        for (i = 0, j = ne - 1; i < j; i++, j--) {
            uint32_t t = rt->path[i];
            rt->path[i] = rt->path[j];
            rt->path[j] = t;
        }
        return build_route(g, rt->path, ne, rt->path[0] == start_edge ? start_t : 0.0, dest, px, py, pz, out);
    }
}

/* ------------------------------------------------------------------ route geometry */
void nav_route_point_at(const nav_route_t *r, double s, double *x, double *y)
{
    int lo = 0, hi = r->n - 1;
    double seg, f;
    s = py_max(0.0, py_min(r->length, s));
    while (hi - lo > 1) {
        int mid = (lo + hi) / 2;
        if (r->cum[mid] <= s)
            lo = mid;
        else
            hi = mid;
    }
    seg = r->cum[hi] - r->cum[lo];
    f = seg <= 0 ? 0.0 : (s - r->cum[lo]) / seg;
    *x = r->px[lo] + (r->px[hi] - r->px[lo]) * f;
    *y = r->py[lo] + (r->py[hi] - r->py[lo]) * f;
}

double nav_route_bearing_at(const nav_route_t *r, double s0, double s1)
{
    double x0, y0, x1, y1;
    nav_route_point_at(r, s0, &x0, &y0);
    nav_route_point_at(r, s1, &x1, &y1);
    return nav_bearing(x1 - x0, y1 - y0);
}

void nav_route_locate(const nav_route_t *r, double x, double y, double heading, double s_prev,
                      double *s, double *dist, double *hd_out)
{
    int i, found = 0;
    double bsc = 0, bs = 0, bd = 0, bh = 0;
    const double back = 40.0, ahead = 400.0;
    for (i = 0; i < r->n - 1; i++) {
        double d, t, b, hd, sc;
        if (r->cum[i + 1] < s_prev - back || r->cum[i] > s_prev + ahead)
            continue;
        d = nav_point_seg(x, y, r->px[i], r->py[i], r->px[i + 1], r->py[i + 1], &t);
        b = nav_bearing(r->px[i + 1] - r->px[i], r->py[i + 1] - r->py[i]);
        hd = !nav_isnan(heading) ? fabs(nav_angdiff(b, heading)) : 0.0;
        sc = d + 0.1 * hd;
        if (!found || sc < bsc) {
            found = 1;
            bsc = sc;
            bs = r->cum[i] + t * (r->cum[i + 1] - r->cum[i]);
            bd = d;
            bh = hd;
        }
    }
    if (!found) {
        *s = s_prev; *dist = 1e9; *hd_out = 0.0;
        return;
    }
    *s = bs; *dist = bd; *hd_out = bh;
}
