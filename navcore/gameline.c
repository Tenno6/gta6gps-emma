/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* gameline.c -- census/stage8/gameline.py (713ef1bd), D2-D6, ported operation for operation. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gameline.h"

#define STEP_M 10.0
#define RADIUS 70.0
#define MAX_HOPS 6
#define BEND_M 180.0        /* second pass: a road already being followed may bend this far off its chord */
#define BEND_N 8
#define BEND_COST 0.35
#define BEND_NODE 20.0      /* ... and the line must pass every node of the path this close (m, height) */
#define BEND_Z 6.0
#define UTURN_COST 30.0
#define GRID_M 2.0
#define KMIN 0.6
#define UT_MIN 150.0        /* one U-turn: turn of one corner, of several together (deg) */
#define UT_MAX 230.0
#define UT_RUN_MAX 210.0
#define UT_LEGS 60.0        /* ... its ways in and out apart (m), without a further test; its corners apart */
#define UT_TIGHT 30.0
#define UT_GAP 60.0
#define UT_SIDE 40.0        /* the ways in and out looked at (m); at least UT_END of the line's ends */
#define UT_END 8.0
#define UT_LANE 200.0       /* its own turning lane may leave the street this far before it */
#define OWN_TURN 45.0       /* a road's own bend: local turn at its junctions, how much straighter than every branch */
#define OWN_CLEAR 25.0
#define DIP 0.5
#define PREFIX_NEAR (20 * GL_FT)
#define PREFIX_Z 4.0
#define PREFIX_M 200.0
#define PAIR_M 30.0
#define PAIR_UT 60.0        /* two U-turns: another gap in the same median is the same instruction */
#define PAIR_BEHIND (100 * GL_FT)
#define PAIR_AHEAD (100 * GL_FT)
#define FORK_PAST_END 8.0
#define FORK_PAST_CALL 20.0
#define ARRIVE_SWALLOW 15.0
#define NFOUND 8192

typedef struct { double d; int b, a; } gl_found;

/* math.dist of two 3-vectors: CPython's vector_norm */
static double norm3(double x, double y, double z)
{
    double v[3], mx = 0.0, scale, csum = 1.0, frac1 = 0.0, frac2 = 0.0, h, hi, lo, s, xx;
    int e, i;
    v[0] = fabs(x); v[1] = fabs(y); v[2] = fabs(z);
    for (i = 0; i < 3; i++)
        if (v[i] > mx) mx = v[i];
    if (nav_isinf(mx)) return mx;
    if (nav_isnan(v[0]) || nav_isnan(v[1]) || nav_isnan(v[2])) return v[0] + v[1] + v[2];
    if (mx == 0.0) return mx;
    frexp(mx, &e);
    if (e < -1021)
        return sqrt(x * x + y * y + z * z);
    scale = ldexp(1.0, -e);
    for (i = 0; i < 3; i++) {
        xx = v[i] * scale;
        nav_two_prod(xx, xx, &hi, &lo);
        s = csum + hi;
        frac2 += (csum - s) + hi;
        csum = s;
        frac1 += lo;
    }
    h = sqrt(csum - 1.0 + (frac1 + frac2));
    nav_two_prod(-h, h, &hi, &lo);
    s = csum + hi;
    frac2 += (csum - s) + hi;
    csum = s;
    frac1 += lo;
    xx = csum - 1.0 + (frac1 + frac2);
    h += xx / (2.0 * h);
    return h / scale;
}

double gl_dist2(const gl_pt *a, const gl_pt *b) { return py_hypot(a->x - b->x, a->y - b->y); }
double gl_dist3(const gl_pt *a, const gl_pt *b) { return norm3(a->x - b->x, a->y - b->y, a->z - b->z); }

/* CPython 3.12 sum() over floats (Neumaier compensated) */
double gl_py_sum(const double *v, int n)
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

static void from_end(const gl_pt *q, int n, int dim, double *u)
{
    int i;
    u[n - 1] = 0.0;
    for (i = n - 2; i >= 0; i--)
        u[i] = u[i + 1] + (dim == 2 ? gl_dist2(&q[i], &q[i + 1]) : gl_dist3(&q[i], &q[i + 1]));
}

/* Points at 0, step, 2 step ... from the END; close: also the first point. -1 = too long. */
static int sample(const gl_pt *q, int n, const double *u, double step, int close, double *us, gl_pt *out, int cap)
{
    int i = n - 1, k = 0, m = 0;
    double length = u[0];
    while (k * step <= length) {
        double w = k * step, d, t;
        const gl_pt *a, *b;
        while (i > 1 && u[i - 1] < w)
            i--;
        a = &q[i];
        b = &q[i - 1];
        d = u[i - 1] - u[i];
        t = d > 0 ? (w - u[i]) / d : 0.0;
        if (m >= cap - 1)
            return -1;
        out[m].x = a->x + t * (b->x - a->x);
        out[m].y = a->y + t * (b->y - a->y);
        out[m].z = a->z + t * (b->z - a->z);
        us[m] = w;
        m++;
        k++;
    }
    if (close && (length - us[m - 1] > 0.5 || m < 2)) {
        out[m] = q[0];
        us[m] = length;
        m++;
    }
    return m;
}

static int bisect_right(const double *a, int n, double v)
{
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (v < a[mid]) hi = mid; else lo = mid + 1;
    }
    return lo;
}

static double lerp_s(double s, const double *xs, const double *ys, int n)
{
    int i;
    double d;
    if (s <= xs[0]) return ys[0];
    if (s >= xs[n - 1]) return ys[n - 1];
    i = bisect_right(xs, n, s);
    d = xs[i] - xs[i - 1];
    return d > 0 ? ys[i - 1] + (s - xs[i - 1]) / d * (ys[i] - ys[i - 1]) : ys[i];
}

static double bearing2(double ax, double ay, double bx, double by) { return nav_bearing(bx - ax, by - ay); }

/* ------------------------------------------------------------------ D3 */
static int cand_less(const gl_cand *a, const gl_cand *b)    /* (c, e, t) */
{
    if (a->cost != b->cost) return a->cost < b->cost;
    return a->e < b->e;
}

/* second pass: up to BEND_N edges of the row before stay candidates up to BEND_M away (one straight edge for a long curve) */
static int follow(const nav_graph_t *g, const gl_pt *p, const gl_cand *prev, int nprev, gl_cand *best, int n)
{
    gl_cand far[BEND_N], k;
    int nf = 0, i, j;
    for (j = 0; j < nprev; j++) {
        double t, d = nav_project(g, (uint32_t)prev[j].e, p->x, p->y, &t);
        if (!(d > RADIUS && d <= BEND_M && t > 0 && t < 1))    /* beside the road, not beyond its ends */
            continue;
        memset(&k, 0, sizeof k);
        k.e = prev[j].e;
        k.cost = BEND_COST * d + 4 * py_max(0, fabs(nav_edge_z(g, (uint32_t)k.e, t) - p->z) - 4);
        k.t = t;
        if (nf == BEND_N && !cand_less(&k, &far[nf - 1]))
            continue;
        i = nf < BEND_N ? nf++ : nf - 1;
        while (i > 0 && cand_less(&k, &far[i - 1])) {
            far[i] = far[i - 1];
            i--;
        }
        far[i] = k;
    }
    if (n > GL_BEAM - nf)
        n = GL_BEAM - nf;
    for (i = 0; i < nf; i++)
        best[n++] = far[i];
    return n;
}

static int candidates(gl_ctx *x, const gl_pt *p, double h, double z, gl_cand *best)
{
    const nav_graph_t *g = x->g;
    nav_near_it it;
    uint32_t e;
    int n = 0;
    if (++x->seen_gen == 0) {
        memset(x->seen, 0, g->n_edges * sizeof *x->seen);
        x->seen_gen = 1;
    }
    nav_near_begin(&it, g, p->x, p->y, RADIUS);
    while (nav_near_next(&it, &e)) {
        double d, t, length, dh, c;
        gl_cand k;
        int i;
        if (x->seen[e] == x->seen_gen)
            continue;
        x->seen[e] = x->seen_gen;
        if (!nav_routable(g, e))
            continue;
        d = nav_project(g, e, p->x, p->y, &t);
        if (d > RADIUS)
            continue;
        length = ELEN(g, e);
        dh = py_max(0, fabs(nav_angdiff(nav_edge_bearing(g, e), h)) - py_min(60, length * 0.12));
        c = d * (d < py_min(60.0, length * 0.18) ? 0.35 : 1.0) + 0.15 * dh
            + 4 * py_max(0, fabs(nav_edge_z(g, e, t) - z) - 4) + (nav_is_minor(g, ETO(g, e)) ? 3 : 0);
        memset(&k, 0, sizeof k);
        k.e = (int32_t)e;
        k.cost = c;
        k.t = t;
        if (n == GL_BEAM && !cand_less(&k, &best[n - 1]))
            continue;
        i = n < GL_BEAM ? n++ : n - 1;
        while (i > 0 && cand_less(&k, &best[i - 1])) {
            best[i] = best[i - 1];
            i--;
        }
        best[i] = k;
    }
    return n;
}

static const gl_cand *row_find(const gl_cand *row, int n, int32_t e)
{
    int i;
    for (i = 0; i < n; i++)
        if (row[i].e == e)
            return &row[i];
    return NULL;
}

typedef struct { int32_t w; int plen, hops; int32_t path[7]; double dist; } gl_st;

