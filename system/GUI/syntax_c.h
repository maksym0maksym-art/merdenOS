#ifndef SYNTAX_C_H
#define SYNTAX_C_H

#include <stdint.h>


typedef struct { int in_comment; } hl_state_t;

enum {
    HL_DEFAULT = 0,
    HL_KEYWORD,
    HL_TYPE,
    HL_NUMBER,
    HL_STRING,
    HL_COMMENT,
    HL_PREPROC,
    HL_FUNC,
    HL_PUNCT,
    HL_CLASS_COUNT
};

void     hl_init(hl_state_t *st);

/* Розмічає рядок: out[i] = клас символу i (HL_*). len може бути без завершального нуля. */
void     hl_classify(const char *s, int len, hl_state_t *st, uint8_t *out);

/* Те саме без виводу — щоб просто промотати стан через рядки над видимою областю. */
void     hl_scan(const char *s, int len, hl_state_t *st);

uint32_t hl_color(int cls);

/* Малює рядок через gui_draw_char: 8 px на символ, кольори за класами. Повертає x після рядка. */
int      hl_draw_line(int x, int y, const char *s, int len, hl_state_t *st);

/* 1, якщо ім'я файлу закінчується на .c .h .cc .cpp .hpp */
int      hl_is_c_file(const char *name);

int hl_is_mrd_file(const char *name);

#endif /* SYNTAX_C_H */