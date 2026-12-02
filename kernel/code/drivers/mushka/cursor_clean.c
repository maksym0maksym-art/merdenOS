/* Procedural "Clean" mouse cursor: ARGB sprite with 4x4 supersampling, integer maths only. */
#include <stdint.h>
#include "../../../headers/cursor_clean.h"

#define CW 24
#define CH 32

static uint32_t sprite[CW * CH];
static int ready;

/* arrow outline, coordinates in 1/8 pixel */
static const int P[7][2] = { {16, 16}, {16, 192}, {64, 148}, {100, 224}, {132, 210}, {96, 134}, {160, 134} };

static int inside(int x, int y) {
    int c = 0;
    for (int i = 0, j = 6; i < 7; j = i++) {
        int xi = P[i][0], yi = P[i][1], xj = P[j][0], yj = P[j][1];
        if ((yi > y) != (yj > y)) {
            long long lhs = (long long)(x - xi) * (yj - yi);
            long long rhs = (long long)(y - yi) * (xj - xi);
            if ((yj - yi) > 0 ? lhs < rhs : lhs > rhs) c ^= 1;
        }
    }
    return c;
}

/* is (x,y) within sqrt(thr2) of the outline? */
static int near_edge(int x, int y, int thr2) {
    for (int i = 0, j = 6; i < 7; j = i++) {
        int ax = P[j][0], ay = P[j][1], bx = P[i][0], by = P[i][1];
        int vx = bx - ax, vy = by - ay, wx = x - ax, wy = y - ay;
        int t = vx * wx + vy * wy, len2 = vx * vx + vy * vy, d2;
        if (t <= 0) d2 = wx * wx + wy * wy;
        else if (t >= len2) d2 = (x - bx) * (x - bx) + (y - by) * (y - by);
        else {
            long long cr = (long long)vx * wy - (long long)vy * wx;
            if (cr * cr <= (long long)thr2 * len2) return 1;
            continue;
        }
        if (d2 <= thr2) return 1;
    }
    return 0;
}

static void build(void) {
    for (int j = 0; j < CH; j++) {
        for (int i = 0; i < CW; i++) {
            unsigned asum = 0, csum = 0;
            for (int sy = 0; sy < 4; sy++) {
                for (int sx = 0; sx < 4; sx++) {
                    int x = i * 8 + sx * 2 + 1, y = j * 8 + sy * 2 + 1;
                    unsigned a, c;
                    if (near_edge(x, y, 25)) { a = 255; c = 22; }              /* outline, 1.25 px wide */
                    else if (inside(x, y))   { a = 255; c = 255; }             /* white body */
                    else {                                                      /* shadow shifted by (1, 1.5) px */
                        int xs = x - 8, ys = y - 12;
                        c = 0;
                        if (inside(xs, ys) || near_edge(xs, ys, 25)) a = 105;
                        else if (near_edge(xs, ys, 144)) a = 52;
                        else if (near_edge(xs, ys, 400)) a = 24;
                        else a = 0;
                    }
                    asum += a; csum += a * c;
                }
            }
            uint32_t A = asum / 16, G = asum ? csum / asum : 0;
            sprite[j * CW + i] = (A << 24) | (G << 16) | (G << 8) | G;
        }
    }
}

const uint32_t *cursor_clean_image(int *w, int *h, int *hot_x, int *hot_y) {
    if (!ready) { build(); ready = 1; }
    *w = CW; *h = CH; *hot_x = 2; *hot_y = 2;
    return sprite;
}
