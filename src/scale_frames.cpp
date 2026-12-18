#include "scale_frames.h"

namespace {

bool renpho(const uint8_t *d, size_t n, ScaleFrame &f) {
    if (n != 10 || d[0] != 0x55 || d[1] != 0xAA) return false;
    if (d[2] != 0x10 && d[2] != 0x14) return false;     // settled / live weight
    if (d[3] != 0x00 || d[4] != 0x04) return false;
    uint8_t sum = 0;
    for (size_t i = 0; i < 9; i++) sum += d[i];
    if (sum != d[9]) return false;
    f.family = ScaleFamily::Renpho;
    f.value = (int32_t)((uint32_t)d[5] << 24 | (uint32_t)d[6] << 16 | (uint32_t)d[7] << 8 | d[8]);
    f.settled = d[2] == 0x10;
    f.masked = false;
    return true;
}

bool etekcity(const uint8_t *d, size_t n, ScaleFrame &f) {
    if (n != 12 || d[0] != 0xFE || d[1] != 0xEF || d[2] != 0xC0 || d[3] != 0xA2) return false;
    if (d[4] != 0xD0 || d[5] != 0x05) return false;
    uint8_t sum = 0;
    for (size_t i = 4; i < 11; i++) sum += d[i];
    if (sum != d[11]) return false;
    if (d[6] != 0x00 || d[9] != 0x00) return false;     // negative, or not grams
    uint32_t tenths = (uint32_t)d[7] << 8 | d[8];
    f.family = ScaleFamily::Etekcity;
    f.value = (int32_t)((tenths + 5) / 10);
    f.settled = d[10] == 0x01;
    f.masked = false;
    return true;
}

bool ca(const uint8_t *d, size_t n, ScaleFrame &f) {
    if (n == 16) {
        if (d[0] != 0xCA || d[1] != 0 || d[2] != 0 || d[3] != 0x01) return false;
        for (size_t i = 6; i < 16; i++)
            if (d[i]) return false;
        f.family = ScaleFamily::Ca;
        f.value = (int32_t)d[4] << 8 | d[5];
        f.settled = true;
        f.masked = false;
        return true;
    }
    if (n != 11 || d[0] != 0xCA || d[2] != 0) return false;
    uint8_t x = 0;
    for (size_t i = 0; i < 10; i++) x ^= d[i];
    if (x != d[10]) return false;
    f.family = ScaleFamily::Ca;
    // The number does not change with the display unit: always grams.
    f.value = (int32_t)d[4] << 8 | d[3];
    f.settled = d[9] == 0x00;
    f.masked = false;
    return true;
}

bool aiLink(const uint8_t *d, size_t n, ScaleFrame &f) {
    if (n < 6 || d[0] != 0xA7 || d[n - 1] != 0x7A) return false;
    size_t len = d[3];
    if (n != len + 6) return false;
    uint8_t sum = 0;
    for (size_t i = 1; i < 4 + len; i++) sum += d[i];
    if (sum != d[4 + len]) return false;
    const uint8_t *p = d + 4;
    if (len != 9 || p[0] != 0xEB || p[2] != 0x03) return false;   // weight frame, grams
    f.family = ScaleFamily::AiLink;
    f.value = (int32_t)p[3] << 8 | p[4];
    f.settled = p[8] == 0x01;
    f.masked = true;
    return true;
}

}  // namespace

bool decodeScaleFrame(const uint8_t *data, size_t length, ScaleFrame &frame) {
    if (!data || !length) return false;
    switch (data[0]) {
    case 0x55: return renpho(data, length, frame);
    case 0xFE: return etekcity(data, length, frame);
    case 0xCA: return ca(data, length, frame);
    case 0xA7: return aiLink(data, length, frame);
    default: return false;
    }
}

const char *scaleFamilyName(ScaleFamily family) {
    switch (family) {
    case ScaleFamily::Renpho: return "Renpho";
    case ScaleFamily::Etekcity: return "Etekcity";
    case ScaleFamily::Ca: return "CA";
    case ScaleFamily::AiLink: return "AiLink";
    case ScaleFamily::Hx711: return "HX711";
    default: return "";
    }
}
