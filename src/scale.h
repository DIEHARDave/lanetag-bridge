// A scale next to the reader. The bridge only reads the weight on the pan;
// the host asks for it (FC ScaleStatus) and decides what to do with it:
// LaneTag for Klipper sends a scanned spool's weight to Spoolman.
//
// The scale is a load cell wired through an HX711 (every board), or a
// Bluetooth kitchen scale (ESP32 boards with Bluetooth, firmware built with
// HAS_BLE_SCALE): the families SpoolKid reads (Renpho ES-SNG01, Etekcity
// nutrition scales, "CA" scales such as Futula and AccuWeight, AiLink/Elink
// scales); see scale_frames.h. Every notifying characteristic is listened
// to, and each frame goes to whichever decoder knows it.
//
// The code comes from LaneTag (the Wi-Fi reader), without its Spoolman part.
#pragma once

#include "config.h"
#include "scale_link.h"

class Scale : public ScaleLink {
public:
    // Start the HX711 or look for the Bluetooth scale, as config says.
    void begin(Config &config);
    // Call often: reads the HX711, (re)connects the Bluetooth scale.
    void loop();

    void status(JsonObject out) override;
    void nearby(JsonArray out) override;
    String tare() override;
    String calibrate(float grams) override;

private:
    Config *config_ = nullptr;
};
