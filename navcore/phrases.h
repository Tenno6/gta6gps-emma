/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* Phrase library: intended text for every callout + the real game clip that plays for it
 * (navproto/phrases.py). The clip index is the static table in clip_table.c (generated). */
#ifndef PHRASES_H
#define PHRASES_H
#include "maneuvers.h"

#define NAV_FT 0.3048
#define NAV_MI 1609.344
#define NAV_TEXT_MAX 192

enum { CK_TURN = 1, CK_SLIGHT, CK_UTURN, CK_RETURN, CK_THEN, CK_EXIT, CK_CONTINUE, CK_ARRIVE_IN, CK_ARRIVED,
       CK_STATUS };
enum { ST_STARTING = 0, ST_RECALCULATING, ST_CALCULATING, ST_SIGNAL_LOST, ST_SIGNAL_ESTABLISHED,
       ST_SIGNAL_REESTABLISHED };

typedef struct {
    const char *file;       /* clip name (catalogue "file" column) */
    const char *text;       /* what the clip says */
    double seconds;
} nav_clip_t;

typedef struct {
    int kind;               /* CK_* */
    int a;                  /* CK_THEN: first maneuver (MK_TURN / MK_EXIT); CK_STATUS: ST_* */
    int side, side2;
    int ft;                 /* ladder step, -1 = none */
    int clip;
} nav_clip_key_t;

typedef struct {
    const char *text;
    int clip;               /* "You have arrived at <place>" clip or -1 */
    double bbox[4];         /* x0, y0, x1, y1 */
    double center[2];       /* bbox centre (destination point for a place) */
    int poly0, npoly;
} nav_place_t;

typedef struct { int v0, nv; } nav_poly_t;

extern const nav_clip_t nav_clips[];
extern const int nav_n_clips;
extern const nav_clip_key_t nav_clip_keys[];
extern const int nav_n_clip_keys;
extern const nav_place_t nav_places[];
extern const int nav_n_places;
extern const nav_poly_t nav_polys[];
extern const double nav_poly_verts[][2];

typedef struct {
    char text[NAV_TEXT_MAX];   /* full intended text (street names included) */
    int clip;                  /* index into nav_clips, -1 = no clip (logged only) */
} nav_phrase_t;

/* Names for text: street ids resolve through the graph name table. */
typedef struct {
    const nav_graph_t *g;
} nav_phr_ctx_t;

void nav_app(char *buf, size_t n, const char *s);
int nav_clip_get(int kind, int a, int side, int side2, int ft);
const char *nav_side_name(int side);          /* "left" / "right" / NULL */
int nav_street_str(const nav_graph_t *g, int32_t st, char *buf, size_t n);   /* "None" for NAV_NONE */
int nav_ft_words(int ft, char *buf, size_t n);
int nav_round_ladder_nearest(double dist_m, const int *ladder, int n);
int nav_round_ladder_floor(double dist_m, const int *ladder, int n);   /* -1 = None */
int nav_place_at(double x, double y);        /* smallest LOCATION outline containing (x, y), or -1 */

extern const int NAV_TURN_LADDER[11];
extern const int NAV_CONTINUE_LADDER[10];
extern const int NAV_ARRIVE_LADDER[3];

void nav_phr_maneuver_core(const nav_graph_t *g, const nav_maneuver_t *m, char *buf, size_t n);
int nav_phr_prepare(const nav_graph_t *g, const nav_maneuver_t *m, double dist_m, const nav_maneuver_t *then_m,
                    nav_phrase_t *out);
void nav_phr_now(const nav_graph_t *g, const nav_maneuver_t *m, const nav_maneuver_t *then_m, nav_phrase_t *out);
int nav_phr_cont(const nav_graph_t *g, int32_t street, double dist_m, nav_phrase_t *out);
int nav_phr_arrive_in(int side, double dist_m, nav_phrase_t *out);
void nav_phr_arrived(int place, int side, nav_phrase_t *out);
void nav_phr_status(int status, nav_phrase_t *out);
void nav_maneuver_describe(const nav_graph_t *g, const nav_maneuver_t *m, char *buf, size_t n);

#endif
