/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
#include <string.h>
#include "navgraph.h"

typedef char nav_node_size_check[sizeof(nav_node_t) == 28 ? 1 : -1];
typedef char nav_edge_size_check[sizeof(nav_edge_t) == 12 ? 1 : -1];

static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t rd16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

const char *nav_graph_error(int err)
{
    switch (err) {
    case -1: return "bad cache, rerun build_cache.py";
    case -2: return "navgraph.bin truncated";
    case -3: return "out of memory";
    case -4: return "buffer not 4-byte aligned";
    default: return "unknown graph error";
    }
}

static void *gmalloc(nav_graph_t *g, size_t n)
{
    g->alloc_bytes += n;
    return NAV_MALLOC(n ? n : 1);
}

static int class_is(const unsigned char *s, uint16_t len, const char *name)
{
    return strlen(name) == len && memcmp(s, name, len) == 0;
}

int nav_graph_init(nav_graph_t *g, const void *buf, size_t size)
{
    const unsigned char *b = (const unsigned char *)buf;
    size_t off;
    uint32_t i, n, e, ncells;
    int c_hw = -1, c_ex = -1;

    memset(g, 0, sizeof *g);
    if (size < 24 || memcmp(b, "NAVG", 4) != 0 || rd32(b + 4) != 1)
        return -1;
    if (((uintptr_t)b & 3u) != 0)
        return -4;
    g->n_nodes = rd32(b + 8);
    g->n_edges = rd32(b + 12);
    g->n_names = rd32(b + 16);
    g->n_classes = rd32(b + 20);
    off = 24;
    if (size < off + 28ull * g->n_nodes + 12ull * g->n_edges)
        return -2;
    g->nodes = (const nav_node_t *)(b + off);
    off += 28u * (size_t)g->n_nodes;
    g->edges = (const nav_edge_t *)(b + off);
    off += 12u * (size_t)g->n_edges;

    g->name_ptr = (const char **)gmalloc(g, sizeof(char *) * g->n_names);
    g->name_len = (uint16_t *)gmalloc(g, sizeof(uint16_t) * g->n_names);
    g->efrom = (uint32_t *)gmalloc(g, sizeof(uint32_t) * g->n_edges);
    g->deg = (uint8_t *)gmalloc(g, g->n_nodes);
    if (!g->name_ptr || !g->name_len || !g->efrom || !g->deg) {
        nav_graph_free(g);
        return -3;
    }
    for (i = 0; i < g->n_names; i++) {
        if (off + 2 > size) { nav_graph_free(g); return -2; }
        g->name_len[i] = rd16(b + off);
        g->name_ptr[i] = (const char *)(b + off + 2);
        off += 2u + g->name_len[i];
        if (off > size) { nav_graph_free(g); return -2; }
    }
    memset(g->cls, 0, sizeof g->cls);
    for (i = 0; i < g->n_classes && i < 256; i++) {
        uint16_t len;
        const unsigned char *s;
        if (off + 2 > size) { nav_graph_free(g); return -2; }
        len = rd16(b + off);
        s = b + off + 2;
        off += 2u + len;
        if (off > size) { nav_graph_free(g); return -2; }
        /* python: dict name -> index keeps the last index for a repeated name; names are unique */
        if (class_is(s, len, "Highway")) c_hw = (int)i;
        if (class_is(s, len, "Expressway")) c_ex = (int)i;
        if (class_is(s, len, "TrainTrack") || class_is(s, len, "BikeLane"))
            g->cls[i] |= CLS_BAD;
        if (class_is(s, len, "CarPark") || class_is(s, len, "Private") || class_is(s, len, "Offroad")
            || class_is(s, len, "Service") || class_is(s, len, "Restricted") || class_is(s, len, "Alleyway"))
            g->cls[i] |= CLS_MINOR;
    }
    if (c_hw >= 0) g->cls[c_hw] |= CLS_HIGHWAY;
    if (c_ex >= 0) g->cls[c_ex] |= CLS_HIGHWAY;

    for (n = 0; n < g->n_nodes; n++) {
        uint32_t f0 = g->nodes[n].first, fn = g->nodes[n].nout, k, j, cnt = 0;
        if ((uint64_t)f0 + fn > g->n_edges) { nav_graph_free(g); return -2; }
        for (e = f0; e < f0 + fn; e++)
            g->efrom[e] = n;
        /* degree: distinct node_ok neighbours */
        for (k = f0; k < f0 + fn; k++) {
            uint32_t t = g->edges[k].to;
            int dup = 0;
            if (t >= g->n_nodes) { nav_graph_free(g); return -2; }
            if (!nav_node_ok(g, t))
                continue;
            for (j = f0; j < k; j++)
                if (g->edges[j].to == t && nav_node_ok(g, t)) { dup = 1; break; }
            if (!dup)
                cnt++;
        }
        g->deg[n] = (uint8_t)(cnt > 255 ? 255 : cnt);
    }

    /* grid: bucket array over cells, same cell ranges as navgraph._build_grid */
    {
        int first = 1, gx, gy;
        int gx0 = 0, gx1 = 0, gy0 = 0, gy1 = 0;
        for (e = 0; e < g->n_edges; e++) {
            uint32_t a = g->efrom[e], bb = g->edges[e].to;
            double x0, x1, y0, y1;
            int cx0, cx1, cy0, cy1;
            if (!(nav_node_ok(g, a) && nav_node_ok(g, bb)))
                continue;
            x0 = py_min(NX(g, a), NX(g, bb)); x1 = py_max(NX(g, a), NX(g, bb));
            y0 = py_min(NY(g, a), NY(g, bb)); y1 = py_max(NY(g, a), NY(g, bb));
            cx0 = (int)floor(x0 / NAV_GRID); cx1 = (int)floor(x1 / NAV_GRID);
            cy0 = (int)floor(y0 / NAV_GRID); cy1 = (int)floor(y1 / NAV_GRID);
            if (first) { gx0 = cx0; gx1 = cx1; gy0 = cy0; gy1 = cy1; first = 0; }
            if (cx0 < gx0) gx0 = cx0;
            if (cx1 > gx1) gx1 = cx1;
            if (cy0 < gy0) gy0 = cy0;
            if (cy1 > gy1) gy1 = cy1;
        }
        g->gx0 = gx0; g->gy0 = gy0;
        g->gw = first ? 0 : gx1 - gx0 + 1;
        g->gh = first ? 0 : gy1 - gy0 + 1;
        ncells = (uint32_t)g->gw * (uint32_t)g->gh;
        g->cell_start = (uint32_t *)gmalloc(g, sizeof(uint32_t) * (ncells + 1));
        if (!g->cell_start) { nav_graph_free(g); return -3; }
        memset(g->cell_start, 0, sizeof(uint32_t) * (ncells + 1));
        for (i = 0; i < 2; i++) {          /* pass 0: count, pass 1: fill */
            uint32_t total = 0;
            if (i == 1) {
                uint32_t c, acc = 0;
                for (c = 0; c < ncells; c++) {
                    uint32_t cnt = g->cell_start[c + 1];
                    g->cell_start[c + 1] = acc;     /* used as fill cursor, shifted by one */
                    acc += cnt;
                }
                total = acc;
                g->cell_edges = (uint32_t *)gmalloc(g, sizeof(uint32_t) * total);
                if (!g->cell_edges) { nav_graph_free(g); return -3; }
            }
            for (e = 0; e < g->n_edges; e++) {
                uint32_t a = g->efrom[e], bb = g->edges[e].to;
                double x0, x1, y0, y1;
                int cx0, cx1, cy0, cy1;
                if (!(nav_node_ok(g, a) && nav_node_ok(g, bb)))
                    continue;
                x0 = py_min(NX(g, a), NX(g, bb)); x1 = py_max(NX(g, a), NX(g, bb));
                y0 = py_min(NY(g, a), NY(g, bb)); y1 = py_max(NY(g, a), NY(g, bb));
                cx0 = (int)floor(x0 / NAV_GRID); cx1 = (int)floor(x1 / NAV_GRID);
                cy0 = (int)floor(y0 / NAV_GRID); cy1 = (int)floor(y1 / NAV_GRID);
                for (gx = cx0; gx <= cx1; gx++)
                    for (gy = cy0; gy <= cy1; gy++) {
                        uint32_t c = (uint32_t)(gx - gx0) * (uint32_t)g->gh + (uint32_t)(gy - gy0);
                        if (i == 0)
                            g->cell_start[c + 1]++;
                        else
                            g->cell_edges[g->cell_start[c + 1]++] = e;
                    }
            }
        }
        /* after the fill, cell_start[c+1] = end of cell c = start of cell c+1; cell_start[0] = 0 */
    }
    return 0;
}

