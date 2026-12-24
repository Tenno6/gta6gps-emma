/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* gameline.h -- C port of census/stage8/gameline.py (713ef1bd): the geometry half (D2-D6). LineNavigator is in linebrain.c.
 * Everything is allocated by gl_new(); nothing here allocates afterwards. */
#ifndef GAMELINE_H
#define GAMELINE_H
#include "router.h"
#include "maneuvers.h"

#define GL_FT 0.3048
#define GL_NQ 8192          /* line points (the game gives <= 4096, the D2 prefix adds a few) */
#define GL_NS 4096          /* 10 m samples: 40 km of line */
#define GL_NPATH 8192       /* matched edges */
#define GL_NH 32768         /* 2 m heading grid: 65 km */
#define GL_NC 2048          /* corners */
#define GL_NM 1024          /* calls */
#define GL_BEAM 40

typedef struct { double x, y, z; } gl_pt;

typedef struct {
    int kind;                       /* MK_* */
    double s;
    int side;                       /* NAV_SIDE_* */
    double angle;
    int32_t from, to, node;         /* streets are name ids, NAV_NONE */
    int id;
    int has_cor;                    /* a corner call */
    double c0, c1, ct;
    int own_k, own_last, own_extra, at;     /* m.own = decision nodes owned by corners own_k .. own_last, or node own_extra;
                                             * at = m.at or -1 */
    int same_name;
} gl_call;

typedef struct { double s0, s1, turn; } gl_corner;

typedef struct {
    nav_route_t r;                  /* pts = line start, one per passed node, line end; cum = distance along the line */
    int nq;
    gl_pt *q;                       /* the line */
    double *c2, *c, *u, *x, *y;
    int ng;
    double *h, *dk, *gs, g0;        /* smoothed heading, turn rate, s of the 2 m grid */
    int nrun, ncor;
    gl_corner *run, *cor;
    int *reversed, nrev;
    int nms;
    gl_call *ms;
    nav_mwork_t mw;                 /* names, hw, ramp */
    int32_t *raw;
} gl_route;

typedef struct { int32_t e; int16_t plen; int32_t path[7]; double cost, t; } gl_cand;

typedef struct {                    /* D3 rows of one line */
    int valid, nq, nrows, bend;     /* bend: made by the second pass */
    gl_pt *q;
    int *start;                     /* nrows + 1 */
    gl_cand *c;
} gl_table;

typedef struct {
    const nav_graph_t *g;
    gl_table tab[2];
    int cur_tab;                    /* the table of the last successful match */
    /* scratch */
    double *u, *us, *gsmp_u;
    gl_pt *smp, *gsmp;
    int32_t *path;
    int npath;
    double (*spans)[2];
    uint32_t *seen, seen_gen;
    int *dec, ndec, *own;
    uint8_t *used, *owned, *taken;
    gl_call *tmp, *tmp2, *turns;
    void *found;
    int (*runs)[2];
} gl_ctx;

gl_ctx *gl_new(const nav_graph_t *g);
int gl_route_init(gl_route *rt);
/* prefix(): out (GL_NQ) = up to 200 m of the old line + new, or new. Returns the count. */
int gl_prefix(const gl_pt *old, int nold, const gl_pt *q, int n, gl_pt *out);
/* match_line + LineRoute + line_calls into *rt. use_old: reuse the last successful table. Returns 1, or 0 = NO MATCH
 * (*share = part matched). */
int gl_build(gl_ctx *x, const gl_pt *q, int n, int use_old, const double *dest_xy, gl_route *rt, double *share);
void gl_at(const gl_route *rt, double s, double *x, double *y);
double gl_bearing_at(const gl_route *rt, double s0, double s1);
double gl_approach(const gl_route *rt, const gl_call *m);   /* the line's heading where the corner of m starts */
/* D6: map[old id] = new id or -1 */
void gl_pair(gl_ctx *x, const gl_route *old, double s_old, const gl_route *neu, double s_new, int *map);
int gl_may_pair(const gl_call *a, const gl_call *b);        /* same class and side */
double gl_pair_m(const gl_call *a, const gl_call *b);       /* how far apart in the world they may lie */
double gl_dist2(const gl_pt *a, const gl_pt *b);
double gl_dist3(const gl_pt *a, const gl_pt *b);
double gl_py_sum(const double *v, int n);

#endif
