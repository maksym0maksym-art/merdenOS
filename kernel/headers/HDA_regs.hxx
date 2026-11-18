#pragma once 

#include <stdint.h>

namespace MerdenOS {
namespace Audio{
namespace HDARegs{

constexpr uint32_t GCAP     = 0x0;
constexpr uint32_t VMIN     = 0x02;
constexpr uint32_t VMAJ     = 0x03; 
constexpr uint32_t GCTL     = 0x08;
constexpr uint32_t STATESTS = 0x0E;

constexpr uint32_t GCTL_CRST = 1000000u;

constexpr uint32_t REG_TIMEOUT = 1000000u;

}
}
}