void nav_graph_free(nav_graph_t *g)
{
    if (g->name_ptr) NAV_FREE((void *)g->name_ptr);
    if (g->name_len) NAV_FREE(g->name_len);
    if (g->efrom) NAV_FREE(g->efrom);
    if (g->deg) NAV_FREE(g->deg);
    if (g->cell_start) NAV_FREE(g->cell_start);
    if (g->cell_edges) NAV_FREE(g->cell_edges);
    g->name_ptr = NULL; g->name_len = NULL; g->efrom = NULL; g->deg = NULL;
    g->cell_start = NULL; g->cell_edges = NULL;
}

int32_t nav_reverse_edge(const nav_graph_t *g, uint32_t e)
{
    uint32_t a = g->efrom[e], b = g->edges[e].to, f;
    for (f = g->nodes[b].first; f < g->nodes[b].first + g->nodes[b].nout; f++)
        if (g->edges[f].to == a)
            return (int32_t)f;
    return -1;
}

void nav_near_begin(nav_near_it *it, const nav_graph_t *g, double x, double y, double r)
{
    int gx0 = (int)floor((x - r) / NAV_GRID), gx1 = (int)floor((x + r) / NAV_GRID);
    int gy0 = (int)floor((y - r) / NAV_GRID), gy1 = (int)floor((y + r) / NAV_GRID);
    it->g = g;
    /* clamp to the grid; cells outside it are empty */
    if (gx0 < g->gx0) gx0 = g->gx0;
    if (gx1 > g->gx0 + g->gw - 1) gx1 = g->gx0 + g->gw - 1;
    if (gy0 < g->gy0) gy0 = g->gy0;
    if (gy1 > g->gy0 + g->gh - 1) gy1 = g->gy0 + g->gh - 1;
    it->gx = gx0; it->gx1 = gx1; it->gy0 = gy0; it->gy1 = gy1;
    it->gy = gy0;
    it->i = it->iend = 0;
    if (gx0 > gx1 || gy0 > gy1)
        it->gx = gx1 + 1;                /* empty */
    else {
        uint32_t c = (uint32_t)(gx0 - g->gx0) * (uint32_t)g->gh + (uint32_t)(gy0 - g->gy0);
        it->i = g->cell_start[c];
        it->iend = g->cell_start[c + 1];
    }
}

int nav_near_next(nav_near_it *it, uint32_t *e)
{
    const nav_graph_t *g = it->g;
    for (;;) {
        if (it->gx > it->gx1)
            return 0;
        if (it->i < it->iend) {
            *e = g->cell_edges[it->i++];
            return 1;
        }
        if (++it->gy > it->gy1) {
            it->gy = it->gy0;
            if (++it->gx > it->gx1)
                return 0;
        }
        {
            uint32_t c = (uint32_t)(it->gx - g->gx0) * (uint32_t)g->gh + (uint32_t)(it->gy - g->gy0);
            it->i = g->cell_start[c];
            it->iend = g->cell_start[c + 1];
        }
    }
}
