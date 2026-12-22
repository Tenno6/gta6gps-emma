/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* Road graph over a navgraph.bin image (layout: navproto/build_cache.py), plus a bucket grid. */
#ifndef NAVGRAPH_H
#define NAVGRAPH_H
#include "nav_common.h"

/* Node flags (build_cache.py NF) */
#define NF_JUNCTION    (1u << 0)
#define NF_HWY_SLIP    (1u << 1)
#define NF_HWY_EXIT    (1u << 2)
#define NF_NOGPS       (1u << 3)
#define NF_NOTHROUGH   (1u << 4)
#define NF_WATER       (1u << 5)
#define NF_ROUNDABOUT  (1u << 6)
#define NF_AVOIDGPS    (1u << 7)
#define NF_RUNWAY      (1u << 15)
#define NF_INVALID_POS (1u << 31)
/* Edge flags */
#define EF_LEGAL 1u
#define EF_BOTHWAYS_GPS 2u
#define EF_DEADEND 4u
#define EF_TWOWAY 8u

#define NAV_GRID 50.0

/* Class bits in nav_graph_t.cls */
#define CLS_BAD 1u
#define CLS_MINOR 2u
#define CLS_HIGHWAY 4u

typedef struct {            /* 28 bytes, little-endian, as written by build_cache.py */
    float x, y, z;
    uint16_t name;          /* 0xFFFF = none */
    uint8_t rclass, mph;
    uint32_t flags, first, nout;
} nav_node_t;

typedef struct {            /* 12 bytes */
    uint32_t to;
    float len;
    uint8_t lanes, flags;
    uint16_t pad;
} nav_edge_t;

typedef struct {
    const nav_node_t *nodes;     /* point into the caller's buffer (zero copy) */
    const nav_edge_t *edges;
    uint32_t n_nodes, n_edges, n_names, n_classes;
    const char **name_ptr;       /* not NUL-terminated: use name_len */
    uint16_t *name_len;
    uint8_t cls[256];            /* CLS_* per road class id */
    uint32_t *efrom;             /* from-node per edge */
    uint8_t *deg;                /* distinct drivable neighbours per node */
    int gx0, gy0, gw, gh;        /* grid cell range */
    uint32_t *cell_start;        /* gw*gh+1 */
    uint32_t *cell_edges;
    size_t alloc_bytes;
} nav_graph_t;

/* buf must stay alive and be 4-byte aligned. Returns 0 or a negative error. */
int nav_graph_init(nav_graph_t *g, const void *buf, size_t size);
void nav_graph_free(nav_graph_t *g);
const char *nav_graph_error(int err);

static inline double NX(const nav_graph_t *g, uint32_t n) { return (double)g->nodes[n].x; }
static inline double NY(const nav_graph_t *g, uint32_t n) { return (double)g->nodes[n].y; }
static inline double NZ(const nav_graph_t *g, uint32_t n) { return (double)g->nodes[n].z; }
static inline uint32_t ETO(const nav_graph_t *g, uint32_t e) { return g->edges[e].to; }
static inline uint32_t EFROM(const nav_graph_t *g, uint32_t e) { return g->efrom[e]; }
static inline double ELEN(const nav_graph_t *g, uint32_t e) { return (double)g->edges[e].len; }

static inline double nav_edge_bearing(const nav_graph_t *g, uint32_t e)
{
    uint32_t a = g->efrom[e], b = g->edges[e].to;
    return nav_bearing(NX(g, b) - NX(g, a), NY(g, b) - NY(g, a));
}

static inline int nav_node_ok(const nav_graph_t *g, uint32_t n)
{
    const nav_node_t *nd = &g->nodes[n];
    return !(nd->flags & (NF_INVALID_POS | NF_WATER | NF_RUNWAY)) && !(g->cls[nd->rclass] & CLS_BAD);
}

static inline int nav_routable(const nav_graph_t *g, uint32_t e)
{
    uint32_t a = g->efrom[e], b = g->edges[e].to;
    return (g->edges[e].flags & EF_LEGAL) && nav_node_ok(g, a) && nav_node_ok(g, b)
        && !(g->nodes[b].flags & NF_NOGPS);
}

static inline int nav_is_highway(const nav_graph_t *g, uint32_t n)
{
    return (g->cls[g->nodes[n].rclass] & CLS_HIGHWAY) != 0;
}

static inline int nav_is_minor(const nav_graph_t *g, uint32_t n)
{
    return (g->cls[g->nodes[n].rclass] & CLS_MINOR) != 0;
}

/* Street name id of a node, or NAV_NONE. */
static inline int nav_street(const nav_graph_t *g, uint32_t n)
{
    return g->nodes[n].name == 0xFFFF ? NAV_NONE : (int)g->nodes[n].name;
}

static inline double nav_speed_ms(const nav_graph_t *g, uint32_t n)
{
    unsigned m = g->nodes[n].mph;
    return (double)(m > 5 ? m : 5) * 0.44704;
}

/* The opposite half-edge b->a, or -1. */
int32_t nav_reverse_edge(const nav_graph_t *g, uint32_t e);

/* Distance from (x,y) to edge e; *t = parameter of the closest point. */
static inline double nav_project(const nav_graph_t *g, uint32_t e, double x, double y, double *t)
{
    uint32_t a = g->efrom[e], b = g->edges[e].to;
    return nav_point_seg(x, y, NX(g, a), NY(g, a), NX(g, b), NY(g, b), t);
}

static inline double nav_edge_z(const nav_graph_t *g, uint32_t e, double t)
{
    uint32_t a = g->efrom[e], b = g->edges[e].to;
    return NZ(g, a) + (NZ(g, b) - NZ(g, a)) * t;
}

/* Iterate the edges in the grid cells covering a square of half-size r around (x, y), in the same
 * order as navgraph.Graph.edges_near but WITHOUT de-duplication (an edge spanning several cells is
 * visited once per cell). Every caller takes a strict-< argmin, for which duplicates are harmless. */
typedef struct {
    const nav_graph_t *g;
    int gx, gy, gx1, gy0, gy1;
    uint32_t i, iend;
} nav_near_it;

void nav_near_begin(nav_near_it *it, const nav_graph_t *g, double x, double y, double r);
int nav_near_next(nav_near_it *it, uint32_t *e);

#endif
