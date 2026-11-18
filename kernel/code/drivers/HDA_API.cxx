
#include "../../headers/hda.h"
#include "../../headers/hda.hxx"

using Merden::Audio::HDA;

static HDA controller;
static hda_status_t current_status = HDA_STATUS_NOT_INITIALIZED;

extern "C" {

hda_status_t hda_discover(void)
{
    if (!controller.discover()) {
        current_status = HDA_STATUS_NOT_FOUND;
        return current_status;
    }

    current_status = HDA_STATUS_OK;
    return current_status;
}

hda_status_t hda_get_info(hda_info_t *info)
{
    if (info == nullptr)
        return HDA_STATUS_ERROR;

    if (!controller.is_detected())
        return HDA_STATUS_NOT_INITIALIZED;

    info->vendor_id = controller.get_vendor_id();
    info->device_id = controller.get_device_id();

    info->mmio_base = controller.get_physical_base();

    info->detected = controller.is_detected();
    info->mmio_available = controller.is_mmio();

    info->bus = 0;
    info->slot = 0;
    info->function = 0;

    return HDA_STATUS_OK;
}

bool hda_is_detected(void)
{
    return controller.is_detected();
}

bool hda_is_initialized(void)
{
    return current_status == HDA_STATUS_OK;
}

uint64_t hda_get_mmio_base(void)
{
    return controller.get_physical_base();
}

const char *hda_get_status_string(hda_status_t status)
{
    switch (status) {
        case HDA_STATUS_OK:
            return "OK";

        case HDA_STATUS_NOT_FOUND:
            return "HDA not found";

        case HDA_STATUS_INVALID_BAR:
            return "Invalid BAR";

        case HDA_STATUS_NOT_INITIALIZED:
            return "Not initialized";

        case HDA_STATUS_MMIO_ERROR:
            return "MMIO error";

        default:
            return "Unknown HDA error";
    }
}

}
