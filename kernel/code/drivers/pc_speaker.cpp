#include "../../headers/pc_speaker.hpp"

namespace MerdenOS {
    //налаштування портів 
    static constexpr uint16_t PIT_CHANNEL_2 = 0x42; 
    static constexpr uint16_t PIT_COMMAND_PORT = 0x43;
    static constexpr uint16_t SPEAKER_PORT = 0x61;

    static constexpr uint32_t PIT_FREQUENCY = 1193182;
    
    //оутібі
    static inline void outb(uint16_t port, uint8_t value)
    {
        asm volatile (
            "outb %0, %01"
            :
            :"a"(value), "Nd"(port)
        );

    }

    //іенбі
   static inline uint8_t inb(uint16_t port)
   {
        uint8_t value;

        asm volatile (
            "inb %1, %0"
            :"=a"(value)
            :"Nd"(port)
        );

        return value;
   }


    void Speaker::init()
    {
        stop();
    }

    bool Speaker::play(uint32_t frequency)
    {
        if (frequency < 20 || frequency > 20000)
        {
            return -1;
        }

        const uint32_t divisor = PIT_FREQUENCY / frequency;

        if(divisor == 0 || divisor > 65535)
        {
            return -1;
        }
        outb(PIT_COMMAND_PORT, 0xB6);

        outb(PIT_CHANNEL_2, (uint8_t)(divisor & 0xFF));
        outb(PIT_CHANNEL_2, (uint8_t)(divisor >> 8));
        
        uint8_t value = inb(SPEAKER_PORT);
        outb(SPEAKER_PORT, value | 0x03);

        return 0;
    }

    void Speaker::stop()
    {
        const uint8_t value = inb(SPEAKER_PORT); 
        outb(SPEAKER_PORT, value & ~0x03);
    }
}