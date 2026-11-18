#ifndef INTEL_GPU_H
#define INTEL_GPU_H
int intel_gpu_init(void);          /* 1, якщо знайшли Intel GPU з робочим лічильником кадрів */
int intel_gpu_wait_vblank(void);   /* 1 — дочекалися vblank */
int intel_gpu_present(void);
int gpu_vsync_blocked(void);      /* 1 — віртуалка без справжнього retrace: не чекаємо vblank */
const char *gpu_vm_name(void);     /* назва відеоадаптера віртуалки або NULL */
#endif