/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* Map matcher: position + heading + z -> directed edge, with hysteresis (navproto/matcher.py). */
#ifndef MATCHER_H
#define MATCHER_H
#include "navgraph.h"

typedef struct {
    int valid;
    uint32_t edge;
    double t, dist, score;
} nav_match_t;

typedef struct {
    const nav_graph_t *g;
    nav_match_t cur;
    int32_t pending;     /* -1 = none */
    int pending_n;
} nav_matcher_t;

void nav_matcher_init(nav_matcher_t *m, const nav_graph_t *g);
/* z = NaN when unknown. Returns the match (valid = 0 when no road within RADIUS). */
nav_match_t nav_matcher_update(nav_matcher_t *m, double x, double y, double z, double heading);
nav_match_t nav_matcher_score(const nav_graph_t *g, uint32_t e, double x, double y, double z, double heading);
/* Street name id of the matched edge (either end), or NAV_NONE. */
int nav_matcher_street(const nav_matcher_t *m);

#endif
