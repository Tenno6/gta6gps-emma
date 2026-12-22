/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* Maneuver builder: Route -> driver instructions (navproto/maneuvers.py). */
#ifndef MANEUVERS_H
#define MANEUVERS_H
#include "router.h"

enum {
    MK_NONE = 0, MK_STRAIGHT, MK_DEPART, MK_TURN, MK_SLIGHT, MK_UTURN, MK_EXIT, MK_MERGE,
    MK_CONTINUE, MK_ARRIVE
};

/* Street references: NAV_NONE, a street name id, or (id | NAV_STREET_RAMP) = "the <name> ramp". */
#define NAV_STREET_RAMP 0x10000

typedef struct {
    int kind;
    double s;               /* distance along the route (m) */
    int side;               /* NAV_SIDE_* */
    double angle;           /* signed turn angle (deg, + = left) */
    int32_t street_from, street_to;
    int32_t node;
    int id;
} nav_maneuver_t;

/* Cluster state of the last cluster in nav_build_maneuvers (C24 (g)5/(g)14); one per ms entry, same
 * fields as maneuvers.py _Cluster. */
typedef struct {
    double s0;              /* first member's s (in-bearing anchor) */
    double run_s;           /* V3's running cluster s (an exit/merge cluster keeps it) */
    double s_last;          /* last JOINED member's s (merge-distance gap) */
    double strong_a, strong_s;  /* strongest decision member: |angle| (-1 = none yet), s */
    int32_t strong_node;
    int turn_l, turn_r;     /* decision-turn members seen on each side */
    int has_dir;            /* holds a turn, slight or U-turn member */
    int lone_cont;          /* the cluster is one non-decision continue */
    int em_kind, em_side;   /* the exit/merge member (MK_NONE = none) */
    double em_s;
    int32_t em_node;
} nav_mcl_t;

typedef struct {
    int cap;
    nav_mcl_t *cl;
    int32_t *names, *run_name, *run_i0, *run_i1;
    uint8_t *hw, *ramp;
    double *seglen;
    size_t alloc_bytes;
} nav_mwork_t;

int nav_mwork_init(nav_mwork_t *w, int cap);
void nav_mwork_free(nav_mwork_t *w);

/* Fills ms (capacity = route cap); returns the number of maneuvers (>= 1: the arrival). */
int nav_build_maneuvers(const nav_graph_t *g, const nav_route_t *r, nav_mwork_t *w, nav_maneuver_t *ms);

const char *nav_kind_name(int kind);

/* shared with gameline.c */
void nav_mw_names(const nav_graph_t *g, const nav_route_t *r, nav_mwork_t *w);
void nav_mw_raw_names(const nav_graph_t *g, const nav_route_t *r, int32_t *out);
int32_t nav_mw_name_back(const nav_route_t *r, const int32_t *names, int i);
int32_t nav_mw_name_ahead(const nav_route_t *r, const int32_t *names, int i);
int32_t nav_mw_after_ramp_name(const nav_route_t *r, const int32_t *names, int i, int32_t hname);
int nav_mw_straightest(const nav_graph_t *g, const nav_route_t *r, int i, double a_in, double a);
int nav_mw_branch_side(const nav_graph_t *g, const nav_route_t *r, int i, double a_in, double a);
int nav_mw_fork_side(const nav_graph_t *g, const nav_route_t *r, int i, double a_in, double a, int32_t nfrom,
                     int32_t nto, int hw_in, int hw_out);

#endif
