#pragma once

#include <Arduino.h>

// 板载 WS2812 + BOOT 键
class StatusLed {
public:
    void begin();
    void tick();

    void off();
    void solid(uint8_t r, uint8_t g, uint8_t b, uint32_t ms);
    void blink(uint8_t r, uint8_t g, uint8_t b, uint8_t times, uint16_t onMs = 160, uint16_t offMs = 160);
    void breath(uint8_t r, uint8_t g, uint8_t b, uint32_t ms); // ms=0 表示持续到下次调用
    bool busy() const { return _mode != M_OFF; }

private:
    enum Mode { M_OFF, M_SOLID, M_BLINK, M_BREATH };

    void write(uint8_t r, uint8_t g, uint8_t b);

    Mode _mode = M_OFF;
    uint8_t _r = 0, _g = 0, _b = 0;
    uint32_t _until = 0;
    uint32_t _started = 0;
    uint16_t _onMs = 160, _offMs = 160;
    uint8_t _times = 0;
    bool _phaseOn = false;
    uint32_t _lastPhase = 0;
    uint8_t _lastR = 255, _lastG = 255, _lastB = 255;
};

class BootButton {
public:
    void begin();
    void tick();
    bool consumePress();

private:
    bool _stable = true;
    bool _lastRead = true;
    uint32_t _changedAt = 0;
    bool _press = false;
    bool _armed = false;
};