/* Cheapest way from edge e (at t) to an edge of the row nearer the end: fills path/plen, *cost. */
static int transition(const nav_graph_t *g, int32_t e, double t, const gl_cand *prev, int nprev, double ds,
                      double *cost, int32_t *path, int *plen)
{
    double length = ELEN(g, e), best = 0;
    const gl_cand *p;
    gl_st stack[512];
    int ns, have = 0;
    int32_t rv;
    p = row_find(prev, nprev, e);
    if (p) {
        double adv = (p->t - t) * length;
        best = p->cost + 0.5 * fabs(adv - ds) * (adv >= -3 ? 1 : 4);
        path[0] = e; *plen = 1; have = 1;
    }
    rv = nav_reverse_edge(g, (uint32_t)e);
    if (rv >= 0) {
        p = row_find(prev, nprev, rv);
        if (p && (!have || p->cost + UTURN_COST < best)) {
            best = p->cost + UTURN_COST;
            path[0] = e; path[1] = rv; *plen = 2; have = 1;
        }
    }
    stack[0].w = (int32_t)ETO(g, e);
    stack[0].path[0] = e;
    stack[0].plen = 1;
    stack[0].dist = (1 - t) * length;
    stack[0].hops = 0;
    ns = 1;
    while (ns) {
        gl_st s = stack[--ns];
        uint32_t f, f0, f1;
        if (s.hops >= MAX_HOPS || s.dist > ds + 45)
            continue;
        f0 = g->nodes[s.w].first;
        f1 = f0 + g->nodes[s.w].nout;
        for (f = f0; f < f1; f++) {
            int i, in = 0;
            if (!nav_routable(g, f))
                continue;
            for (i = 0; i < s.plen; i++)
                if (s.path[i] == (int32_t)f) { in = 1; break; }
            if (in || ETO(g, f) == EFROM(g, s.path[s.plen - 1]))
                continue;
            p = row_find(prev, nprev, (int32_t)f);
            if (p) {
                double k = p->cost + 0.5 * fabs(s.dist + p->t * ELEN(g, f) - ds) + 0.2;
                if (!have || k < best) {
                    best = k;
                    memcpy(path, s.path, (size_t)s.plen * sizeof *path);
                    path[s.plen] = (int32_t)f;
                    *plen = s.plen + 1;
                    have = 1;
                }
            }
            if (ns < 512) {
                gl_st *nx = &stack[ns++];
                *nx = s;
                nx->w = (int32_t)ETO(g, f);
                nx->path[s.plen] = (int32_t)f;
                nx->plen = s.plen + 1;
                nx->dist = s.dist + ELEN(g, f);
                nx->hops = s.hops + 1;
            }
        }
    }
    *cost = best;
    return have;
}

static int reusable(const gl_pt *q, int n, const double *u, const double *us, int nus, const gl_table *old)
{
    int k = 0, keep = 0, i;
    double lim;
    while (k < old->nq && k < n) {
        const gl_pt *a = &old->q[old->nq - 1 - k], *b = &q[n - 1 - k];
        if (a->x != b->x || a->y != b->y || a->z != b->z)
            break;
        k++;
    }
    if (k <= 1)
        return 0;
    lim = u[n - k];
    for (i = 0; i < nus; i++)
        if (us[i] <= lim && py_mod(us[i], STEP_M) == 0)
            keep++;
    if (keep > old->nrows)
        keep = old->nrows;
    return keep >= 3 ? keep : 0;
}

/* second pass: the line passes the node between path edges a and b (row i -> i - 1) and does not turn round there */
static int passes(const nav_graph_t *g, int32_t a, int32_t b, int i, const gl_pt *smp, int ns)
{
    const uint32_t m = ETO(g, a);
    double bd = 0, bz = 0;
    int k, k0 = i - 4 > 1 ? i - 4 : 1, k1 = i + 4 < ns - 1 ? i + 4 : ns - 1;
    if (nav_reverse_edge(g, (uint32_t)a) == b)
        return 0;
    for (k = k0; k <= k1; k++) {
        const gl_pt *p = &smp[k], *q = &smp[k - 1];
        double t, d = nav_point_seg(g->nodes[m].x, g->nodes[m].y, p->x, p->y, q->x, q->y, &t);
        if (k == k0 || d < bd) {
            bd = d;
            bz = p->z + t * (q->z - p->z);
        }
    }
    return bd <= BEND_NODE && fabs(bz - g->nodes[m].z) <= BEND_Z;
}

/* One pass. Returns 1 (x->path / x->spans filled) or 0 = NO MATCH. */
static int match_pass(gl_ctx *x, const gl_pt *q, int n, const gl_table *old, gl_table *tab, double *share, int bend)
{
    const nav_graph_t *g = x->g;
    double *u = x->u, *us = x->us;
    gl_pt *smp = x->smp;
    gl_cand cand[GL_BEAM];
    int ns, keep, i, nc, npath, nspan, best;
    double length;
    from_end(q, n, 2, u);
    ns = sample(q, n, u, STEP_M, 1, us, smp, GL_NS);
    *share = 0;
    if (ns < 0)
        return 0;
    keep = old && old->valid && old->bend == bend ? reusable(q, n, u, us, ns, old) : 0;
    memcpy(tab->q, q, (size_t)n * sizeof *q);
    tab->nq = n;
    tab->bend = bend;
    tab->start[0] = 0;
    if (keep) {
        memcpy(tab->c, old->c, (size_t)old->start[keep] * sizeof *tab->c);
        memcpy(tab->start, old->start, (size_t)(keep + 1) * sizeof *tab->start);
    }
    for (i = keep; i < ns; i++) {
        const gl_pt *a = i ? &smp[i] : &smp[1], *b = i ? &smp[i - 1] : &smp[0];
        const gl_cand *prev = i ? tab->c + tab->start[i - 1] : NULL;
        int nprev = i ? tab->start[i] - tab->start[i - 1] : 0;
        double ds = i ? us[i] - us[i - 1] : 0;
        gl_cand *cur = tab->c + tab->start[i];
        int ncur = 0, k;
        nc = candidates(x, &smp[i], bearing2(a->x, a->y, b->x, b->y), smp[i].z, cand);
        if (bend && prev)
            nc = follow(g, &smp[i], prev, nprev, cand, nc);
        for (k = 0; k < nc; k++) {
            gl_cand r = cand[k];
            double cost;
            int plen = 0;
            if (!prev) {
                cur[ncur++] = r;
                continue;
            }
            if (transition(g, r.e, r.t, prev, nprev, ds, &cost, r.path, &plen)) {
                r.cost = cand[k].cost + cost;
                r.plen = (int16_t)plen;
                cur[ncur++] = r;
            }
        }
        if (!ncur) {
            *share = (double)i / ns;
            return 0;
        }
        tab->start[i + 1] = tab->start[i] + ncur;
    }
    tab->nrows = ns;
    {
        const gl_cand *last = tab->c + tab->start[ns - 1];
        int m = tab->start[ns] - tab->start[ns - 1];
        best = 0;
        for (i = 1; i < m; i++)
            if (cand_less(&last[i], &last[best]))
                best = i;
        x->path[0] = last[best].e;
    }
    npath = 1;
    nspan = 0;
    length = us[ns - 1];
    for (i = ns - 1; i > 0; i--) {
        const gl_cand *row = tab->c + tab->start[i];
        const gl_cand *r = row_find(row, tab->start[i + 1] - tab->start[i], x->path[npath - 1]);
        int k;
        if (!r || npath + r->plen >= GL_NPATH)
            return 0;
        for (k = 1; bend && k < r->plen; k++)
            if (!passes(g, r->path[k - 1], r->path[k], i, smp, ns))
                return 0;
        for (k = 1; k < r->plen; k++) {
            x->path[npath++] = r->path[k];
            x->spans[nspan][0] = length - us[i];
            x->spans[nspan][1] = length - us[i - 1];
            nspan++;
        }
    }
    x->npath = npath;
    tab->valid = 1;
    return 1;
}

/* Only when nothing matches: a second pass for roads that bend more than RADIUS off their straight map edge. */
static int match_line(gl_ctx *x, const gl_pt *q, int n, const gl_table *old, gl_table *tab, double *share)
{
    double second;
    return match_pass(x, q, n, old, tab, share, 0) || match_pass(x, q, n, old, tab, &second, 1);
}

/* ------------------------------------------------------------------ D2 */
int gl_prefix(const gl_pt *old, int nold, const gl_pt *q, int n, gl_pt *out)
{
    const gl_pt p = q[0];
    int j = n - 1, k, i, bi = -1, nb = 0, nf = 0;
    double head, bd = 0, bx = 0, by = 0, dx, dy, total = 0.0;
    gl_pt last;
    if (nold < 2 || n < 2)
        goto same;
    for (k = 1; k < n; k++)
        if (gl_dist2(&q[k], &p) >= 5) { j = k; break; }
    head = bearing2(p.x, p.y, q[j].x, q[j].y);
    for (i = 0; i < nold - 1; i++) {
        const gl_pt *a = &old[i], *b = &old[i + 1];
        double t, d = nav_point_seg(p.x, p.y, a->x, a->y, b->x, b->y, &t);
        if (d <= PREFIX_NEAR && fabs(a->z + t * (b->z - a->z) - p.z) < PREFIX_Z
            && fabs(nav_angdiff(bearing2(a->x, a->y, b->x, b->y), head)) <= 45 && (bi < 0 || d < bd)) {
            bd = d; bi = i;
            bx = a->x + t * (b->x - a->x);
            by = a->y + t * (b->y - a->y);
        }
    }
    if (bi < 0)
        goto same;
    dx = p.x - bx;
    dy = p.y - by;
    k = bi;
    last = p;
    /* back[] is stored from the end of out[] downwards (nearest first), so out[GL_NQ - nb ..] is back[::-1] */
    while (k >= 0 && total < PREFIX_M && nb < GL_NQ - n - 1) {
        gl_pt w;
        double d;
        w.x = old[k].x + dx; w.y = old[k].y + dy; w.z = old[k].z;
        d = gl_dist3(&w, &last);
        if (total + d > PREFIX_M) {
            double f = (PREFIX_M - total) / d;
            w.x = last.x + f * (w.x - last.x);
            w.y = last.y + f * (w.y - last.y);
            w.z = last.z + f * (w.z - last.z);
        }
        total += d;
        out[GL_NQ - 1 - nb] = w;
        nb++;
        last = w;
        k--;
    }
    for (i = GL_NQ - nb; i < GL_NQ; i++)
        if (gl_dist2(&out[i], &p) > 1.0)
            out[nf++] = out[i];
    if (!nf)
        goto same;
    memcpy(out + nf, q, (size_t)n * sizeof *q);
    return nf + n;
same:
    memcpy(out, q, (size_t)n * sizeof *q);
    return n;
}

