#ifndef KPHB_MOTION_H
#define KPHB_MOTION_H
/* What moves in the live view picture on the LCD (720 x 480 luma plane): a grid of 24 x 16 cells, each against its slowly
 * following average, after the change of the whole picture is taken out (exposure steps, clouds, a lamp). */
#include <stdint.h>

#define GX 24u
#define GY 16u
#define N_CELLS (GX * GY)
#define CELL    30u        /* 720 / 24 = 480 / 16 */

static const uint8_t MOTION_LIMIT[9] = {64, 48, 36, 28, 20, 15, 11, 8, 5};   /* sensitivity 1..9: grey levels, `limit` is x 16 */
static int32_t avg[N_CELLS];   /* the background, brightness x 16 */

/* Cells that moved since the last looks; `learn`: only take the picture over as the background. */
static uint32_t look(const volatile uint8_t *y, uint32_t pitch, uint32_t limit, int learn) {
    static int32_t diff[N_CELLS];
    int32_t all = 0;
    uint32_t moved = 0;
    if ((uint32_t)y < 0x40000000u) return 0;
    for (uint32_t c = 0, cy = 0; cy < GY; cy++) {
        for (uint32_t cx = 0; cx < GX; cx++, c++) {
            const volatile uint8_t *p = y + (cy * CELL + 2u) * pitch + cx * CELL + 2u;
            uint32_t sum = 0;   /* 5 x 5 points, 6 apart */
            for (uint32_t r = 0; r < 5u; r++, p += 6u * pitch) sum += p[0] + p[6] + p[12] + p[18] + p[24];
            int32_t v = (int32_t)(sum * 16u / 25u);
            if (learn) avg[c] = v;
            diff[c] = v - avg[c];
            all += diff[c];
        }
    }
    all /= (int32_t)N_CELLS;
    for (uint32_t c = 0; c < N_CELLS; c++) {
        int32_t d = diff[c] - all;
        if (d > (int32_t)limit || d < -(int32_t)limit) moved++;
        avg[c] += diff[c] / 8;   /* follows slow light in about 10 looks; what stays put stops counting */
    }
    return moved;
}
#endif
