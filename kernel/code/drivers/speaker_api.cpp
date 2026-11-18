//імпорти 
#include "../../headers/speaker_api.h"
#include "../../headers/pc_speaker.hpp"

extern "C"{
    void sound_init()
    {
        MerdenOS::Speaker::init();
    }
    int sound_play(uint32_t frequency)
    {
        return MerdenOS::Speaker::play(frequency) ? 0 :- 1; 
    }
    void sound_stop(void)
    {
        MerdenOS::Speaker::stop();
    }
}