/* ------------------------------------------------------------------ D4 */
void gl_at(const gl_route *rt, double s, double *x, double *y)
{
    *x = lerp_s(s, rt->c, rt->x, rt->nq);
    *y = lerp_s(s, rt->c, rt->y, rt->nq);
}

double gl_bearing_at(const gl_route *rt, double s0, double s1)
{
    double ax, ay, bx, by;
    gl_at(rt, s0, &ax, &ay);
    gl_at(rt, s1, &bx, &by);
    return bearing2(ax, ay, bx, by);
}

static double heading(const gl_route *rt, double s)
{
    double k = (s - rt->g0) / GRID_M;
    int n = rt->ng - 1, i;
    if (k <= 0) return rt->h[0];
    if (k >= n) return rt->h[n];
    i = (int)k;
    return rt->h[i] + (k - i) * (rt->h[i + 1] - rt->h[i]);
}

double gl_approach(const gl_route *rt, const gl_call *m) { return heading(rt, m->has_cor ? m->c0 : m->s); }

static int find_corners(gl_ctx *x, gl_route *rt)
{
    gl_pt *smp = x->gsmp;
    double *h = rt->h, *dk = rt->dk, *s = rt->gs, length = rt->r.length, e[7];
    int n, i, j, k, nr;
    int (*runs)[2] = x->runs;
    n = sample(rt->q, rt->nq, rt->u, GRID_M, 0, x->gsmp_u, smp, GL_NH);
    if (n < 0)
        return 0;
    for (i = 0; i < n / 2; i++) {
        gl_pt t = smp[i];
        smp[i] = smp[n - 1 - i];
        smp[n - 1 - i] = t;
    }
    if (n < 2) {
        smp[0] = rt->q[0];
        smp[1] = rt->q[rt->nq - 1];
        n = 2;
    }
    rt->ng = n;
    for (i = 0; i < n; i++)
        s[i] = length - GRID_M * (n - 1 - i);
    rt->g0 = s[0];
    /* raw headings in dk[], unwrapped from the end, then smoothed over 7 into h[] */
    for (i = 0; i < n - 1; i++)
        dk[i] = bearing2(smp[i].x, smp[i].y, smp[i + 1].x, smp[i + 1].y);
    dk[n - 1] = dk[n - 2];
    for (i = n - 2; i >= 0; i--)
        dk[i] = dk[i + 1] + nav_angdiff(dk[i + 1], dk[i]);
    for (i = 0; i < n; i++) {
        for (k = 0; k < 7; k++) {
            j = i + k - 3;
            e[k] = dk[j < 0 ? 0 : j > n - 1 ? n - 1 : j];
        }
        h[i] = gl_py_sum(e, 7) / 7;
    }
    for (i = 0; i < n; i++) {
        int a = i + 1 < n - 1 ? i + 1 : n - 1, b = i - 1 > 0 ? i - 1 : 0;
        dk[i] = (h[a] - h[b]) / (GRID_M * (a - b));
    }
    nr = 0;
    i = 0;
    while (i < n) {
        if (fabs(dk[i]) >= KMIN) {
            j = i;
            while (j + 1 < n && fabs(dk[j + 1]) >= KMIN / 2 && dk[j + 1] * dk[i] > 0)
                j++;
            if (nr && s[i] - s[runs[nr - 1][1]] < 10 && dk[i] * dk[runs[nr - 1][0]] > 0)
                runs[nr - 1][1] = j;
            else if (nr < GL_NC) {
                runs[nr][0] = i;
                runs[nr][1] = j;
                nr++;
            }
            i = j + 1;
        } else
            i++;
    }
    rt->nrun = 0;
    for (k = 0; k < nr; k++) {
        int a = runs[k][0] - 2 > 0 ? runs[k][0] - 2 : 0, b = runs[k][1] + 2 < n - 1 ? runs[k][1] + 2 : n - 1;
        if (fabs(h[b] - h[a]) >= 15) {
            rt->run[rt->nrun].s0 = s[a];
            rt->run[rt->nrun].s1 = s[b];
            rt->run[rt->nrun].turn = h[b] - h[a];
            rt->nrun++;
        }
    }
    return 1;
}

static int place_nodes(gl_ctx *x, gl_route *rt)
{
    const nav_graph_t *g = x->g;
    const gl_pt *q = rt->q;
    const int32_t *path = x->path;
    nav_route_t *r = &rt->r;
    double *c2 = rt->c2, last = 0.0;
    int j, i, nq = rt->nq, n, nspan = x->npath - 1;
    if (nspan + 2 > r->cap)
        return 0;
    r->px[0] = q[0].x; r->py[0] = q[0].y; r->pz[0] = q[0].z;
    r->node[0] = -1; r->cum[0] = 0.0;
    n = 1;
    rt->nrev = 0;
    for (j = 0; j < nspan; j++) {
        double s0 = x->spans[j][0], s1 = x->spans[j][1];
        int32_t node = (int32_t)ETO(g, path[j]);
        if (nav_reverse_edge(g, (uint32_t)path[j]) == path[j + 1]) {     /* turns round in the road: no node there */
            double z[3];
            last = py_max(last, (s0 + s1) / 2);
            node = -1;
            /* _lerp(last, c2, coordinate k) for the three coordinates */
            if (last <= c2[0]) {
                z[0] = q[0].x; z[1] = q[0].y; z[2] = q[0].z;
            } else if (last >= c2[nq - 1]) {
                z[0] = q[nq - 1].x; z[1] = q[nq - 1].y; z[2] = q[nq - 1].z;
            } else {
                int k = bisect_right(c2, nq, last);
                double d = c2[k] - c2[k - 1];
                if (d > 0) {
                    double t = (last - c2[k - 1]) / d;
                    z[0] = q[k - 1].x + t * (q[k].x - q[k - 1].x);
                    z[1] = q[k - 1].y + t * (q[k].y - q[k - 1].y);
                    z[2] = q[k - 1].z + t * (q[k].z - q[k - 1].z);
                } else {
                    z[0] = q[k].x; z[1] = q[k].y; z[2] = q[k].z;
                }
            }
            r->px[n] = z[0]; r->py[n] = z[1]; r->pz[n] = z[2];
        } else {
            double lo = py_max(last, s0 - 20), bd = 0, bs = 0;
            int have = 0, a = bisect_right(c2, nq, lo) - 1;
            for (i = a > 0 ? a : 0; i < nq - 1; i++) {
                double t, d, s;
                if (c2[i] > s1 + 20)
                    break;
                d = nav_point_seg(NX(g, node), NY(g, node), q[i].x, q[i].y, q[i + 1].x, q[i + 1].y, &t);
                s = py_min(py_max(lo, c2[i] + t * (c2[i + 1] - c2[i])), s1 + 20);
                if (!have || d < bd) {
                    bd = d; bs = s; have = 1;
                }
            }
            if (have)
                last = py_max(last, bs);
            r->px[n] = NX(g, node); r->py[n] = NY(g, node); r->pz[n] = NZ(g, node);
        }
        r->node[n] = node;
        r->cum[n] = lerp_s(last, c2, rt->c, nq);
        n++;
    }
    r->px[n] = q[nq - 1].x; r->py[n] = q[nq - 1].y; r->pz[n] = q[nq - 1].z;
    r->node[n] = -1;
    r->cum[n] = r->length;
    n++;
    r->n = n;
    for (j = 0; j < x->npath; j++)
        r->seg_edge[j] = (uint32_t)path[j];
    for (i = 0; i < x->npath - 1; i++)
        if (r->node[i + 1] < 0)
            rt->reversed[rt->nrev++] = i + 1;
    return 1;
}

/* ------------------------------------------------------------------ D5 */
static double local_turn(const gl_route *rt, const gl_corner *c, double s)
{
    double lo = py_max(c->s0, s - 15), hi = py_min(c->s1, s + 15);
    return hi > lo ? py_max(0.0, (heading(rt, hi) - heading(rt, lo)) * (c->turn > 0 ? 1 : -1)) : 0.0;
}

static double legs(const gl_route *rt, const gl_corner *c)
{
    static const int ks[2] = {20, 40};
    double worst = 0;
    int i, j;
    for (i = 0; i < 2; i++) {
        double m = 0, ax, ay, bx, by, d;
        for (j = 0; j < 90; j += 5) {
            gl_at(rt, py_max(0, c->s0 - ks[i]), &ax, &ay);
            gl_at(rt, py_min(rt->r.length, c->s1 + j), &bx, &by);
            d = py_hypot(ax - bx, ay - by);
            if (j == 0 || d < m)
                m = d;
        }
        if (i == 0 || m > worst)
            worst = m;
    }
    return worst;
}

/* own[i] = corner index or -1, over the decision nodes */
static void owners(gl_ctx *x, const gl_route *rt, const gl_corner *cor, int ncor)
{
    int i, k;
    for (i = 0; i < rt->r.n; i++)
        x->own[i] = -1;
    for (i = 0; i < x->ndec; i++) {
        int node = x->dec[i], best = -1;
        double s = rt->r.cum[node], bw = 0;
        for (k = 0; k < ncor; k++) {
            const gl_corner *c = &cor[k];
            if (fabs(c->turn) >= 20 && c->s0 - 8 <= s && s <= c->s1 + 8) {
                double w = local_turn(rt, c, s);
                if (best < 0 || w >= bw) {          /* max of (w, k) */
                    bw = w;
                    best = k;
                }
            }
        }
        x->own[node] = best;
    }
}

