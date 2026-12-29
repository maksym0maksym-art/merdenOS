#ifndef MPY_H
#define MPY_H

/*
 * MerdenPy - a small Python 3 interpreter for MerdenOS (no libc, no libgcc).
 *
 *   int  mpy_run(const char *source, const char *filename);   run a script, 0 = ok
 *   void mpy_repl(void);                                       interactive prompt, exit() to leave
 *
 * Output goes through shell_print(), input through merden_read_line().
 * Source may be UTF-8 or cp1251; strings are single-byte (cp1251) inside.
 */
int  mpy_run(const char *source, const char *filename);
void mpy_repl(void);

#endif
