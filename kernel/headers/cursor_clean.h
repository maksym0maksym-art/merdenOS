#ifndef CURSOR_CLEAN_H
#define CURSOR_CLEAN_H
#include <stdint.h>
/* "Clean" cursor: white arrow, thin dark outline, soft shadow. Rendered once with integer maths (no FPU). */
const uint32_t *cursor_clean_image(int *w, int *h, int *hot_x, int *hot_y);
#endif