static int clampi(double v, int n)
{
    double r = rint(v);
    return r < 0 ? 0 : r > n - 1 ? n - 1 : (int)r;
}

static void split_corners(gl_ctx *x, gl_route *rt)
{
    int k, i, n = rt->ng;
    owners(x, rt, rt->run, rt->nrun);
    rt->ncor = 0;
    for (k = 0; k < rt->nrun; k++) {
        const gl_corner *c = &rt->run[k];
        int first = -1, lastb = -1, nbig = 0;
        for (i = 0; i < x->ndec; i++) {
            int node = x->dec[i];
            if (x->own[node] == k && local_turn(rt, c, rt->r.cum[node]) >= 45) {
                if (first < 0) first = node;
                lastb = node;
                nbig++;
            }
        }
        if (nbig > 1 && rt->r.cum[lastb] - rt->r.cum[first] >= 25
            && !(150 <= fabs(c->turn) && fabs(c->turn) <= 230 && legs(rt, c) <= 30)) {
            int i0 = clampi((py_max(rt->r.cum[first], c->s0) - rt->g0) / GRID_M, n);
            int i1 = clampi((py_min(rt->r.cum[lastb], c->s1) - rt->g0) / GRID_M, n);
            int ia = clampi((c->s0 - rt->g0) / GRID_M, n), ib = clampi((c->s1 - rt->g0) / GRID_M, n);
            int m = i0, j, dip;
            double sm, h0, hm, h1, m1 = 0, m2 = 0;
            for (j = i0 + 1; j <= i1; j++)
                if (fabs(rt->dk[j]) < fabs(rt->dk[m]))
                    m = j;
            sm = rt->gs[m];
            h0 = heading(rt, c->s0); hm = heading(rt, sm); h1 = heading(rt, c->s1);
            for (j = ia; j <= m; j++)
                if (j == ia || fabs(rt->dk[j]) > m1)
                    m1 = fabs(rt->dk[j]);
            for (j = m; j <= ib; j++)
                if (j == m || fabs(rt->dk[j]) > m2)
                    m2 = fabs(rt->dk[j]);
            dip = fabs(rt->dk[m]) <= DIP * py_min(m1, m2);
            if (fabs(hm - h0) >= 45 && fabs(h1 - hm) >= 45 && dip && rt->ncor + 2 <= GL_NC) {
                rt->cor[rt->ncor].s0 = c->s0; rt->cor[rt->ncor].s1 = sm; rt->cor[rt->ncor].turn = hm - h0;
                rt->ncor++;
                rt->cor[rt->ncor].s0 = sm; rt->cor[rt->ncor].s1 = c->s1; rt->cor[rt->ncor].turn = h1 - hm;
                rt->ncor++;
                continue;
            }
        }
        if (rt->ncor < GL_NC)
            rt->cor[rt->ncor++] = *c;
    }
}

static void walk(const nav_graph_t *g, uint32_t e, double dist, double *px, double *py)
{
    int guard = 0;
    for (;;) {
        double length = ELEN(g, e), h, bx = 0;
        uint32_t a = EFROM(g, e), b = ETO(g, e), f, best = 0;
        int have = 0;
        if (dist <= length || ++guard > 1000) {
            double fr = length != 0 ? dist / length : 0;
            *px = NX(g, a) + fr * (NX(g, b) - NX(g, a));
            *py = NY(g, a) + fr * (NY(g, b) - NY(g, a));
            return;
        }
        h = nav_edge_bearing(g, e);
        for (f = g->nodes[b].first; f < g->nodes[b].first + g->nodes[b].nout; f++) {
            double d;
            if (!nav_routable(g, f) || ETO(g, f) == a)
                continue;
            d = fabs(nav_angdiff(h, nav_edge_bearing(g, f)));
            if (!have || d < bx) {
                bx = d; best = f; have = 1;
            }
        }
        if (!have) {
            *px = NX(g, b);
            *py = NY(g, b);
            return;
        }
        dist -= length;
        e = best;
    }
}

/* _other_branches: the routable edges of node i that are not the route's way in or out */
static int other_branch(const nav_graph_t *g, const nav_route_t *r, int i, uint32_t e)
{
    int32_t t = (int32_t)ETO(g, e);
    return nav_routable(g, e) && t != r->node[i - 1] && t != r->node[i + 1];
}

static int exit_side(const nav_graph_t *g, const gl_route *rt, int i)
{
    const nav_route_t *r = &rt->r;
    int32_t n = r->node[i];
    double s = r->cum[i], h, px, py, them, bd = 0;
    uint32_t e, best = 0;
    int have = 0;
    h = heading(rt, py_max(0, s - 10));
    for (e = g->nodes[n].first; e < g->nodes[n].first + g->nodes[n].nout; e++) {
        double d;
        if (!other_branch(g, r, i, e))
            continue;
        d = fabs(nav_angdiff(h, nav_edge_bearing(g, e)));
        if (!have || d < bd) {
            bd = d; best = e; have = 1;
        }
    }
    if (!have)
        return NAV_SIDE_NONE;
    walk(g, best, 30, &px, &py);
    them = nav_bearing(px - NX(g, n), py - NY(g, n));
    return nav_angdiff(them, gl_bearing_at(rt, s, s + 30)) > 0 ? NAV_SIDE_LEFT : NAV_SIDE_RIGHT;
}

static double along(const nav_graph_t *g, const gl_route *rt, int i, double dist)
{
    const nav_route_t *r = &rt->r;
    int32_t n = r->node[i];
    int k, ne = r->n - 1;
    for (k = i; k < ne; k++) {
        uint32_t e = r->seg_edge[k];
        double length = ELEN(g, e);
        if (dist <= length || e == r->seg_edge[ne - 1]) {
            double f = length != 0 ? py_min(1, dist / length) : 0;
            uint32_t a = EFROM(g, e), b = ETO(g, e);
            return nav_bearing(NX(g, a) + f * (NX(g, b) - NX(g, a)) - NX(g, n),
                               NY(g, a) + f * (NY(g, b) - NY(g, a)) - NY(g, n));
        }
        dist -= length;
    }
    return 0;
}

static int fork_name(const nav_graph_t *g, const gl_route *rt, int i, int side)
{
    const nav_route_t *r = &rt->r;
    int32_t n = r->node[i];
    int sg = side == NAV_SIDE_LEFT ? 1 : -1, have = 0;
    double ours = along(g, rt, i, 30), h = nav_edge_bearing(g, r->seg_edge[i - 1]), mx = 0, my = 0;
    uint32_t e;
    for (e = g->nodes[n].first; e < g->nodes[n].first + g->nodes[n].nout; e++) {
        double px, py, b, a, c;
        if (!other_branch(g, r, i, e) || nav_is_minor(g, ETO(g, e)))
            continue;
        walk(g, e, 30, &px, &py);
        b = nav_bearing(px - NX(g, n), py - NY(g, n));
        a = nav_angdiff(ours, b) * sg;
        if (fabs(a) < 150) {
            c = nav_angdiff(h, b) * sg;
            if (!have || a < mx || (a == mx && c < my)) {
                mx = a; my = c; have = 1;
            }
        }
    }
    if (!have || mx < 8 || mx > 45 || my >= 60)
        return side;
    return side == NAV_SIDE_LEFT ? NAV_SIDE_RIGHT : NAV_SIDE_LEFT;
}

static int32_t street_after(const gl_route *rt, double b, double nxt)
{
    const int32_t *raw = rt->raw, *names = rt->mw.names;
    double lim = py_max(b + 15, py_min(b + 60, nxt));
    int count = rt->r.n, j, k;
    const double *cum = rt->r.cum;
    for (j = 0; j < count; j++)
        if (raw[j] != NAV_NONE && b - 4 <= cum[j] && cum[j] <= lim) {
            int e = count - 1;
            for (k = j + 1; k < count; k++)
                if (raw[k] != NAV_NONE && raw[k] != raw[j]) { e = k; break; }
            if (cum[e] - py_max(b, cum[j]) >= 45 || e == count - 1)
                return raw[j];
        }
    for (j = 0; j < count; j++)
        if (names[j] != NAV_NONE && b - 4 <= cum[j] && cum[j] < py_min(nxt, b + 150))
            return names[j];
    return NAV_NONE;
}

static gl_call mkcall(int kind, double s, int side, double angle, int32_t from, int32_t to, int32_t node,
                      const gl_corner *cor)
{
    gl_call m;
    memset(&m, 0, sizeof m);
    m.kind = kind; m.s = s; m.side = side; m.angle = angle; m.from = from; m.to = to; m.node = node; m.id = -1;
    m.at = -1; m.own_k = m.own_last = -1; m.own_extra = -1;
    if (cor) {
        m.has_cor = 1;
        m.c0 = cor->s0; m.c1 = cor->s1; m.ct = cor->turn;
    }
    return m;
}

static int has_alt(const nav_graph_t *g, const nav_route_t *r, int i)
{
    int32_t n = r->node[i], prev = i > 0 ? r->node[i - 1] : -1, nxt = i + 1 < r->n ? r->node[i + 1] : -1;
    uint32_t e;
    for (e = g->nodes[n].first; e < g->nodes[n].first + g->nodes[n].nout; e++) {
        int32_t t = (int32_t)ETO(g, e);
        if (t != prev && t != nxt && nav_routable(g, e))
            return 1;
    }
    return 0;
}

static void use_window(gl_ctx *x, const gl_route *rt, double a, double b)
{
    int j;
    for (j = 1; j < rt->r.n - 1; j++)
        if (a - 8 <= rt->r.cum[j] && rt->r.cum[j] <= b + 8)
            x->used[j] = 1;
}

/* No node of the line between a and b carries another street's name. */
static int same_road(const gl_route *rt, double a, double b, int32_t street)
{
    const nav_route_t *r = &rt->r;
    int i;
    for (i = 0; i < r->n; i++)
        if (r->node[i] >= 0 && a <= r->cum[i] && r->cum[i] <= b && rt->raw[i] != NAV_NONE && rt->raw[i] != street)
            return 0;
    return 1;
}

