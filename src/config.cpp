#include "config.h"

#if defined(ARDUINO_ARCH_SAMD)
#include <FlashStorage.h>
#elif defined(ARDUINO_ARCH_RP2040)
#include <EEPROM.h>
#else
#include <Preferences.h>
#endif

namespace {

#if defined(ARDUINO_ARCH_SAMD) || defined(ARDUINO_ARCH_RP2040)
// SAMD has no NVS: the JSON goes in a flash row of the program image, which
// a firmware upload erases. The RP2040 / RP2350 core keeps it in the
// emulated EEPROM, the last flash sector, which a UF2 upload leaves alone.
// magic tells a saved record from an erased one.
struct StoredConfig {
    uint32_t magic;
    char text[640];
};
constexpr uint32_t STORED_MAGIC = 0x6E663275;   // "nf2u"
#if defined(ARDUINO_ARCH_SAMD)
FlashStorage(configStore, StoredConfig);
#endif
#else
const char *const NVS_NAMESPACE = "nfc2usb";
const char *const NVS_KEY = "config";
#endif

// Default pins per board. The I2C, UART and SPI pins do not overlap, so
// "auto" can probe every chip without one probe disturbing another reader.
#if defined(ARDUINO_ARCH_SAMD)
// Seeed XIAO SAMD21: I2C on D4/D5, UART on D6 (TX) / D7 (RX) and SPI on
// D8-D10 are fixed; the yellow LED (pin 13) is lit when low. SS, RST and
// BUSY take D3, D2 and D1.
constexpr int SDA = 4, SCL = 5, RX = 7, TX = 6;
constexpr int SCK = 8, MISO = 9, MOSI = 10, SS = 3, RST = 2, BUSY = 1;
constexpr int LED = 13;
constexpr bool LED_LOW = true;
#elif defined(ARDUINO_ARCH_RP2040)
// Seeed XIAO RP2350, on the XIAO SAMD21's pads: I2C1 on D4/D5 (GPIO 6/7),
// UART0 on D6 (TX, GPIO 0) / D7 (RX, GPIO 1), SPI0 on D8-D10 (GPIO 2, 4, 3).
// SS, RST and BUSY take D3, D2 and D1 (GPIO 5, 28, 27). The yellow user LED
// on GPIO 25 is lit when low. The core's SDA and SCL are macros.
#undef SDA
#undef SCL
constexpr int SDA = 6, SCL = 7, RX = 1, TX = 0;
constexpr int SCK = 2, MISO = 4, MOSI = 3, SS = 5, RST = 28, BUSY = 27;
constexpr int LED = 25;
constexpr bool LED_LOW = true;
#elif CONFIG_IDF_TARGET_ESP32S3
// ESP32-S3 DevKitC (its RGB LED is addressable, so no status LED).
constexpr int SDA = 8, SCL = 9, RX = 18, TX = 17;
constexpr int SCK = 12, MISO = 13, MOSI = 11, SS = 10, RST = 14, BUSY = 15;
constexpr int LED = -1;
constexpr bool LED_LOW = false;
#elif CONFIG_IDF_TARGET_ESP32S2
// Wemos/Lolin S2 Mini: the blue LED is on GPIO 15.
constexpr int SDA = 8, SCL = 9, RX = 18, TX = 17;
constexpr int SCK = 12, MISO = 13, MOSI = 11, SS = 10, RST = 14, BUSY = 16;
constexpr int LED = 15;
constexpr bool LED_LOW = false;
#elif CONFIG_IDF_TARGET_ESP32C3
// ESP32-C3 SuperMini: the blue LED is on GPIO 8 (lit when low). I2C on 6/7
// as in LaneTag Station Wi-Fi; GPIO 2, 8 and 9 are strapping pins and stay free.
constexpr int SDA = 6, SCL = 7, RX = 20, TX = 21;
constexpr int SCK = 4, MISO = 5, MOSI = 3, SS = 1, RST = 0, BUSY = 10;
constexpr int LED = 8;
constexpr bool LED_LOW = true;
#elif CONFIG_IDF_TARGET_ESP32C6
// ESP32-C6 DevKitC (its RGB LED is addressable, so no status LED).
constexpr int SDA = 6, SCL = 7, RX = 4, TX = 5;
constexpr int SCK = 19, MISO = 20, MOSI = 18, SS = 21, RST = 22, BUSY = 23;
constexpr int LED = -1;
constexpr bool LED_LOW = false;
#else
// Classic ESP32 dev boards (DevKitC, DOIT, NodeMCU-32S): LED on GPIO 2.
constexpr int SDA = 21, SCL = 22, RX = 16, TX = 17;
constexpr int SCK = 18, MISO = 19, MOSI = 23, SS = 5, RST = 4, BUSY = 27;
constexpr int LED = 2;
constexpr bool LED_LOW = false;
#endif

const char *const CHIP_NAMES[] = {"auto", "pn532_i2c", "pn532_uart", "rc522", "pn5180"};
const char *const SCALE_NAMES[] = {"off", "hx711", "bluetooth"};

void setDefaults(Config &config) {
    config = Config();
    config.sda = SDA;
    config.scl = SCL;
    config.rx = RX;
    config.tx = TX;
    config.sck = SCK;
    config.miso = MISO;
    config.mosi = MOSI;
    config.ss = SS;
    config.rst = RST;
    config.busy = BUSY;
    config.led = LED;
    config.ledActiveLow = LED_LOW;
}

// A pin number, -1 for "not wired", or the old value when value is absent.
bool pin(JsonVariantConst value, int &out) {
    if (value.isNull()) return true;
    if (!value.is<int>()) return false;
    int n = value.as<int>();
#if defined(ARDUINO_ARCH_RP2040)
    if (n < -1 || n >= __GPIOCNT) return false;     // 30 pins, or 48 on the RP2350B
#else
    if (n < -1 || n > 48) return false;
#endif
    out = n;
    return true;
}

// Why the HX711 pins cannot be used, or "": both set, apart, and on no pin
// the reader setting uses (auto probes every bus) or the LED.
String hxPinClash(const Config &c) {
    if (c.hxDout < 0 || c.hxSck < 0) return "the HX711 needs hx_dout and hx_sck";
    if (c.hxDout == c.hxSck) return "hx_dout and hx_sck must be two pins";
    bool any = c.chip == ChipSetting::Auto;
    bool i2c = any || c.chip == ChipSetting::Pn532I2C;
    bool uart = any || c.chip == ChipSetting::Pn532Uart;
    bool spi = any || c.chip == ChipSetting::Rc522 || c.chip == ChipSetting::Pn5180;
    bool busy = any || c.chip == ChipSetting::Pn5180;
    struct Use {
        bool on;
        const char *key;
        int pin;
    } uses[] = {{i2c, "sda", c.sda},   {i2c, "scl", c.scl},   {uart, "rx", c.rx},     {uart, "tx", c.tx},
                {spi, "sck", c.sck},   {spi, "miso", c.miso}, {spi, "mosi", c.mosi}, {spi, "ss", c.ss},
                {spi, "rst", c.rst},   {busy, "busy", c.busy}, {true, "led", c.led}};
    for (const char *key : {"hx_dout", "hx_sck"}) {
        int p = strcmp(key, "hx_dout") == 0 ? c.hxDout : c.hxSck;
        for (const Use &u : uses)
            if (u.on && u.pin == p)
                return String(key) + " is GPIO " + p + ", which " + u.key + " uses; pick a free pin" +
                       (any ? ", or set chip to your reader so the other buses' pins are free" : "");
    }
    return "";
}

}  // namespace

