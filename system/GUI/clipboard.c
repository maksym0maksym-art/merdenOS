#include "clipboard.h"

static char clip_buf[CLIP_MAX];
static int  clip_len;

void clip_set(const char *s, int n)
{
    if (n > CLIP_MAX - 1) n = CLIP_MAX - 1;
    for (int i = 0; i < n; i++) clip_buf[i] = s[i];
    clip_buf[n] = 0;
    clip_len = n;
}

const char *clip_get(int *n) { *n = clip_len; return clip_buf; }