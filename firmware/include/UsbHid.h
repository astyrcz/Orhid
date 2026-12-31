#pragma once
#include <Arduino.h>

class UsbHid {
public:
    static void begin();
    static void tick();
    static bool ready();
    static bool usbLive();
    static bool recentInput();
    static bool postKey(const char* action, uint8_t modifier, uint8_t code);
    static bool postKey(bool down, uint8_t modifier, uint8_t code);
    static bool postMouse(uint8_t buttons, int16_t dx, int16_t dy, int8_t wheel, int8_t pan = 0);
    static bool postRelease();
    static bool postKeepalive();

    // Types a long text from a buffer. Keys are [modifier, code] pairs; the sender adds more
    // as textProgress() reports them typed. Holds at most kTextCapacity keys.
    static constexpr size_t kTextCapacity = 2048;
    struct TextProgress {
        uint8_t id;
        bool active;
        bool failed;
        uint32_t typed;
        uint32_t serial;  // changes with every start and stop
    };
    static void textBegin(uint8_t id, uint8_t gapMs);
    static void textAppend(uint8_t id, const uint8_t* keys, size_t count);
    static void textStop();
    static TextProgress textProgress();
};
