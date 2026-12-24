/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* mapgen.h -- navgraph.bin from the player's own game files (SPEC-9 10). Stand-alone: libc only, touches nothing but the one file it reads. */
#ifndef MAPGEN_H
#define MAPGEN_H
#include <stddef.h>

enum { MG_OK = 0, MG_STOP, MG_IO, MG_FORMAT };
typedef struct {
    size_t bytes_read, peak;                /* from the game file; most memory held at once */
    unsigned nodes, links, names, places;   /* places: bizgen only */
    char why[200];                          /* the reason when the result is not MG_OK */
} mapgen_t;

/* Reads the two road files in GAMEDIR/levels_concat.rpf and builds navgraph.bin in memory (*out: malloc, the caller frees it).
 * stop() is asked between steps; it may be NULL. MG_IO = the file could not be read, MG_FORMAT = it is not what we know.
 * The caller must still compare the sha256: a changed value inside a record is not noticed here. */
int mapgen_build(const char *gamedir, int (*stop)(void), void **out, size_t *len, mapgen_t *info);
/* writes and fsyncs PATH; on any error the file is removed. 0 ok */
int mapgen_write(const char *path, const void *data, size_t len, char *why, size_t n);
#endif
