#include "../../headers/HDA_regs.hxx"
#include "../../headers/HDA.hxx"

namespace Merden {
namespace Audio {

HDA::HDA()
    : physical_base(0),
      detected(false),
      mmio(false)
{
    device = {};
}

bool HDA::discover()
{
    detected = false;
    mmio = false;
    physical_base = 0;
    device = {};

    if (!pci_find_class_n(0x04, 0x03, 0x00, 0, &device))
        return false;

    uint32_t bar0 = device.bar0;

    if (bar0 == 0 || bar0 == 0xFFFFFFFF)
        return false;

    if (bar0 & 1u)
        return false;

    uint32_t bar_type = (bar0 >> 1) & 0x03;

    if (bar_type == 3)
        return false;

    uint64_t base = bar0 & ~0xFULL;

    if (bar_type == 2) {
        base |= ((uint64_t)device.bar1 << 32);
    }

    if (base == 0)
        return false;

    physical_base = base;
    mmio = true;
    detected = true;

    return true;
}//boolian HDA::discover

bool HDA::is_detected() const
{
    return detected;
}

bool HDA::is_mmio() const
{
    return mmio;
}

uint64_t HDA::get_physical_base() const
{
    return physical_base;
}

uint16_t HDA::get_vendor_id() const
{
    return device.vendor_id;
}

uint16_t HDA::get_device_id() const
{
    return device.device_id;
}

uint8_t HDA::get_bus() const {
    return device.bus;
}

uint8_t HDA::get_slot() const {
    return device.slot;
}

uint8_t HDA::get_function() const {
    return device.func;
}

//читання 32-bit HDA карти
static uint32_t read32(volatile uint8_t* base, uint32_t offset)
{
    return *reinterpret_cast<volatile uint32_t*>(
        base + offset
    );
}

//читання 16 бітної карточки
static uint16_t read16(volatile uint8_t* base, uint32_t offset)
{
    return *reinterpret_cast<volatile uint16_t*>(
        base + offset
    );
}

//32-бітний запис 
static void write32(
    volatile uint8_t* base, 
    uint32_t offset, 
    uint32_t value
)
{
    *reinterpret_cast<volatile uint32_t*>(
        base  
    ) = value;
}

//ініціалізація карти
bool HDA::initialize_controller(uintptr_t mmio_virtual_base)
{
    if (!detected || !mmio || mmio_virtual_base == 0)
    {
        return false;
    }

    registers = reinterpret_cast<volatile uint8_t*>(
        mmio_virtual_base
    );

    controller_ready = false;
    gcap = 0;
    codec_mask = 0;

    //зупиняєм контролер 
    uint32_t gctl = read32(registers, MerdenOS::Audio::HDARegs::GCTL);

    write32(
        registers, 
        MerdenOS::Audio::HDARegs::GCTL,
        gctl & ~MerdenOS::Audio::HDARegs::GCTL_CRST
    );

    //чекаєм .....(на завершення)
    bool reset_done = false;

    for (uint32_t i = 0; i < MerdenOS::Audio::HDARegs::REG_TIMEOUT; i++)
    {
        if((read32(registers, MerdenOS::Audio::HDARegs::GCTL 
        & MerdenOS::Audio::HDARegs::GCTL) == 0))
        {
            reset_done = true; 
            break;
        }
    }

    if(!reset_done)
    {
        return false;
    }

    //запускаємо контролер
    write32(
        registers,
        MerdenOS::Audio::HDARegs::GCTL,
        MerdenOS::Audio::HDARegs::GCTL_CRST
    );

    bool started = false;

    if(!started)
    {
        return false;
    }
    

    //дивимося можливості контролера
    gcap = read16(registers, MerdenOS::Audio::HDARegs::GCAP);

    codec_mask = read16(registers, MerdenOS::Audio::HDARegs::STATESTS);

    controller_ready = true;
    
    return true;
}

uint16_t HDA::get_capabilities() const
{
    return gcap;
}

uint16_t HDA::get_codec_mask() const
{
    return codec_mask;
}

bool HDA::is_controller_ready() const
{
    return controller_ready;
}

} // namespace Audio
} // namespace Merden