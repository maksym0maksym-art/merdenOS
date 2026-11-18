#pragma once

#include <stdint.h>

namespace MerdenOS {
    class Speaker{
        public:
            static void init();
            static bool play(uint32_t frequency);
            static void stop();
    };
}