const char *scaleSourceName(ScaleSource source) {
    size_t i = (size_t)source;
    return i < sizeof(SCALE_NAMES) / sizeof(SCALE_NAMES[0]) ? SCALE_NAMES[i] : "?";
}

const char *chipSettingName(ChipSetting chip) {
    size_t i = (size_t)chip;
    return i < sizeof(CHIP_NAMES) / sizeof(CHIP_NAMES[0]) ? CHIP_NAMES[i] : "?";
}

#if defined(ARDUINO_ARCH_SAMD) || defined(ARDUINO_ARCH_RP2040)
namespace {

#if defined(ARDUINO_ARCH_RP2040)
StoredConfig readRecord() {
    StoredConfig stored;
    EEPROM.begin(sizeof(StoredConfig));
    EEPROM.get(0, stored);
    return stored;
}

void writeRecord(const StoredConfig &stored) {
    EEPROM.begin(sizeof(StoredConfig));
    EEPROM.put(0, stored);
    EEPROM.commit();
}
#else
StoredConfig readRecord() { return configStore.read(); }
void writeRecord(const StoredConfig &stored) { configStore.write(stored); }
#endif

String readStored() {
    StoredConfig stored = readRecord();
    if (stored.magic != STORED_MAGIC) return "";
    stored.text[sizeof(stored.text) - 1] = 0;
    return stored.text;
}

void writeStored(const String &text) {
    StoredConfig stored = {};
    if (text.length() >= sizeof(stored.text)) return;
    stored.magic = text.length() ? STORED_MAGIC : 0;
    memcpy(stored.text, text.c_str(), text.length());
    writeRecord(stored);
}

}  // namespace

