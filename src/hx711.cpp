#include "hx711.h"

bool Hx711::begin(int dout, int sck) {
    if (dout < 0 || sck < 0 || dout == sck) return false;
    dout_ = dout;
    sck_ = sck;
    pinMode(dout_, INPUT_PULLUP);
    pinMode(sck_, OUTPUT);
    // SCK held high for over 60 us powers the chip down; low wakes it.
    digitalWrite(sck_, LOW);
    return true;
}

bool Hx711::poll(int32_t &raw) {
    if (dout_ < 0 || digitalRead(dout_) != LOW) return false;
    uint32_t value = 0;
    // A clock pulse held high too long (an interrupt in the middle) powers
    // the chip down, so the 25 pulses run with interrupts off (~50 us).
    noInterrupts();
    for (int i = 0; i < 24; i++) {
        digitalWrite(sck_, HIGH);
        delayMicroseconds(1);
        value = value << 1 | (digitalRead(dout_) == HIGH);
        digitalWrite(sck_, LOW);
        delayMicroseconds(1);
    }
    // A 25th pulse: channel A, gain 128 for the next reading.
    digitalWrite(sck_, HIGH);
    delayMicroseconds(1);
    digitalWrite(sck_, LOW);
    interrupts();
    // 24-bit two's complement.
    if (value & 0x800000) value |= 0xFF000000;
    raw = (int32_t)value;
    lastReadAt = millis();
    return true;
}
