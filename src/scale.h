/* scale.h: a source frame fitted into a larger (or smaller) output.
 *
 * The picture keeps the source's aspect, as large as the output allows,
 * centred; the margins around it are opaque black.  Pixels are scaled by
 * nearest neighbour through per-axis lookup tables, so they stay square
 * and crisp, and a source row repeated on screen is drawn once and copied. */
#ifndef ROMACS_DOOM_SCALE_H
#define ROMACS_DOOM_SCALE_H

#include <stdint.h>

#define SCALE_BLACK 0xff000000u

struct scale {
    uint32_t src_w, src_h;  /* the source frame */
    uint32_t dst_w, dst_h;  /* the output frame */
    uint32_t x0, y0, w, h;  /* the picture's place in the output */
    uint32_t *x_lut;        /* for each of the picture's W columns, its source column */
    uint32_t *y_lut;        /* for each of its H rows, its source row */
};

/* Plan SRC_W x SRC_H into DST_W x DST_H (all nonzero).  0, or -1 without
 * memory. */
int scale_init(struct scale *scale, uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h);
void scale_free(struct scale *scale);

/* Make all of DST (dst_w x dst_h words) opaque black: the margins, once. */
void scale_clear(const struct scale *scale, uint32_t *dst);

/* Draw SRC (0x00RRGGBB words) as opaque BGRA8 into DST's picture; the
 * margins are left as they are. */
void scale_blit(const struct scale *scale, const uint32_t *src, uint32_t *dst);

#endif