void loadConfig(Config &config) {
    setDefaults(config);
    String text = readStored();
    if (!text.length()) return;
    JsonDocument doc;
    if (deserializeJson(doc, text)) return;
    Config loaded = config;
    if (configFromJson(loaded, doc.as<JsonObjectConst>()).length() == 0) config = loaded;
}

void saveConfig(const Config &config) {
    JsonDocument doc;
    configToJson(config, doc.to<JsonObject>());
    String text;
    serializeJson(doc, text);
    writeStored(text);
}

void resetConfig() { writeStored(""); }
#else
void loadConfig(Config &config) {
    setDefaults(config);
    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, true)) return;
    String text = prefs.getString(NVS_KEY, "");
    prefs.end();
    if (!text.length()) return;
    JsonDocument doc;
    if (deserializeJson(doc, text)) return;
    Config loaded = config;
    if (configFromJson(loaded, doc.as<JsonObjectConst>()).length() == 0) config = loaded;
}

void saveConfig(const Config &config) {
    JsonDocument doc;
    configToJson(config, doc.to<JsonObject>());
    String text;
    serializeJson(doc, text);
    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, false)) return;
    prefs.putString(NVS_KEY, text);
    prefs.end();
}

void resetConfig() {
    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, false)) return;
    prefs.clear();
    prefs.end();
}
#endif

void configToJson(const Config &config, JsonObject out, ConfigPart part) {
    if (part != ConfigPart::Scale) {
        out["chip"] = chipSettingName(config.chip);
        out["sda"] = config.sda;
        out["scl"] = config.scl;
        out["rx"] = config.rx;
        out["tx"] = config.tx;
        out["sck"] = config.sck;
        out["miso"] = config.miso;
        out["mosi"] = config.mosi;
        out["ss"] = config.ss;
        out["rst"] = config.rst;
        out["busy"] = config.busy;
        out["led"] = config.led;
        out["led_active_low"] = config.ledActiveLow;
    }
    out["scale"] = scaleSourceName(config.scale);
    if (part == ConfigPart::Reader) return;
    out["scale_name"] = config.scaleName;
    out["scale_zero"] = config.scaleZero;
    out["scale_zero_device"] = config.scaleZeroDevice;
    out["hx_dout"] = config.hxDout;
    out["hx_sck"] = config.hxSck;
    out["hx_offset"] = config.hxOffset;
    out["hx_factor"] = config.hxFactor;
}

