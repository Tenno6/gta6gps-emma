/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* sentences.h -- the sentence selector of census/stage8/nav8.py (class Sentences) over the Emma manifests. */
#ifndef SENTENCES_H
#define SENTENCES_H
#include "gameline.h"

typedef struct { const char *id, *text; double seconds; } st_clip;
extern const st_clip st_clips[];
extern const int st_nclips;

enum { FB_NONE = 0, FB_MISSING, FB_UNNAMED };

typedef struct {
    int n;                      /* 0 = None */
    const st_clip *part[3];
    double dur;
    int rung_ft;                /* -1 = None */
    int fb;                     /* FB_* */
    int32_t fb_street;
    int shortv;                 /* 0, or variant 1..3 */
} st_sent;

int st_check(void);                                             /* every fixed clip id present: 1 */
void st_now(const nav_graph_t *g, const gl_call *m, const gl_call *then_m, st_sent *out, int *then_chosen);
int st_prefixed(const nav_graph_t *g, const gl_call *m, int rung_ft, double d_m, st_sent *out);  /* spoken ft, -1 */
int st_cont(double d_m, st_sent *out);                          /* ft, -1 = none */
int st_approach(int side, double d_m, st_sent *out);
/* business: its clip id; certain: the destination is its map icon, else a place outline with a line of its own goes first */
void st_arrived(const char *business, int certain, const char *place, st_sent *out);
/* C24 (g)15/(g)20: a shorter now variant that ends >= 0.5 s before the turn; 0 = none */
int st_shorter(const gl_call *m, const st_sent *ph, double d_start, double v, st_sent *out);
int st_has_then(const st_sent *ph);
int st_floor_turn(double dist_m);                               /* TURN_LADDER_FT floor, -1 */

#endif