/* Edge e is a road that counts beside ours: not a car park, track or private way, or one with another street's name. */
static int real_road(const nav_graph_t *g, uint32_t e, int32_t street)
{
    const int32_t n = nav_street(g, ETO(g, e));
    return !nav_is_minor(g, ETO(g, e)) || (n != NAV_NONE && n != street);
}

static int one_way(const nav_graph_t *g, uint32_t e)
{
    const int32_t back = nav_reverse_edge(g, e);
    return !(back >= 0 && nav_routable(g, (uint32_t)back));
}

/* The line's road from a to b leads over an unnamed car park, track or private way. */
static int over_drive(const nav_graph_t *g, const gl_route *rt, double a, double b)
{
    const nav_route_t *r = &rt->r;
    int j;
    for (j = 0; j < r->n - 1; j++) {
        const uint32_t e = r->seg_edge[j];
        if (r->cum[j] <= b && r->cum[j + 1] > a && nav_street(g, EFROM(g, e)) == NAV_NONE && nav_is_minor(g, EFROM(g, e))
            && nav_street(g, ETO(g, e)) == NAV_NONE && nav_is_minor(g, ETO(g, e)))
            return 1;
    }
    return 0;
}

/* The line's road from a to b, the way out of a corner (out) or into it: returns whether it is one-way all along; *name =
 * name on all of it, *near = name nearest to the corner: 2 = `street`, 1 = none, 0 = another street's. */
static int side_of(const nav_graph_t *g, const gl_route *rt, double a, double b, int32_t street, int out, int *name, int *near)
{
    const nav_route_t *r = &rt->r;
    int one = 1, k, ne = r->n - 1;
    *name = *near = 1;
    for (k = 0; k < ne; k++) {
        const int j = out ? k : ne - 1 - k;
        uint32_t e;
        int32_t n0, n1;
        int v;
        if (py_min(b, r->cum[j + 1]) - py_max(a, r->cum[j]) <= 2)
            continue;
        e = r->seg_edge[j];
        if (!one_way(g, e))
            one = 0;
        n0 = nav_street(g, EFROM(g, e));
        n1 = nav_street(g, ETO(g, e));
        v = n0 == street || n1 == street ? 2 : n0 != NAV_NONE || n1 != NAV_NONE ? 0 : 1;
        if (*near == 1)
            *near = v;
        *name = !*name || !v ? 0 : v > *name ? v : *name;
    }
    return one;
}

/* The decision node of corner k where the line's edges turn most, the first (last) of those within 10 deg; -1 without one. */
static int bend_node(const gl_ctx *x, const gl_route *rt, int k, int last)
{
    const nav_route_t *r = &rt->r;
    double top = -1;
    int pass, i, at = -1;
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i < x->ndec; i++) {
            const int node = x->dec[i];
            double t;
            if (x->own[node] != k)
                continue;
            t = fabs(nav_angdiff(nav_edge_bearing(x->g, r->seg_edge[node - 1]), nav_edge_bearing(x->g, r->seg_edge[node])));
            if (!pass)
                top = t > top ? t : top;
            else if (t >= top - 10 && (at < 0 || last))
                at = node;
        }
    return at;
}

typedef struct { int32_t v[32]; int n; } gl_names;

static int has_name(const gl_names *s, int32_t v)
{
    int i;
    for (i = 0; i < s->n; i++)
        if (s->v[i] == v)
            return 1;
    return 0;
}

static void add_name(gl_names *s, int32_t v)
{
    if (v != NAV_NONE && s->n < 32 && !has_name(s, v))
        s->v[s->n++] = v;
}

/* The line's road from node index at on (step 1) or back (-1) for far m past the corner, its first edge at least, and not past
 * node index stop (the turn there; -1: none). Returns whether it is one-way for the first 15 m, or all of it; the street names
 * at its nodes but for at and stop: run the one-way part's, all. */
static int way_of(const nav_graph_t *g, const gl_route *rt, int at, int step, double far, int stop, gl_names *run, gl_names *all)
{
    const nav_route_t *r = &rt->r;
    const double s = r->cum[at];
    int one = 1, ok = 1, i = at;
    run->n = all->n = 0;
    while (i != stop && i + step >= 0 && i + step < r->n && (i == at || fabs(r->cum[i] - s) < far - 2)) {
        const uint32_t e = r->seg_edge[step > 0 ? i : i - 1];
        int32_t n;
        if (one && !one_way(g, e)) {
            one = 0;
            ok = !(fabs(r->cum[i] - s) < 15);
        }
        i += step;
        n = nav_street(g, step > 0 ? ETO(g, e) : EFROM(g, e));
        if (i != stop) {
            add_name(all, n);
            if (one)
                add_name(run, n);
        }
    }
    return ok;
}

/* Corner k (150-230 deg, ways in and out <= 30 m apart) leads back onto the road the line came on, by the road map alone and
 * only as far as the turns (>= 45 deg) before and after it, so also right after turning onto that road: the line takes an edge
 * of the way in the other way round; or it turns left (the other side of a divided road is there), and both ways are one-way
 * and share a name, or one of them is and neither has any other name than one and the same. The way in also has the name of
 * the road straight on, unless its own street goes back there too. */
static int back_on(const gl_ctx *x, const gl_route *rt, int k)
{
    const nav_graph_t *g = x->g;
    const nav_route_t *r = &rt->r;
    const gl_corner *cor = rt->cor, *c = &cor[k];
    const int at = bend_node(x, rt, k, 0), ne = r->n - 1;
    int j, i, i1, o1, pre = -1, nxt = -1, again = 0;
    gl_names a1, a, b1, b, on;
    double s, h;
    uint32_t e;
    if (at < 0)
        return 0;
    s = r->cum[at];
    for (j = at; j < ne; j++) {
        int32_t back;
        if (!(c->s1 + UT_SIDE - r->cum[j] > 2) || (back = nav_reverse_edge(g, r->seg_edge[j])) < 0)
            continue;
        for (i = 0; i < at; i++)
            if (r->cum[i + 1] - c->s0 > 2 - UT_SIDE && r->seg_edge[i] == (uint32_t)back)
                return 1;
    }
    for (j = k - 1; j >= 0 && pre < 0; j--)
        if (fabs(cor[j].turn) >= 45)
            pre = j;
    for (j = k + 1; j < rt->ncor && nxt < 0; j++)
        if (fabs(cor[j].turn) >= 45)
            nxt = j;
    i1 = way_of(g, rt, at, -1, s - c->s0 + UT_SIDE, pre < 0 ? -1 : bend_node(x, rt, pre, 0), &a1, &a);
    o1 = way_of(g, rt, at, 1, c->s1 - s + UT_SIDE, nxt < 0 ? -1 : bend_node(x, rt, nxt, 1), &b1, &b);
    if (c->turn < 0 || !(i1 || o1))
        return 0;
    if (!(i1 && o1))
        return a.n == 1 && b.n == 1 && a.v[0] == b.v[0];
    h = heading(rt, py_max(0, s - 15));
    on.n = 0;
    for (e = g->nodes[r->node[at]].first; e < g->nodes[r->node[at]].first + g->nodes[r->node[at]].nout; e++)
        if (other_branch(g, r, at, e)) {
            const double t = fabs(nav_angdiff(h, nav_edge_bearing(g, e)));
            const int32_t n = nav_street(g, ETO(g, e));
            if (t < 30)
                add_name(&on, n);
            again |= t > 135 && n != NAV_NONE && has_name(&a, n);
        }
    for (j = 0; j < b1.n; j++)
        if (has_name(&a1, b1.v[j]) || (!again && has_name(&on, b1.v[j])))
            return 1;
    return 0;
}

/* A way leads on where we turn back: within 90 deg of the line's heading at a leaves a branch of the same street (from
 * 200 m before a on: the turning lane's start) or any real road (from a on). Else the road itself turns back there. */
static int goes_on(const nav_graph_t *g, const gl_route *rt, double a, double b, int32_t street)
{
    const nav_route_t *r = &rt->r;
    double h = heading(rt, a);
    int i;
    for (i = 1; i < r->n - 1; i++) {
        double s = r->cum[i];
        uint32_t e;
        if (r->node[i] < 0 || !(a - UT_LANE <= s && s <= b))
            continue;
        for (e = g->nodes[r->node[i]].first; e < g->nodes[r->node[i]].first + g->nodes[r->node[i]].nout; e++)
            if (other_branch(g, r, i, e) && fabs(nav_angdiff(h, nav_edge_bearing(g, e))) < 90
                && (nav_street(g, ETO(g, e)) == street || (s >= a - 8 && !nav_is_minor(g, ETO(g, e)))))
                return 1;
    }
    return 0;
}

static double next_corner(const gl_route *rt, double b)
{
    double nxt = rt->r.length;
    int i;
    for (i = 0; i < rt->ncor; i++)
        if (rt->cor[i].s0 >= b && rt->cor[i].s0 < nxt)
            nxt = rt->cor[i].s0;
    return nxt;
}

/* The last corner of the U-turn that starts with corner k, or -1 (then the plain turns stay).
 * Tight: one corner of 150-230 deg with the ways in and out <= 30 m apart, no ramp, that leads back onto its own road
 * (back_on); or the name nearest to the corner on both is that street's, or both are one-way and it is none, and no other
 * street follows.
 * Divided road: corners in one sense, <= 60 m apart, together 150-210 deg (one corner: to 230), the ways in and out <= 60 m
 * apart, both one-way and both with that street's name. A turning lane or slip (ramp) may lie on the way if every named node
 * there carries that street's name and the way out is the street itself again. More than 30 m apart, a way must lead on where
 * we turn back, and the turn not lead over a car park or private way. */
