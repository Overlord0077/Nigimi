/* Уши камеры: звук компьютера и микрофон, сложенные вместе и сжатые в AAC. */
#ifndef NIGIMI_EARS_H
#define NIGIMI_EARS_H

#include "aac.h"

struct Listen {
    bool sound = true;   /* звук компьютера */
    DWORD program = 0;   /* не 0: только этой программы и тех, кого она запустила */
    bool mic = false;
    std::wstring voice;  /* номер микрофона, пусто: тот, что выбран в Windows */
    bool clean = true;   /* убирать из голоса шум */
    float loud = 1, mine = 1; /* громкость звука и голоса */
    UINT rate = 128000;
};

class Ears {
public:
    /* zero: момент, с которого начинается съёмка. Куски идут подряд с нулевого. */
    Ears(const Listen &listen, int64_t zero, Press::Take take);
    ~Ears();

    /* В каком куске слышно то, что прозвучало в этот момент (в сотнях наносекунд от начала). */
    static int64_t block_of(int64_t moment);

    std::atomic<float> loud, mine;
    /* Самое громкое с прошлого вопроса, от 0 до 1. */
    float peak_sound() { return sound_peak_.exchange(0); }
    float peak_voice() { return voice_peak_.exchange(0); }

private:
    void work(Listen listen, int64_t zero);

    Press::Take take_;
    std::atomic<float> sound_peak_{0}, voice_peak_{0};
    Signal over_{true};
    std::thread worker_;
};

#endif
