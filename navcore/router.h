/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* Router: destination snapping, edge-based A* with turn costs, Route polyline (navproto/router.py). */
#ifndef ROUTER_H
#define ROUTER_H
#include "navgraph.h"

#define NAV_SIDE_NONE 0
#define NAV_SIDE_LEFT 1
#define NAV_SIDE_RIGHT 2

typedef struct {
    double x, y;
    int place;              /* index into the place table (nav_place_*), or -1 */
} nav_dest_t;

typedef struct {
    int cap;                /* max points */
    int n;                  /* points; segments = n - 1 */
    double *px, *py, *pz, *cum;
    int32_t *node;          /* graph node at pts[i], -1 for projected start / end points */
    uint32_t *seg_edge;     /* directed edge of segment i -> i+1 */
    double length, eta;
    int arrive_side;        /* NAV_SIDE_* */
    double dest_offset;
} nav_route_t;

typedef struct {
    const nav_graph_t *g;
    uint32_t n;             /* n_edges + 2 goal slots */
    double *gval, *fkey;
    int32_t *parent;
    uint32_t *stamp, gen;
    int32_t *hpos;
    uint32_t *heap;
    uint32_t heap_n;
    uint32_t *path;         /* scratch, route cap */
    int path_cap;
    int32_t tgt_edge[2];
    double tgt_t[2];
    int n_tgt;
    uint32_t settled, max_heap;   /* stats of the last search */
    size_t alloc_bytes;
} nav_router_t;

#define NAV_ERR_NOMEM (-10)
#define NAV_ERR_NOSNAP (-11)
#define NAV_ERR_NOROUTE (-12)
#define NAV_ERR_TOOLONG (-13)

int nav_route_alloc(nav_route_t *r, int cap, size_t *bytes);
void nav_route_free(nav_route_t *r);
int nav_router_init(nav_router_t *rt, const nav_graph_t *g, int route_cap);
void nav_router_free(nav_router_t *rt);

/* A* from a matched (edge, t) to dest; fills *out (only touched on success). */
int nav_router_route(nav_router_t *rt, uint32_t start_edge, double start_t, const nav_dest_t *dest,
                     nav_route_t *out);

void nav_route_point_at(const nav_route_t *r, double s, double *x, double *y);
double nav_route_bearing_at(const nav_route_t *r, double s0, double s1);
/* Project a position onto the route near s_prev (heading NaN = unknown). */
void nav_route_locate(const nav_route_t *r, double x, double y, double heading, double s_prev,
                      double *s, double *dist, double *hd);
double nav_angle_cost(double a);

#endif
