// HX711 load cell amplifier: two GPIO pins, read by clocking the bits out
// (no library). Channel A, gain 128. The chip has a new reading 10 times a
// second (80 with its RATE pin high); poll() only reads when one is ready,
// so it never waits.
#pragma once

#include <Arduino.h>

class Hx711 {
public:
    // false when the pins are not usable.
    bool begin(int dout, int sck);
    // A new raw reading, when the chip has one.
    bool poll(int32_t &raw);
    // Whether the chip answered lately (its DOUT went low for a reading).
    bool alive() const { return lastReadAt && millis() - lastReadAt < 1000; }

private:
    int dout_ = -1, sck_ = -1;
    uint32_t lastReadAt = 0;
};