static int uturn_run(const gl_ctx *x, const gl_route *rt, int k)
{
    const nav_route_t *r = &rt->r;
    const gl_corner *cor = rt->cor;
    double total = 0.0;
    int m, i;
    for (m = k; m < rt->ncor; m++) {
        int first = -1, last = -1, ramps = 0, i1, iall, inear, o1, oall, onear;
        int32_t nf;
        double leg, len = r->length;
        gl_corner c;
        if (m > k && (cor[m].s0 - cor[m - 1].s1 > UT_GAP || cor[m].turn * cor[k].turn < 0))
            return -1;
        total += cor[m].turn;
        if (fabs(total) > (m == k ? UT_MAX : UT_RUN_MAX))
            return -1;
        for (i = 0; i < x->ndec; i++) {
            int node = x->dec[i];
            if (x->own[node] < k || x->own[node] > m)
                continue;
            if (first < 0) first = node;
            last = node;
            ramps |= rt->mw.ramp[node];
        }
        if (fabs(total) < UT_MIN || first < 0)
            continue;
        c.s0 = cor[k].s0; c.s1 = cor[m].s1; c.turn = total;
        leg = legs(rt, &c);
        if (m == k && leg <= UT_TIGHT && !ramps && back_on(x, rt, k))
            return m;
        nf = nav_mw_name_back(r, rt->mw.names, first);
        if (nf == NAV_NONE || nav_mw_name_ahead(r, rt->mw.names, last) != nf)
            continue;
        if (leg > UT_LEGS || (ramps && (rt->mw.ramp[last] || !same_road(rt, c.s0, c.s1, nf))))
            continue;
        i1 = side_of(x->g, rt, py_max(0, c.s0 - UT_SIDE), py_max(c.s0, UT_END), nf, 0, &iall, &inear);
        o1 = side_of(x->g, rt, py_min(c.s1, len - UT_END), py_min(c.s1 + UT_SIDE, len), nf, 1, &oall, &onear);
        if (i1 && o1 && iall == 2 && oall == 2 && (leg <= UT_TIGHT || (goes_on(x->g, rt, c.s0, c.s1, nf) && !over_drive(x->g, rt, c.s0, c.s1))))
            return m;
        if (m == k && leg <= UT_TIGHT && !ramps && ((inear == 2 && onear == 2) || (i1 && o1 && inear && onear))) {
            const int32_t to = street_after(rt, c.s1, next_corner(rt, c.s1));
            if (to == NAV_NONE || to == nf)
                return m;
        }
    }
    return -1;
}

/* A road's own bend: at none of its junctions the line turns >= 45 deg within +-15 m, and our way on is straighter than
 * every other branch by 25 deg: a real road against the whole bend, a car park or private way at the junction itself. No real
 * road goes on ahead (< 60 deg) at a junction beside it (35 m before to 10 m after) unless our next 40 m are straighter. */
static int own_bend(const nav_graph_t *g, const gl_route *rt, const gl_corner *c, const int *ins, int nins, int32_t street)
{
    const nav_route_t *r = &rt->r;
    double a = heading(rt, c->s0);
    int j, i;
    for (j = 0; j < nins; j++) {
        int32_t n;
        double t, h;
        uint32_t e;
        i = ins[j];
        n = r->node[i];
        t = local_turn(rt, c, r->cum[i]);
        h = heading(rt, py_max(c->s0, r->cum[i] - 15));
        if (t >= OWN_TURN)
            return 0;
        for (e = g->nodes[n].first; e < g->nodes[n].first + g->nodes[n].nout; e++) {
            const int real = real_road(g, e, street);
            if (other_branch(g, r, i, e)
                && !((real ? fabs(c->turn) : t) + OWN_CLEAR < fabs(nav_angdiff(real ? a : h, nav_edge_bearing(g, e)))))
                return 0;
        }
    }
    for (i = 1; i < r->n - 1; i++) {
        const double s = r->cum[i];
        double h, ours;
        uint32_t e;
        int owned = 0;
        if (r->node[i] < 0 || !(c->s0 - 35 <= s && s <= c->s1 + 10))
            continue;
        for (j = 0; j < nins; j++)
            owned |= ins[j] == i;
        if (owned)
            continue;
        h = heading(rt, py_max(0, s - 15));
        ours = fabs(heading(rt, py_min(r->length, s + 40)) - h);
        for (e = g->nodes[r->node[i]].first; e < g->nodes[r->node[i]].first + g->nodes[r->node[i]].nout; e++)
            if (other_branch(g, r, i, e) && real_road(g, e, street)
                && fabs(nav_angdiff(h, nav_edge_bearing(g, e))) < py_min(60, ours))
                return 0;
    }
    return 1;
}

/* D5.2-D5.5: at most one call per corner. x->used = node indexes those corners use up. */
static int corner_calls(gl_ctx *x, gl_route *rt, gl_call *calls)
{
    const nav_graph_t *g = x->g;
    const nav_route_t *r = &rt->r;
    const uint8_t *ramp = rt->mw.ramp;
    int k, n = 0, i, j, last = -1;         /* last: the last corner of the U-turn before */
    int *ins = x->dec + x->ndec;           /* scratch behind dec (dec has room for 2 x cap) */
    owners(x, rt, rt->cor, rt->ncor);
    memset(x->used, 0, (size_t)r->n);
    for (k = 0; k < rt->ncor && n < GL_NM - 2; k++) {
        gl_corner cc = rt->cor[k];
        const gl_corner *c = &cc;
        double a, b, t, nxt, s;
        int nins = 0, rev0 = -1, side, kind, all_ramp, extra = -1, end;
        int32_t nf, ah;
        gl_call m;
        if (k <= last)
            continue;
        end = uturn_run(x, rt, k);
        last = end < 0 ? k : end;
        if (end > k) {
            double turns[64];                       /* corners of >= 15 deg, together <= 210 */
            for (i = k; i <= end; i++)
                turns[i - k] = rt->cor[i].turn;
            cc.s1 = rt->cor[end].s1;
            cc.turn = gl_py_sum(turns, end - k + 1);
        }
        a = c->s0; b = c->s1; t = c->turn;
        for (i = 0; i < x->ndec; i++)
            if (x->own[x->dec[i]] >= k && x->own[x->dec[i]] <= last)
                ins[nins++] = x->dec[i];
        for (i = 0; i < rt->nrev; i++) {
            int v = rt->reversed[i];
            if (a - 20 <= r->cum[v] && r->cum[v] <= b + 20) { rev0 = v; break; }
        }
        if (fabs(t) < 20 || (a < 1 && b < 3))
            continue;
        nxt = next_corner(rt, b);
        side = t > 0 ? NAV_SIDE_LEFT : NAV_SIDE_RIGHT;
        if (rev0 >= 0 && fabs(t) >= 130 && legs(rt, c) <= 30) {       /* turning round in the road: needs no junction */
            m = mkcall(MK_UTURN, a, side, t, nav_mw_name_back(r, rt->mw.names, rev0),
                       nav_mw_name_ahead(r, rt->mw.names, rev0), -1, c);
            m.own_k = k;
            m.own_last = last;
            calls[n++] = m;
            use_window(x, rt, a, b);
            continue;
        }
        if (nins) {
            double top = 0, w;
            for (j = 0; j < nins; j++) {
                w = local_turn(rt, &rt->cor[x->own[ins[j]]], r->cum[ins[j]]);
                if (j == 0 || w > top)
                    top = w;
            }
            i = ins[0];
            for (j = 0; j < nins; j++)
                if (local_turn(rt, &rt->cor[x->own[ins[j]]], r->cum[ins[j]]) >= top - 10) { i = ins[j]; break; }
            s = py_min(py_max(r->cum[i], a), b);
        } else {                                                        /* D5.3: the road changes just before the corner */
            int pre = -1;
            for (j = 0; j < x->ndec; j++)
                if (a - 60 <= r->cum[x->dec[j]] && r->cum[x->dec[j]] < a)
                    pre = x->dec[j];
            if (pre < 0 || x->own[pre] >= 0)
                continue;
            i = pre;
            s = a;
            if (!(nav_mw_name_ahead(r, rt->mw.names, i) != nav_mw_name_back(r, rt->mw.names, i)
                  || (ramp[i] && !ramp[i - 1])))
                continue;
            ins[0] = i;
            nins = 1;
            extra = i;
        }
        nf = nav_mw_name_back(r, rt->mw.names, ins[0]);
        ah = nav_mw_name_ahead(r, rt->mw.names, ins[nins - 1]);
        all_ramp = end < 0;
        for (j = 0; all_ramp && j < nins; j++)
            if (!(ramp[ins[j] - 1] && ramp[ins[j]])) { all_ramp = 0; break; }
        if (all_ramp) {
            int any = 0;
            for (j = 0; j < nins; j++)
                if (has_alt(g, r, ins[j])) { any = 1; break; }
            if (fabs(t) < 45 || !any) {
                for (j = 0; j < nins; j++)
                    x->used[ins[j]] = 1;
                continue;
            }
        }
        kind = fabs(t) >= 45 ? MK_TURN : MK_SLIGHT;
        if (end >= 0)
            kind = MK_UTURN;
        if (kind != MK_UTURN && nf != NAV_NONE && ah == nf) {
            int all = own_bend(g, rt, c, ins, nins, nf);
            if (!all && kind == MK_SLIGHT)
                for (all = 1, j = 0; j < nins; j++)
                    if (!nav_mw_straightest(g, r, ins[j], heading(rt, a), t)) { all = 0; break; }
            if (all) {
                for (j = 0; j < nins; j++)
                    x->used[ins[j]] = 1;
                continue;
            }
        }
        if (kind == MK_SLIGHT && s < r->length - 30)
            side = fork_name(g, rt, i, side);
        m = mkcall(kind, s, side, t, nf, street_after(rt, b, nxt), r->node[i], c);
        m.own_k = k;
        m.own_last = last;
        m.own_extra = extra;
        m.at = i;
        calls[n++] = m;
        use_window(x, rt, a, b);
        for (j = 0; j < nins; j++)
            x->used[ins[j]] = 1;
    }
    return n;
}

