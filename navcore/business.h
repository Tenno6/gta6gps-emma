/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* business.h -- which business, and which place of the map, a destination is at (SPEC-9 14). The table (businesses.bin) is built on
 * the console by census/stage9/bizgen.c from the player's own game files; compiled in are only the name hashes and their clips. */
#ifndef BUSINESS_H
#define BUSINESS_H
#include <stddef.h>
#include <stdint.h>

#define BIZ_FT       0.3048
#define BIZ_TIE      (5 * BIZ_FT)       /* two names this close are equally near */
#define BIZ_NO_OWNER 0xFFFFFFFFu
#define BIZ_MAX      2048               /* today 849 businesses and 845 icons */
#define BIZ_HEAD     24
#define BIZ_REC      16
#define BIZ_ICON     12
#define BIZ_PART     12
#define BIZ_VERT     8
#define BIZ_PARTS    1024               /* today 65 */
#define BIZ_VERTS    16384              /* today 909 */
#define BIZ_UNIT     10.0               /* outline points are whole tenths of a metre */

typedef struct { uint32_t hash; const char *clip; } biz_name_t;
extern const biz_name_t biz_names[];                            /* sorted by hash */
extern const int biz_n_names;
const biz_name_t *biz_find(uint32_t hash);

/* little-endian: "EMBZ", u32 version 2, u32 businesses, u32 icons, u32 outline parts, u32 points; businesses x {u32 name hash, f32 x, f32 y, u32 kind (0 = a name of
 * the map, 1 = only a shop record has it)}; icons x {f32 x, f32 y, u32 business or BIZ_NO_OWNER}; parts x {u32 hash in
 * nav_places, u32 outline (0, then the same or one more), u32 points}; points x {i32 x, i32 y} in 1/BIZ_UNIT m */
typedef struct { const uint8_t *biz, *icon, *part, *vert; int nbiz, nicon, npart; } biz_table_t;
int biz_open(biz_table_t *t, const void *data, size_t len);     /* 0 ok; keeps pointers into data. -1: t is empty */
const char *biz_at(const biz_table_t *t, double x, double y, int *on_icon);     /* clip id, NULL = at no business, in doubt, or not spoken */
int biz_place_at(const biz_table_t *t, double x, double y);     /* index in nav_places: the smallest outline holding (x, y), or -1 */
int biz_place_find(uint32_t hash);                              /* index in nav_places or -1 */

#endif
