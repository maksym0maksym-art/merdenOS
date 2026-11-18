
#ifndef MERDEN_HDA_H
#define MERDEN_HDA_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HDA_STATUS_OK = 0,
    HDA_STATUS_NOT_FOUND,
    HDA_STATUS_INVALID_BAR,
    HDA_STATUS_NOT_INITIALIZED,
    HDA_STATUS_MMIO_ERROR,
    HDA_STATUS_ERROR
} hda_status_t;

typedef struct {
    uint16_t vendor_id;
    uint16_t device_id;

    uint8_t bus;
    uint8_t slot;
    uint8_t function;

    uint64_t mmio_base;

    bool detected;
    bool mmio_available;
} hda_info_t;

/* Пошук HDA-контролера */
hda_status_t hda_discover(void);

/* Отримання інформації про контролер */
hda_status_t hda_get_info(hda_info_t *info);

/* Перевірки стану */
bool hda_is_detected(void);
bool hda_is_initialized(void);

/* Фізична MMIO-адреса */
uint64_t hda_get_mmio_base(void);

/* Текстова назва статусу */
const char *hda_get_status_string(hda_status_t status);

#ifdef __cplusplus
}
#endif

#endif