static int in_own(const gl_ctx *x, const gl_call *m, int i)
{
    return m->has_cor && ((m->own_k >= 0 && x->own[i] >= m->own_k && x->own[i] <= m->own_last) || m->own_extra == i);
}

static int past(const gl_call *m, double s) { return s > m->c1 + FORK_PAST_END || s > m->s + FORK_PAST_CALL; }

/* D5.6 / D5.7 */
static int node_calls(gl_ctx *x, gl_route *rt, gl_call *calls, int n)
{
    const nav_graph_t *g = x->g;
    const nav_route_t *r = &rt->r;
    const uint8_t *hw = rt->mw.hw, *ramp = rt->mw.ramp;
    const int32_t *names = rt->mw.names;
    gl_call *turns = x->turns;
    int nt_ = n, i, k;
    memcpy(turns, calls, (size_t)n * sizeof *calls);
    memset(x->owned, 0, (size_t)r->n);
    for (k = 0; k < n; k++)
        if (turns[k].at >= 0)
            x->owned[turns[k].at] = 1;
    for (i = 1; i < r->n - 1; i++) {
        double s = r->cum[i];
        int32_t nf, nt;
        int kind = MK_NONE, side = NAV_SIDE_NONE, same = 0, ninside = 0, ut = 0;
        if (r->node[i] < 0 || s < 1 || r->length - s < 1)
            continue;
        nf = nav_mw_name_back(r, names, i);
        nt = nav_mw_name_ahead(r, names, i);
        for (k = 0; k < nt_; k++)
            if (turns[k].c0 - 8 <= s && s <= turns[k].c1 + 30) {
                ninside++;
                ut |= turns[k].kind == MK_UTURN && s <= turns[k].c1 + 8;
            }
        if (ut && hw[i - 1] != hw[i])
            continue;                                             /* the turning lane of a U-turn: no exit, no merge */
        if (hw[i - 1] && !hw[i]) {
            int j = -1;
            kind = MK_EXIT;
            side = exit_side(g, rt, i);
            if (side == NAV_SIDE_NONE)
                side = nav_mw_branch_side(g, r, i, heading(rt, s), 0);
            nt = nav_mw_after_ramp_name(r, names, i, nf);
            for (k = 0; k < nt_; k++)
                if (in_own(x, &turns[k], i)) { j = k; break; }
            if (j >= 0) {
                int c = -1;                     /* the same call in `calls` */
                for (k = 0; k < n; k++)
                    if (calls[k].has_cor && calls[k].c0 == turns[j].c0 && calls[k].c1 == turns[j].c1) { c = k; break; }
                if (turns[j].side == side) {                      /* one call: the corner's kind and side */
                    if (turns[j].to == NAV_NONE) {
                        turns[j].to = nt;
                        if (c >= 0)
                            calls[c].to = nt;
                    }
                    continue;
                }
                if (turns[j].at == i) {                           /* the ramp leaves on the other side than it bends */
                    if (c >= 0) {
                        memmove(&calls[c], &calls[c + 1], (size_t)(n - c - 1) * sizeof *calls);
                        n--;
                    }
                    memmove(&turns[j], &turns[j + 1], (size_t)(nt_ - j - 1) * sizeof *turns);
                    nt_--;
                }
            }
        } else if (hw[i] && !hw[i - 1]) {
            if (ninside)
                continue;
            kind = MK_MERGE;
        } else if (x->owned[i] || (ramp[i - 1] && ramp[i])) {     /* never two calls from one node */
            continue;
        } else {
            int f = nav_mw_fork_side(g, r, i, heading(rt, s), 0, nf, nt, hw[i - 1], hw[i]);
            same = nf != NAV_NONE && nt != NAV_NONE && nf == nt;
            if (same)
                f = nav_mw_fork_side(g, r, i, heading(rt, s), 0, NAV_NONE, nt, hw[i - 1], hw[i]);
            if (ninside) {                                        /* only a fork to the other side, past the corner */
                int ok = f != NAV_SIDE_NONE;
                for (k = 0; ok && k < nt_; k++) {
                    const gl_call *m = &turns[k];
                    if (m->c0 - 8 <= s && s <= m->c1 + 30 && !(m->side != f && past(m, s)))
                        ok = 0;
                }
                if (!ok)
                    continue;
            } else if (x->used[i])
                continue;
            if (f != NAV_SIDE_NONE) {
                kind = MK_SLIGHT;
                side = f;
                nt = same ? NAV_NONE : nt;                        /* never "onto" the street the car is already on */
            } else if (nf != NAV_NONE && nt != NAV_NONE && nf != nt)
                kind = MK_CONTINUE;
        }
        if (kind != MK_NONE && n < GL_NM - 2) {
            calls[n] = mkcall(kind, s, side, 0.0, nf, nt, r->node[i], NULL);
            calls[n].same_name = kind == MK_SLIGHT && same;
            n++;
        }
    }
    return n;
}

static void sort_calls(gl_call *c, int n)       /* stable, by s */
{
    int i, j;
    for (i = 1; i < n; i++) {
        gl_call m = c[i];
        for (j = i; j > 0 && m.s < c[j - 1].s; j--)
            c[j] = c[j - 1];
        c[j] = m;
    }
}

static int thin(const gl_call *calls, int n, gl_call *out)
{
    int i, m = 0;
    for (i = 0; i < n; i++) {
        const gl_call *c = &calls[i];
        while (m) {
            const gl_call *p = &out[m - 1];
            if (p->kind == MK_CONTINUE && c->kind != MK_CONTINUE && c->s - p->s < 60)
                m--;
            else if (p->kind == MK_SLIGHT && !p->has_cor && c->has_cor && c->s - p->s < 30)
                m--;
            else
                break;
        }
        if (m && c->kind == MK_CONTINUE && (c->s - out[m - 1].s < 60 || out[m - 1].to == c->to))
            continue;
        out[m++] = *c;
    }
    return m;
}

/* The call m only leaves its own street for a lane beside it: what goes on ahead (< 60 deg) at its junctions is that same
 * street, by name, and nothing else is. */
static int splits(const gl_ctx *x, const gl_route *rt, const gl_call *m)
{
    const nav_graph_t *g = x->g;
    const nav_route_t *r = &rt->r;
    int i, on = 0;
    for (i = 1; i < r->n - 1; i++) {
        double h;
        uint32_t e;
        if (m->has_cor ? !in_own(x, m, i) : r->node[i] < 0 || r->cum[i] != m->s)
            continue;
        h = heading(rt, py_max(0, r->cum[i] - 15));
        for (e = g->nodes[r->node[i]].first; e < g->nodes[r->node[i]].first + g->nodes[r->node[i]].nout; e++)
            if (other_branch(g, r, i, e) && fabs(nav_angdiff(h, nav_edge_bearing(g, e))) < 60) {
                if (nav_street(g, ETO(g, e)) == m->from)
                    on = 1;
                else if (real_road(g, e, m->from))
                    return 0;
            }
    }
    return on;
}

/* D5.4: the lane that leaves a street only for a U-turn on it is part of the U-turn: a slight or exit <= 200 m before it, to
 * the same side, where the way not taken is that street going on, with nothing but its name in between, is no call. */
static int turning_lanes(const gl_ctx *x, const gl_route *rt, gl_call *calls, int n)
{
    int k, j, m = 0;
    for (k = 0; k < n; k++) {
        const gl_call c = calls[k];
        if (c.kind == MK_SLIGHT || c.kind == MK_EXIT) {
            for (j = k + 1; j < n && calls[j].kind != MK_UTURN; j++)
                ;
            if (j < n && calls[j].s - c.s <= UT_LANE && c.side == calls[j].side && c.from != NAV_NONE
                && c.from == calls[j].from && same_road(rt, c.s, calls[j].s, c.from) && splits(x, rt, &c))
                continue;
        }
        calls[m++] = c;
    }
    return m;
}

static int roundabouts(const nav_graph_t *g, const gl_route *rt, gl_call *calls, int n)
{
    const nav_route_t *r = &rt->r;
    int i, start = -1, last = -1, count = 0, k;
    for (i = 1; i <= r->n - 1; i++) {
        int is = i < r->n - 1 && r->node[i] >= 0 && (g->nodes[r->node[i]].flags & NF_ROUNDABOUT);
        if (is && count && r->cum[i] - r->cum[last] < 120) {
            last = i;
            count++;
            continue;
        }
        if ((is || i == r->n - 1) && count >= 2) {
            double s0 = r->cum[start], s1 = r->cum[last];
            double a = nav_angdiff(0, heading(rt, py_min(r->length, s1 + 20)) - heading(rt, py_max(0, s0 - 20)));
            double aa = fabs(a);
            int kind = aa >= 45 ? MK_TURN : aa >= 20 ? MK_SLIGHT : MK_CONTINUE;
            int side = kind == MK_CONTINUE ? NAV_SIDE_NONE : a > 0 ? NAV_SIDE_LEFT : NAV_SIDE_RIGHT;
            int32_t nf = nav_mw_name_back(r, rt->mw.names, start), nt = nav_mw_name_ahead(r, rt->mw.names, last);
            int m = 0;
            for (k = 0; k < n; k++)
                if (!(s0 - 20 <= calls[k].s && calls[k].s <= s1 + 20))
                    calls[m++] = calls[k];
            n = m;
            if ((kind != MK_CONTINUE || (nf != NAV_NONE && nt != NAV_NONE && nf != nt)) && n < GL_NM - 1)
                calls[n++] = mkcall(kind, s0, side, a, nf, nt, r->node[start], NULL);
            sort_calls(calls, n);
        }
        if (is) {
            start = last = i;
            count = 1;
        }
    }
    return n;
}

