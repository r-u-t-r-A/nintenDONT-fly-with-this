/* Restores the first word of each 120-byte frame of the sample stream (fw-patch op 15).
 * The DMA leaves bits 8-11 of Q zero; I, the low byte of Q and its sign nibble are right. So Q is one of 8 values 256 apart (with
 * the sign known). An interpolation from the 14 words on each side, all undamaged, says which.
 * Exact always while Q stays within -256..255.
 *   prev   the frame before (words 16..29 are read), frame   the frame itself (words 1..14 are read, word 0 is written)
 *   hdz_taps   depend on the sample rate (fit.py / rest.py); the name gives it in 10 kS/s. Q14, nearest pair first.
 * Call on cached memory: copy the frame out of the coherent DMA buffer first. Words are I | Q << 16, little endian.
 * At a restart of the recorder zero the stale words first; the estimate then only leans towards 0. */
#pragma once
#include <stdint.h>
enum { HDZ_L = 14, HDZ_DC = 9 };               /* HDZ_DC: the mean of Q (+8.4 .. +9.6 in all recordings) */
static const int16_t hdz_taps_2357[HDZ_L] = { 9200, -10931, 7395, -8030, 4583, -5355, 2707, -3751, 1683, -2652, 888, -1810, 339, -968 };
static const int16_t hdz_taps_2417[HDZ_L] = { 12451, -13079, 10638, -10482, 8092, -8075, 6201, -6363, 4739, -4818, 3212, -3124, 1590, -1474 };
static const int16_t hdz_taps_2480[HDZ_L] = { 14843, -14899, 13536, -13082, 11556, -11021, 9550, -8960, 7446, -6663, 4986, -4019, 2378, -1648 };
static const int16_t hdz_taps_2547[HDZ_L] = { 15831, -15592, 14674, -13941, 12684, -11686, 10237, -9070, 7505, -6226, 4607, -3354, 1952, -1134 };
static inline void hdz_restore_first(const int16_t *prev, int16_t *frame, const int16_t *taps)
{
    uint32_t s = 0;                            /* unsigned: the stale words at a restart may make it wrap, real samples cannot */
    for (int k = 0; k < HDZ_L; k++)
        s += (uint32_t)taps[k] * (uint32_t)(frame[2 * (1 + k) + 1] + prev[2 * (29 - k) + 1] - 2 * HDZ_DC);
    int32_t e = (((int32_t)s + (1 << 13)) >> 14) + HDZ_DC;
    int32_t q = (uint16_t)frame[1], lo = (q & 255) - ((q >> 12 & 15) == 15 ? 2048 : 0), n = (e - lo + 128) >> 8;
    frame[1] = (int16_t)(lo + 256 * (n < 0 ? 0 : n > 7 ? 7 : n));
}
/* n frames of 32 words each, in place; prev is the frame before the first one (at the start of the ring: its last frame, or zeros) */
static inline void hdz_restore(const int16_t *prev, int16_t *frames, int n, const int16_t *taps)
{
    for (int i = 0; i < n; i++, prev = frames, frames += 64)
        hdz_restore_first(prev, frames, taps);
}