String configFromJson(Config &config, JsonObjectConst in) {
    Config next = config;
    JsonVariantConst chip = in["chip"];
    if (!chip.isNull()) {
        const char *name = chip.as<const char *>();
        bool found = false;
        for (size_t i = 0; name && i < sizeof(CHIP_NAMES) / sizeof(CHIP_NAMES[0]); i++) {
            if (strcmp(name, CHIP_NAMES[i]) == 0) {
                next.chip = (ChipSetting)i;
                found = true;
            }
        }
        if (!found) return "chip must be auto, pn532_i2c, pn532_uart, rc522 or pn5180";
    }
    const char *keys[] = {"sda", "scl", "rx", "tx", "sck", "miso", "mosi", "ss", "rst", "busy", "led"};
    int *pins[] = {&next.sda, &next.scl, &next.rx, &next.tx, &next.sck, &next.miso,
                   &next.mosi, &next.ss, &next.rst, &next.busy, &next.led};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (!pin(in[keys[i]], *pins[i])) return String(keys[i]) + " must be a GPIO number or -1";
    JsonVariantConst low = in["led_active_low"];
    if (!low.isNull()) {
        if (!low.is<bool>()) return "led_active_low must be true or false";
        next.ledActiveLow = low.as<bool>();
    }

    JsonVariantConst scale = in["scale"];
    if (!scale.isNull()) {
        const char *name = scale.as<const char *>();
        bool found = false;
        for (size_t i = 0; name && i < sizeof(SCALE_NAMES) / sizeof(SCALE_NAMES[0]); i++) {
            if (strcmp(name, SCALE_NAMES[i]) == 0) {
                next.scale = (ScaleSource)i;
                found = true;
            }
        }
        if (!found) return "scale must be off, hx711 or bluetooth";
    }
    JsonVariantConst scaleName = in["scale_name"];
    if (!scaleName.isNull()) {
        if (!scaleName.is<const char *>() || !strlen(scaleName.as<const char *>()) ||
            strlen(scaleName.as<const char *>()) > 40)
            return "scale_name must be the scale's name (or its start) or address, up to 40 characters";
        next.scaleName = scaleName.as<const char *>();
    }
    JsonVariantConst zero = in["scale_zero"];
    if (!zero.isNull()) {
        if (!zero.is<int32_t>() || zero.as<int32_t>() < -1 || zero.as<int32_t>() > 0xFFFF)
            return "scale_zero must be -1 or 0-65535";
        next.scaleZero = zero.as<int32_t>();
    }
    JsonVariantConst zeroDevice = in["scale_zero_device"];
    if (!zeroDevice.isNull()) {
        if (!zeroDevice.is<const char *>() || strlen(zeroDevice.as<const char *>()) > 20)
            return "scale_zero_device must be a Bluetooth address";
        next.scaleZeroDevice = zeroDevice.as<const char *>();
    }
    if (!pin(in["hx_dout"], next.hxDout)) return "hx_dout must be a GPIO number or -1";
    if (!pin(in["hx_sck"], next.hxSck)) return "hx_sck must be a GPIO number or -1";
    JsonVariantConst offset = in["hx_offset"];
    if (!offset.isNull()) {
        if (!offset.is<int32_t>()) return "hx_offset must be a whole number";
        next.hxOffset = offset.as<int32_t>();
    }
    JsonVariantConst factor = in["hx_factor"];
    if (!factor.isNull()) {
        if (!factor.is<float>()) return "hx_factor must be a number";
        next.hxFactor = factor.as<float>();
    }

#if defined(ARDUINO_ARCH_RP2040)
    // The core halts on a bus pin its block cannot use, and the settings
    // outlive a firmware upload, so a bad pin is refused here.
    if ((next.sda >= 0) != (next.scl >= 0)) return "sda and scl are set together";
    if (next.sda >= 0 && (next.sda % 2 != 0 || next.scl % 2 != 1 || rpI2cBlock(next.sda) != rpI2cBlock(next.scl)))
        return "sda and scl must be an I2C SDA/SCL pair of one block (e.g. 4/5 or 6/7)";
    if ((next.rx >= 0) != (next.tx >= 0)) return "rx and tx are set together";
    if (next.tx >= 0 && (next.tx % 4 != 0 || next.rx % 4 != 1 || rpUartBlock(next.tx) != rpUartBlock(next.rx)))
        return "tx and rx must be a UART TX/RX pair of one block (e.g. 0/1 or 4/5)";
    if (next.sck >= 0 || next.miso >= 0 || next.mosi >= 0) {
        if (next.sck < 0 || next.miso < 0 || next.mosi < 0) return "sck, miso and mosi are set together";
        if (next.sck % 4 != 2 || next.mosi % 4 != 3 || next.miso % 4 != 0 ||
            rpSpiBlock(next.sck) != rpSpiBlock(next.mosi) || rpSpiBlock(next.sck) != rpSpiBlock(next.miso))
            return "sck, mosi and miso must be SPI SCK/TX/RX pins of one block (e.g. 2/3/4)";
    }
#endif

    bool i2c = next.chip == ChipSetting::Auto || next.chip == ChipSetting::Pn532I2C;
    bool uart = next.chip == ChipSetting::Pn532Uart;
    bool spi = next.chip == ChipSetting::Rc522 || next.chip == ChipSetting::Pn5180;
    if (i2c && next.chip != ChipSetting::Auto && (next.sda < 0 || next.scl < 0))
        return "the PN532 on I2C needs sda and scl";
    if (uart && (next.rx < 0 || next.tx < 0)) return "the PN532 on UART needs rx and tx";
    if (spi && (next.sck < 0 || next.miso < 0 || next.mosi < 0 || next.ss < 0))
        return "the RC522 and PN5180 need sck, miso, mosi and ss";
    if (next.chip == ChipSetting::Pn5180 && next.busy < 0) return "the PN5180 needs busy";
    if (next.scale == ScaleSource::Bluetooth && !BLE_SCALE_BUILT)
        return "this board has no Bluetooth; use scale=hx711 for a wired load cell";
    if (next.scale == ScaleSource::Hx711) {
        String clash = hxPinClash(next);
        if (clash.length()) return clash;
    }
    config = next;
    return "";
}
