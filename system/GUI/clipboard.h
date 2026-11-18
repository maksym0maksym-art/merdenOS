#ifndef CLIPBOARD_H
#define CLIPBOARD_H
#define CLIP_MAX 8192
void        clip_set(const char *s, int n);
const char *clip_get(int *n);
#endif