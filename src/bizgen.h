/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* bizgen.h -- businesses.bin (navcore/src/business.h) from the player's own game files (SPEC-9 14). libc and business.c only; reads two
 * files and touches nothing else. */
#ifndef BIZGEN_H
#define BIZGEN_H
#include "mapgen.h"

/* as mapgen_build: MG_* result, *out is malloc'ed, reasons and sizes in *info (nodes = businesses, links = icons, names = icons with
 * a business, places = outlines). The caller must still compare the sha256. */
int bizgen_build(const char *gamedir, int (*stop)(void), void **out, size_t *len, mapgen_t *info);
#endif
