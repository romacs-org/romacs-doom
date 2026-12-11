/* scale.c: a source frame fitted into a larger (or smaller) output. */
#include "scale.h"

#include <stdlib.h>
#include <string.h>

/* N * NUM / DEN, rounded, at least 1. */
static uint32_t ratio(uint32_t n, uint32_t num, uint32_t den)
{
    uint64_t v = ((uint64_t)n * num + den / 2) / den;
    return v ? (uint32_t)v : 1;
}

/* For each of N output cells, the source cell whose centre is nearest. */
static void fill_lut(uint32_t *lut, uint32_t n, uint32_t src)
{
    for (uint32_t i = 0; i < n; i++)
        lut[i] = (uint32_t)(((uint64_t)2 * i + 1) * src / ((uint64_t)2 * n));
}

int scale_init(struct scale *scale, uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h)
{
    memset(scale, 0, sizeof *scale);
    scale->src_w = src_w;
    scale->src_h = src_h;
    scale->dst_w = dst_w;
    scale->dst_h = dst_h;
    /* As wide as the output, unless that is too tall: then as tall. */
    if ((uint64_t)dst_w * src_h <= (uint64_t)dst_h * src_w) {
        scale->w = dst_w;
        scale->h = ratio(dst_w, src_h, src_w);
    } else {
        scale->h = dst_h;
        scale->w = ratio(dst_h, src_w, src_h);
    }
    if (scale->w > dst_w)
        scale->w = dst_w;
    if (scale->h > dst_h)
        scale->h = dst_h;
    scale->x0 = (dst_w - scale->w) / 2;
    scale->y0 = (dst_h - scale->h) / 2;
    scale->x_lut = malloc(scale->w * sizeof *scale->x_lut);
    scale->y_lut = malloc(scale->h * sizeof *scale->y_lut);
    if (!scale->x_lut || !scale->y_lut) {
        scale_free(scale);
        return -1;
    }
    fill_lut(scale->x_lut, scale->w, src_w);
    fill_lut(scale->y_lut, scale->h, src_h);
    return 0;
}

void scale_free(struct scale *scale)
{
    free(scale->x_lut);
    free(scale->y_lut);
    scale->x_lut = scale->y_lut = NULL;
}

void scale_clear(const struct scale *scale, uint32_t *dst)
{
    size_t count = (size_t)scale->dst_w * scale->dst_h;
    for (size_t i = 0; i < count; i++)
        dst[i] = SCALE_BLACK;
}

void scale_blit(const struct scale *scale, const uint32_t *src, uint32_t *dst)
{
    uint32_t *row = dst + (size_t)scale->y0 * scale->dst_w + scale->x0;
    for (uint32_t y = 0; y < scale->h; y++, row += scale->dst_w) {
        if (y > 0 && scale->y_lut[y] == scale->y_lut[y - 1]) {
            memcpy(row, row - scale->dst_w, (size_t)scale->w * sizeof *row);
            continue;
        }
        /* 0x00RRGGBB in little-endian memory is B, G, R, 0: opaque BGRA8. */
        const uint32_t *line = src + (size_t)scale->y_lut[y] * scale->src_w;
        for (uint32_t x = 0; x < scale->w; x++)
            row[x] = line[scale->x_lut[x]] | SCALE_BLACK;
    }
}