static void line_calls(gl_ctx *x, gl_route *rt)
{
    const nav_graph_t *g = x->g;
    nav_route_t *r = &rt->r;
    gl_call *calls = x->tmp2, *out = rt->ms;
    int i, n, m;
    nav_mw_names(g, r, &rt->mw);                          /* mw.names (smoothed), hw, ramp */
    nav_mw_raw_names(g, r, rt->raw);
    x->ndec = 0;
    for (i = 1; i < r->n - 1; i++)
        if (r->node[i] >= 0 && g->deg[r->node[i]] >= 3)
            x->dec[x->ndec++] = i;
    split_corners(x, rt);
    n = corner_calls(x, rt, calls);
    n = node_calls(x, rt, calls, n);
    sort_calls(calls, n);
    n = turning_lanes(x, rt, calls, n);
    for (;;) {
        int k, bad = -1;
        m = thin(calls, n, out);
        m = roundabouts(g, rt, out, m);
        for (i = 0, k = 0; i < m; i++)
            if (out[i].kind == MK_TURN || out[i].kind == MK_UTURN || r->length - out[i].s >= ARRIVE_SWALLOW)
                out[k++] = out[i];
        m = k;
        /* D5.7: a ramp fork under one street name stays only when the line's next call is a merge onto a highway */
        for (i = 0; i < m; i++)
            if (out[i].same_name && (i + 1 >= m || out[i + 1].kind != MK_MERGE))
                bad = i;
        if (bad < 0)
            break;
        for (k = 0; k < n; k++)
            if (calls[k].same_name && calls[k].s == out[bad].s && calls[k].node == out[bad].node)
                break;
        if (k == n)
            break;
        memmove(&calls[k], &calls[k + 1], (size_t)(n - k - 1) * sizeof *calls);
        n--;
    }
    out[m] = mkcall(MK_ARRIVE, r->length, r->arrive_side, 0.0, NAV_NONE, NAV_NONE, -1, NULL);
    m++;
    for (i = 0; i < m; i++)
        out[i].id = i;
    rt->nms = m;
}

int gl_build(gl_ctx *x, const gl_pt *q, int n, int use_old, const double *dest_xy, gl_route *rt, double *share)
{
    gl_table *old = &x->tab[x->cur_tab], *tab = &x->tab[1 - x->cur_tab];
    nav_route_t *r = &rt->r;
    int i;
    tab->valid = 0;
    if (!match_line(x, q, n, use_old ? old : NULL, tab, share))
        return 0;
    x->cur_tab = 1 - x->cur_tab;
    memcpy(rt->q, q, (size_t)n * sizeof *q);
    rt->nq = n;
    from_end(rt->q, n, 2, x->u);
    for (i = 0; i < n; i++)
        rt->c2[i] = x->u[0] - x->u[i];
    from_end(rt->q, n, 3, rt->u);
    r->length = rt->u[0];
    for (i = 0; i < n; i++) {
        rt->c[i] = r->length - rt->u[i];
        rt->x[i] = rt->q[i].x;
        rt->y[i] = rt->q[i].y;
    }
    r->eta = 0;
    if (!place_nodes(x, rt))
        return 0;
    r->arrive_side = NAV_SIDE_NONE;
    if (dest_xy) {                                        /* router._finish's rule on the line's last segment */
        const gl_pt *p = &rt->q[n - 2], *z = &rt->q[n - 1];
        double cross, off;
        if (py_hypot(z->x - p->x, z->y - p->y) < 0.5 && n > 2)
            p = &rt->q[n - 3];
        cross = (z->x - p->x) * (dest_xy[1] - z->y) - (z->y - p->y) * (dest_xy[0] - z->x);
        off = py_hypot(dest_xy[0] - z->x, dest_xy[1] - z->y);
        r->arrive_side = off < 8 ? NAV_SIDE_NONE : cross > 0 ? NAV_SIDE_LEFT : NAV_SIDE_RIGHT;
    }
    if (!find_corners(x, rt))
        return 0;
    line_calls(x, rt);
    return 1;
}

/* ------------------------------------------------------------------ D6 */
static int call_class(int kind)
{
    return kind == MK_UTURN ? 2 : kind == MK_CONTINUE ? 3 : kind == MK_ARRIVE ? 4 : 1;
}

double gl_pair_m(const gl_call *a, const gl_call *b)
{
    return fabs(a->angle) >= 130 && fabs(b->angle) >= 130 ? PAIR_UT : PAIR_M;
}

int gl_may_pair(const gl_call *a, const gl_call *b)
{
    int ut = (a->kind == MK_TURN && b->kind == MK_UTURN) || (a->kind == MK_UTURN && b->kind == MK_TURN);
    if (call_class(a->kind) != call_class(b->kind) && !(fabs(a->angle) >= 130 && fabs(b->angle) >= 130 && ut))
        return 0;
    return a->side == b->side || a->kind == MK_ARRIVE || b->kind == MK_ARRIVE || a->kind == MK_MERGE
        || b->kind == MK_MERGE;
}

static int found_less(const gl_found *p, const gl_found *q)
{
    if (p->d != q->d) return p->d < q->d;
    if (p->b != q->b) return p->b < q->b;
    return p->a < q->a;
}

/* round(v, 1) as CPython does it: the nearest 1-decimal string of the exact binary value */
static double round1(double v)
{
    char buf[64];
    snprintf(buf, sizeof buf, "%.1f", v);
    return strtod(buf, NULL);
}

void gl_pair(gl_ctx *x, const gl_route *old, double s_old, const gl_route *neu, double s_new, int *map)
{
    gl_found *found = x->found;
    uint8_t *taken = x->taken;
    int n = 0, i, j, k;
    for (i = 0; i < old->nms; i++)
        map[i] = -1;
    for (i = 0; i < old->nms; i++) {
        const gl_call *a = &old->ms[i];
        double da = a->s - s_old;
        if (da < -PAIR_BEHIND)
            continue;
        for (j = 0; j < neu->nms; j++) {
            const gl_call *b = &neu->ms[j];
            double d = 0.0;
            gl_found f;
            if (!gl_may_pair(a, b) || fabs(b->s - s_new - da) > py_max(PAIR_AHEAD, 0.2 * da))
                continue;
            if (a->kind != MK_ARRIVE) {
                double ax, ay, bx, by;
                gl_at(old, a->s, &ax, &ay);
                gl_at(neu, b->s, &bx, &by);
                d = py_hypot(ax - bx, ay - by);
            }
            if (d <= gl_pair_m(a, b) && n < NFOUND) {
                f.d = round1(d); f.b = b->id; f.a = a->id;
                for (k = n; k > 0 && found_less(&f, &found[k - 1]); k--)
                    found[k] = found[k - 1];
                found[k] = f;
                n++;
            }
        }
    }
    memset(taken, 0, GL_NM);
    for (i = 0; i < n; i++) {
        int a = found[i].a, b = found[i].b, cross = 0;
        if (map[a] >= 0 || taken[b])
            continue;
        for (k = 0; k < old->nms; k++)
            if (map[k] >= 0 && (double)(k - a) * (map[k] - b) < 0) { cross = 1; break; }
        if (cross)
            continue;
        map[a] = b;
        taken[b] = 1;
    }
}

/* ------------------------------------------------------------------ allocation */
#define A(p, n) (((p) = NAV_MALLOC((size_t)(n) * sizeof *(p))) != NULL)
int gl_route_init(gl_route *r)
{
    int ok = 1;
    memset(r, 0, sizeof *r);
    ok &= nav_route_alloc(&r->r, GL_NPATH + 2, NULL) == 0;
    ok &= nav_mwork_init(&r->mw, GL_NPATH + 2) == 0;
    ok &= A(r->q, GL_NQ);
    ok &= A(r->c2, GL_NQ);
    ok &= A(r->c, GL_NQ);
    ok &= A(r->u, GL_NQ);
    ok &= A(r->x, GL_NQ);
    ok &= A(r->y, GL_NQ);
    ok &= A(r->h, GL_NH);
    ok &= A(r->dk, GL_NH);
    ok &= A(r->gs, GL_NH);
    ok &= A(r->run, GL_NC);
    ok &= A(r->cor, GL_NC);
    ok &= A(r->reversed, GL_NPATH);
    ok &= A(r->ms, GL_NM);
    ok &= A(r->raw, GL_NPATH + 2);
    return ok ? 0 : -1;
}

gl_ctx *gl_new(const nav_graph_t *g)
{
    gl_ctx *x = NAV_MALLOC(sizeof *x);
    int i, ok = 1;
    if (!x)
        return NULL;
    memset(x, 0, sizeof *x);
    x->g = g;
    for (i = 0; i < 2; i++) {
        gl_table *t = &x->tab[i];
        ok &= A(t->q, GL_NQ);
        ok &= A(t->start, GL_NS + 1);
        ok &= A(t->c, (size_t)GL_NS * GL_BEAM);
    }
    ok &= A(x->u, GL_NQ);
    ok &= A(x->us, GL_NS);
    ok &= A(x->smp, GL_NS);
    ok &= A(x->gsmp_u, GL_NH);
    ok &= A(x->gsmp, GL_NH);
    ok &= A(x->path, GL_NPATH);
    ok &= A(x->spans, GL_NPATH);
    ok &= A(x->seen, g->n_edges);
    ok &= A(x->dec, 2 * (GL_NPATH + 2));
    ok &= A(x->own, GL_NPATH + 2);
    ok &= A(x->used, GL_NPATH + 2);
    ok &= A(x->owned, GL_NPATH + 2);
    ok &= A(x->taken, GL_NM);
    ok &= A(x->tmp, GL_NM);
    ok &= A(x->tmp2, GL_NM);
    ok &= A(x->turns, GL_NM);
    x->found = NAV_MALLOC(NFOUND * sizeof(gl_found));
    ok &= x->found != NULL;
    ok &= A(x->runs, GL_NC);
    if (!ok)
        return NULL;
    memset(x->seen, 0, g->n_edges * sizeof *x->seen);
    return x;
}
