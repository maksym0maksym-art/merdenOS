
#ifndef MERDEN_HDA_HXX
#define MERDEN_HDA_HXX

#include <stdint.h>
#include <stdbool.h>

extern "C" {
#include "PCI.h" // Перевір шлях до свого pci.h
}

namespace Merden {
namespace Audio {

class HDA {
public:
    HDA();

    bool discover();

    bool is_detected() const;
    bool is_mmio() const;

    bool initialize_controller(uintptr_t mmio_virtual_base);

    uint16_t get_capabilities() const;
    uint16_t get_codec_mask() const;
    bool is_controller_ready() const;

    uint64_t get_physical_base() const;
    uint16_t get_vendor_id() const;
    uint16_t get_device_id() const;

    uint8_t get_bus() const;
    uint8_t get_slot() const;
    uint8_t get_function() const;
private:
    pci_device_t device;

    uint64_t physical_base;

    volatile uint8_t* registers;

    uint16_t gcap;
    uint16_t codec_mask;

    bool controller_ready;
    

    bool detected;
    bool mmio;
};

} // namespace Audio
} // namespace Merden

#endif
