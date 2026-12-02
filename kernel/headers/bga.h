#ifndef BGA_H
#define BGA_H
#include <stdint.h>

/* Bochs/VirtualBox VBE (DISPI) driver: lets the kernel set the screen mode itself.
 * Works on QEMU "-vga std" (1234:1111) and VirtualBox VBoxVGA/VBoxSVGA (80EE:BEEF).
 * Call right after framebuffer_init(). Returns 1 if the mode was changed, 0 otherwise
 * (no supported adapter, mode already right, or the device refused: the old mode is kept).
 * Resolution: GRUB cmdline "res=1600x900", default 1920x1080 (the GUI maximum). */
int bga_init(void);
int bga_mode_ok(uint32_t w, uint32_t h);   /* can this mode be set at runtime? */
int bga_set_mode(uint32_t w, uint32_t h);   /* change mode after bga_init; old mode restored on failure */
const char *bga_name(void);   /* adapter name or NULL */
const char *bga_report(void); /* one-line status for the shell command "display" */
#endif