// What the host commands (emulator.cpp, FC and FE) need from the scale.
// Kept apart from scale.h so the emulator builds without Bluetooth or GPIO
// (the native tests use a fake).
#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>

class ScaleLink {
public:
    virtual ~ScaleLink() {}
    // The scale's state and the weight on the pan (docs/protocol.md, FC).
    virtual void status(JsonObject out) = 0;
    // Bluetooth scales seen while searching, likely ones first.
    virtual void nearby(JsonArray out) = 0;
    // Zero the scale. "" or an error.
    virtual String tare() = 0;
    // HX711: the load on the pan weighs this many grams. "" or an error.
    virtual String calibrate(float grams) = 0;
};
