#include "led_button.h"

#include <math.h>

#include "config.h"

void StatusLed::begin() {
#if STATUS_LED_PIN >= 0
    pinMode(STATUS_LED_PIN, OUTPUT);
    analogWrite(STATUS_LED_PIN, 0);
#endif
    write(0, 0, 0);
}

void StatusLed::write(uint8_t r, uint8_t g, uint8_t b) {
    if (r == _lastR && g == _lastG && b == _lastB) return;
    _lastR = r;
    _lastG = g;
    _lastB = b;

    // 板载 WS2812 的引脚随板子版本不同：v1.0 在 GPIO48，v1.1 改到 GPIO38。
    // 两个都驱动一遍，没有灯的那根脚上只是发了一串无意义的数据，无害。
#if RGB_LED_PIN >= 0
    rgbLedWrite(RGB_LED_PIN, r, g, b);
#endif
#if RGB_LED_PIN_ALT >= 0
    rgbLedWrite(RGB_LED_PIN_ALT, r, g, b);
#endif

    // 外接单色 LED：取三色平均亮度，用 PWM 表示明暗
#if STATUS_LED_PIN >= 0
    analogWrite(STATUS_LED_PIN, (int)(((uint16_t)r + (uint16_t)g + (uint16_t)b) / 3));
#endif
}

void StatusLed::off() {
    _mode = M_OFF;
    write(0, 0, 0);
}

void StatusLed::solid(uint8_t r, uint8_t g, uint8_t b, uint32_t ms) {
    _mode = M_SOLID;
    _r = r; _g = g; _b = b;
    _until = millis() + ms;
    _started = millis();
    write(r, g, b);
}

void StatusLed::blink(uint8_t r, uint8_t g, uint8_t b, uint8_t times, uint16_t onMs, uint16_t offMs) {
    _mode = M_BLINK;
    _r = r; _g = g; _b = b;
    _times = times ? times : 1;
    _onMs = onMs;
    _offMs = offMs;
    _phaseOn = true;
    _lastPhase = millis();
    _started = millis();
    write(r, g, b);
}

void StatusLed::breath(uint8_t r, uint8_t g, uint8_t b, uint32_t ms) {
    _mode = M_BREATH;
    _r = r; _g = g; _b = b;
    _started = millis();
    _until = ms ? (millis() + ms) : 0;
}

void StatusLed::tick() {
    uint32_t now = millis();

    switch (_mode) {
    case M_OFF:
        return;

    case M_SOLID:
        if ((int32_t)(now - _until) >= 0) off();
        return;

    case M_BREATH: {
        if (_until && (int32_t)(now - _until) >= 0) {
            off();
            return;
        }
        // 三角波 0..1..0，周期 1.6s
        const uint32_t period = 1600;
        uint32_t phase = (now - _started) % period;
        float half = period / 2.0f;
        float k = (phase < half) ? (phase / half) : (1.0f - (phase - half) / half);
        k = 0.15f + 0.85f * k;
        write((uint8_t)(_r * k), (uint8_t)(_g * k), (uint8_t)(_b * k));
        return;
    }

    case M_BLINK: {
        uint32_t span = _phaseOn ? _onMs : _offMs;
        if (now - _lastPhase >= span) {
            _lastPhase = now;
            if (_phaseOn) {
                _phaseOn = false;
                write(0, 0, 0);
            } else {
                if (_times > 0) _times--;
                if (_times == 0) {
                    off();
                    return;
                }
                _phaseOn = true;
                write(_r, _g, _b);
            }
        }
        return;
    }
    }
}

// ---------------------------------------------------------------------------
void BootButton::begin() {
    pinMode(BOOT_BUTTON_PIN, INPUT_PULLUP);
    _lastRead = digitalRead(BOOT_BUTTON_PIN);
    _stable = _lastRead;
    _changedAt = millis();
    _armed = (_lastRead == HIGH); // 上电时按住不放不算一次按键
}

void BootButton::tick() {
    bool raw = digitalRead(BOOT_BUTTON_PIN);
    if (raw != _lastRead) {
        _lastRead = raw;
        _changedAt = millis();
        return;
    }
    if (raw != _stable && (millis() - _changedAt) >= BUTTON_DEBOUNCE_MS) {
        _stable = raw;
        if (_stable == LOW) {
            if (_armed) _press = true;
        } else {
            _armed = true; // 松开后才允许下一次触发
        }
    }
}

bool BootButton::consumePress() {
    if (!_press) return false;
    _press = false;
    return true;
}
