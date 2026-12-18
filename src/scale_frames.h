// The weight frames Bluetooth kitchen scales notify, one notification each.
// Plain C++ (no Arduino), so the decoders can be checked on a PC against
// captured frames.
//
// Formats, as SpoolKid (github.com/marko-p/SpoolKid) documents them from
// captures, and Renpho's from ha-renpho-food-scale's PROTOCOL.md:
//
//   Renpho ES-SNG01   55 AA | cmd | len hi | len lo | payload | sum8
//                     cmd 14 live / 10 settled, payload int32 BE grams.
//                     sum8: low byte of the sum of every byte before it.
//   Etekcity ESN00    FE EF C0 A2 | D0 | 05 | sign | hi | lo | unit | stable | sum
//                     tenths of a gram BE; sum: low byte of the sum from D0 on;
//                     only sign 00 and unit 00 (grams) are read.
//   "CA" scales       CA 00 flag lo hi 00 00 00 unit motion xor (11 bytes):
//                     grams LE, xor of the 10 bytes before, motion 00 settled,
//                     frames with flag set are not read (meaning unknown).
//                     CA 00 00 01 hi lo + 10 x 00 (16 bytes, AccuWeight
//                     CK780BLE): grams BE, always settled.
//   AiLink / Elink    A7 | type(2) | len | payload | sum | 7A, sum: low byte of
//                     the sum from type to the end of the payload. Weight
//                     payload (len 9): EB seq unit hi lo 6D EA 42 motion, unit
//                     03 grams, motion 01 settled. hi/lo are the grams XORed
//                     with a per-scale mask: what the scale sends with an
//                     empty pan.
#pragma once

#include <stddef.h>
#include <stdint.h>

// Hx711: not a frame format, a wired load cell (scale.cpp).
enum class ScaleFamily : uint8_t { None = 0, Renpho, Etekcity, Ca, AiLink, Hx711 };

struct ScaleFrame {
    ScaleFamily family = ScaleFamily::None;
    // Grams, or for AiLink the masked value (grams = value ^ mask).
    int32_t value = 0;
    // The scale says the weight has settled.
    bool settled = false;
    // value is masked (AiLink): no weight until the mask is known.
    bool masked = false;
};

// False for anything that is not a weight frame in grams of a known family
// (truncated, bad checksum, other commands or units, a negative sign).
bool decodeScaleFrame(const uint8_t *data, size_t length, ScaleFrame &frame);

const char *scaleFamilyName(ScaleFamily family);
