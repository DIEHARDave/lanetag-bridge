#include "scale.h"

#include <algorithm>

#include "hx711.h"
#include "scale_frames.h"

#ifdef HAS_BLE_SCALE
#include <NimBLEDevice.h>
#endif

namespace {

#ifdef HAS_BLE_SCALE
// Pan and nearby are written by NimBLE's task and read by loop().
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
#define LOCK() portENTER_CRITICAL(&mux)
#define UNLOCK() portEXIT_CRITICAL(&mux)
#else
#define LOCK()
#define UNLOCK()
#endif

struct Pan {
    bool known = false;
    ScaleFrame frame;
    uint32_t at = 0;
    // Counts the times the weight moved (frames that were not settled): a
    // host that sent a weight can tell the spool was lifted since.
    uint32_t moves = 0;
};
Pan pan;

enum class State { Off, Waiting, Searching, Connecting, Connected };
State state = State::Off;
uint32_t stateAt = 0;
String device, address, lastError;
ScaleFamily family = ScaleFamily::None;

Pan snapshot() {
    LOCK();
    Pan copy = pan;
    UNLOCK();
    return copy;
}

void clearPan() {
    LOCK();
    pan.known = false;
    UNLOCK();
}

void setState(State next) {
    state = next;
    stateAt = millis();
}

// HX711 load cell: the last second of raw readings (10 a second).
Hx711 hx;
constexpr int HX_WINDOW = 10;
// The weight given: the mean of the last few readings.
constexpr int HX_AVERAGE = 5;
// A weight is settled when the last second spreads over no more grams than
// this.
constexpr float HX_STEADY = 3;
// Calibrating needs at least this many raw counts between the empty pan and
// the known weight.
constexpr float HX_MIN_SPAN = 500;
int32_t hxRaw[HX_WINDOW];
int hxCount = 0, hxNext = 0;
bool hxSettled = false;

// The mean of the last n raw readings.
float hxMean(int n) {
    double sum = 0;
    for (int i = 0; i < n; i++) sum += hxRaw[(hxNext - 1 - i + HX_WINDOW) % HX_WINDOW];
    return sum / n;
}

void hxLoop(const Config &cfg) {
    int32_t raw;
    if (!hx.poll(raw)) return;
    hxRaw[hxNext] = raw;
    hxNext = (hxNext + 1) % HX_WINDOW;
    if (hxCount < HX_WINDOW) hxCount++;
    if (cfg.hxFactor == 0 || hxCount < HX_AVERAGE) return;
    float lo = 1e12, hi = -1e12;
    for (int i = 0; i < hxCount; i++) {
        float g = (hxRaw[i] - cfg.hxOffset) / cfg.hxFactor;
        lo = std::min(lo, g);
        hi = std::max(hi, g);
    }
    bool settled = hxCount == HX_WINDOW && hi - lo <= HX_STEADY;
    int32_t weight = lroundf((hxMean(HX_AVERAGE) - cfg.hxOffset) / cfg.hxFactor);
    // Moving counts once per lift or set-down, not per noisy reading.
    if (hxSettled && !settled) pan.moves++;
    pan.known = true;
    pan.frame.family = ScaleFamily::Hx711;
    pan.frame.value = weight;
    pan.frame.settled = settled;
    pan.frame.masked = false;
    pan.at = millis();
    hxSettled = settled;
}

#ifdef HAS_BLE_SCALE

// Renpho ES-SNG01: commands (tare) on 1A11 of service 1A10.
const NimBLEUUID RENPHO_SERVICE((uint16_t)0x1A10);
const NimBLEUUID RENPHO_COMMANDS((uint16_t)0x1A11);
const uint8_t RENPHO_TARE[] = {0x55, 0xAA, 0x97, 0x00, 0x01, 0x01, 0x98};
constexpr uint8_t RENPHO_POWER_OFF = 0x1B;
// Renpho's Bluetooth company id, in its scales' advertisements.
constexpr uint16_t RENPHO_COMPANY = 0x1A10;
// TI's firmware update service (Renpho): never touched.
const NimBLEUUID TI_OAD("f000ffc0-0451-4000-b000-000000000000");

constexpr uint32_t CONNECT_TIMEOUT = 5000;
constexpr uint32_t RETRY_PAUSE = 1000;
// A search scan runs this long, then starts again (fresh signal strengths).
constexpr uint32_t SCAN_TIME = 30000;

// AiLink zero: the scale goes quiet when nothing changes. Quiet after a frame
// it did not call settled is an empty pan (it never calls an empty pan
// settled), so that value is the mask; a resting drift of up to DRIFT grams
// moves it. A link that dropped within FOLLOW_UP of the last frame may have
// lost the frame that followed, so that rest does not count.
constexpr uint32_t RESTING = 4000;
constexpr uint32_t FOLLOW_UP = 1500;
constexpr int DRIFT = 60;

// Scales seen while searching, for the host to pick from.
constexpr size_t NEARBY = 6;
constexpr uint32_t NEARBY_AGE = 60000;
enum Why : uint8_t {
    WhyNone = 0,
    WhyWeighing,        // advertises a weighing service (181D, 181B, FFB0)
    WhyAiLink,          // the AiLink module's services
    WhyRenpho,          // Renpho's company id
    WhyName,            // its name looks like a scale's
    WhySerial,          // a serial-bridge service cheap scales use (maybe)
};
const char *whyText(uint8_t why) {
    switch (why) {
    case WhyWeighing: return "weighing service";
    case WhyAiLink: return "AiLink scale";
    case WhyRenpho: return "Renpho device";
    case WhyName: return "name looks like a scale";
    case WhySerial: return "maybe (serial service)";
    default: return "";
    }
}

struct Seen {
    char name[32];
    char address[18];
    int8_t rssi;
    uint8_t why;
    uint32_t at;
};
Seen seen[NEARBY];
volatile bool found = false;
volatile bool linkUp = false;       // onConnect, before discovery
volatile bool linkDown = false;     // onDisconnect / onConnectFail
NimBLEAddress foundAddress;
char foundName[32];
// What the settings ask for, lower case: a name's start, or an address.
char wanted[48];
String configuredName;

NimBLEClient *client = nullptr;
NimBLERemoteCharacteristic *renphoCommands = nullptr;
// AiLink: the time of the frame held when the link dropped too soon after
// it (0: none). That frame may not be what the scale shows.
uint32_t cutOffFrame = 0;
bool isCutOff(const Pan &p) { return cutOffFrame && p.at == cutOffFrame; }

void lower(char *text) {
    for (; *text; text++) *text = tolower((unsigned char)*text);
}

uint8_t rank(const NimBLEAdvertisedDevice *dev, const std::string &name, bool renpho) {
    int aiLink = 0;
    bool serial = false, weighing = false;
    for (int i = 0; i < dev->getServiceUUIDCount(); i++) {
        NimBLEUUID u = dev->getServiceUUID(i);
        for (uint16_t w : {0x181D, 0x181B, 0xFFB0})
            if (u == NimBLEUUID(w)) weighing = true;
        for (uint16_t a : {0xFFE0, 0xFEE0, 0xF0A0})
            if (u == NimBLEUUID(a)) aiLink++;
        for (uint16_t s : {0xFFE0, 0xFFF0, 0xFEE0, 0xAE00})
            if (u == NimBLEUUID(s)) serial = true;
    }
    if (weighing) return WhyWeighing;
    if (aiLink >= 2) return WhyAiLink;
    if (renpho) return WhyRenpho;
    char low[32];
    strlcpy(low, name.c_str(), sizeof(low));
    lower(low);
    for (const char *word : {"scale", "weight", "waage", "balance", "ailink", "etekcity", "chipsea", "renpho",
                             "eufy", "kitchen", "es-sng", "esn"})
        if (strstr(low, word)) return WhyName;
    return serial ? WhySerial : WhyNone;
}

void remember(const NimBLEAdvertisedDevice *dev, const std::string &name, uint8_t why) {
    std::string addr = dev->getAddress().toString();
    uint32_t now = millis();
    LOCK();
    Seen *slot = nullptr;
    for (Seen &s : seen)
        if (!strcmp(s.address, addr.c_str())) slot = &s;
    if (!slot) {
        // A free entry, else the oldest.
        slot = &seen[0];
        for (Seen &s : seen)
            if (!s.address[0] || s.at < slot->at) slot = &s;
    }
    strlcpy(slot->name, name.c_str(), sizeof(slot->name));
    strlcpy(slot->address, addr.c_str(), sizeof(slot->address));
    slot->rssi = dev->getRSSI();
    slot->why = why;
    slot->at = now;
    UNLOCK();
}

class ScanCallbacks : public NimBLEScanCallbacks {
    void onResult(const NimBLEAdvertisedDevice *dev) override {
        std::string name = dev->getName();
        std::string maker = dev->getManufacturerData();
        bool renpho = maker.size() >= 2 && (uint8_t)maker[0] == (RENPHO_COMPANY & 0xFF) &&
                      (uint8_t)maker[1] == (RENPHO_COMPANY >> 8);
        uint8_t why = rank(dev, name, renpho);
        if (why) remember(dev, name, why);
        if (found) return;
        char low[32], addr[18];
        strlcpy(low, name.c_str(), sizeof(low));
        lower(low);
        strlcpy(addr, dev->getAddress().toString().c_str(), sizeof(addr));
        lower(addr);
        bool match = wanted[0] && ((low[0] && !strncmp(low, wanted, strlen(wanted))) || !strcmp(addr, wanted));
        // An unnamed Renpho scale while the default is set.
        if (!match && !(renpho && !low[0] && !strcmp(wanted, "es-sng01"))) return;
        foundAddress = dev->getAddress();
        strlcpy(foundName, name.empty() ? addr : name.c_str(), sizeof(foundName));
        found = true;
        NimBLEDevice::getScan()->stop();
    }
} scanCallbacks;

class ClientCallbacks : public NimBLEClientCallbacks {
    void onConnect(NimBLEClient *) override { linkUp = true; }
    void onConnectFail(NimBLEClient *, int) override { linkDown = true; }
    void onDisconnect(NimBLEClient *, int) override { linkDown = true; }
} clientCallbacks;

void onData(NimBLERemoteCharacteristic *, uint8_t *data, size_t length, bool) {
    ScaleFrame frame;
    if (decodeScaleFrame(data, length, frame)) {
        LOCK();
        if (!frame.settled) pan.moves++;
        pan.known = true;
        pan.frame = frame;
        pan.at = millis();
        UNLOCK();
    } else if (length >= 3 && data[0] == 0x55 && data[2] == RENPHO_POWER_OFF) {
        clearPan();
    }
}

// A scale matched before its name came in (Renpho scales put the name in
// the scan response) is known only by its address: ask the scale for its
// name (Generic Access, Device Name), else use the name set in the settings.
void nameFromScale() {
    if (!device.equalsIgnoreCase(address)) return;
    std::string name = client->getValue(NimBLEUUID((uint16_t)0x1800), NimBLEUUID((uint16_t)0x2A00));
    while (!name.empty() && (name.back() == '\0' || isspace((unsigned char)name.back()))) name.pop_back();
    if (!name.empty()) device = name.c_str();
    else if (!configuredName.equalsIgnoreCase(address)) device = configuredName;
}

void startSearch() {
    found = false;
    linkUp = false;
    linkDown = false;
    renphoCommands = nullptr;
    NimBLEDevice::getScan()->start(SCAN_TIME, false, true);
    setState(State::Searching);
}

// After the link is up: listen to everything the scale notifies (each
// family uses its own characteristic) and find Renpho's command input.
bool subscribe() {
    int listening = 0;
    const std::vector<NimBLERemoteService *> &services = client->getServices(true);
    for (NimBLERemoteService *service : services) {
        if (service->getUUID() == TI_OAD) continue;
        const std::vector<NimBLERemoteCharacteristic *> &chars = service->getCharacteristics(true);
        for (NimBLERemoteCharacteristic *c : chars) {
            if (!c->canNotify() && !c->canIndicate()) continue;
            if (c->subscribe(c->canNotify(), onData)) listening++;
        }
        if (service->getUUID() == RENPHO_SERVICE) renphoCommands = service->getCharacteristic(RENPHO_COMMANDS);
    }
    if (!listening) lastError = device + " sends nothing to listen to; not a scale the bridge reads";
    return listening > 0;
}

// AiLink: learn the zero from the pan resting.
void learnZero(Config &cfg) {
    Pan now = snapshot();
    if (!now.known || !now.frame.masked || now.frame.settled || isCutOff(now)) return;
    if (millis() - now.at < RESTING) return;
    int32_t mask = now.frame.value;
    bool known = cfg.scaleZero >= 0 && cfg.scaleZeroDevice == address;
    if (known) {
        int32_t drift = mask ^ cfg.scaleZero;
        if (drift <= 0 || drift > DRIFT) return;
    }
    cfg.scaleZero = mask;
    cfg.scaleZeroDevice = address;
    saveConfig(cfg);
}

void bleBegin(const Config &cfg) {
    configuredName = cfg.scaleName;
    strlcpy(wanted, cfg.scaleName.c_str(), sizeof(wanted));
    lower(wanted);
    NimBLEDevice::init("");
    NimBLEScan *scan = NimBLEDevice::getScan();
    scan->setScanCallbacks(&scanCallbacks, true);
    scan->setActiveScan(true);
    // No Wi-Fi shares the radio here, so the scan can listen half the time.
    scan->setInterval(160);
    scan->setWindow(80);
    scan->setMaxResults(0);
    client = NimBLEDevice::createClient();
    client->setClientCallbacks(&clientCallbacks, false);
    client->setConnectTimeout(CONNECT_TIMEOUT);
    startSearch();
}

void bleLoop(Config &cfg) {
    if (linkDown) {
        linkDown = false;
        if (state == State::Connected || state == State::Connecting) {
            Pan now = snapshot();
            cutOffFrame = now.known && millis() - now.at < FOLLOW_UP ? now.at : 0;
            setState(State::Waiting);
        }
    }
    if (family == ScaleFamily::AiLink) learnZero(cfg);
    switch (state) {
    case State::Off:
        return;
    case State::Waiting:
        if (millis() - stateAt > RETRY_PAUSE) startSearch();
        return;
    case State::Searching:
        if (found) {
            String next = foundAddress.toString().c_str();
            // Another scale: nothing of the last one's pan is true for it.
            if (next != address) {
                clearPan();
                family = ScaleFamily::None;
            }
            device = foundName;
            address = next;
            lastError = "";
            if (client->connect(foundAddress, true, true)) {
                setState(State::Connecting);
            } else {
                lastError = "could not connect to " + device;
                setState(State::Waiting);
            }
        } else if (!NimBLEDevice::getScan()->isScanning()) {
            startSearch();
        }
        return;
    case State::Connecting:
        if (linkUp) {
            linkUp = false;
            if (subscribe()) {
                nameFromScale();
                setState(State::Connected);
            } else {
                client->disconnect();
                setState(State::Waiting);
            }
        } else if (millis() - stateAt > CONNECT_TIMEOUT + 2000) {
            client->cancelConnect();
            lastError = "no answer from " + device;
            setState(State::Waiting);
        }
        return;
    case State::Connected: {
        Pan now = snapshot();
        if (now.known) family = now.frame.family;
        return;
    }
    }
}

#endif  // HAS_BLE_SCALE

// The grams on the pan, if the scale's zero is known.
bool grams(const Config &cfg, const Pan &p, int32_t &out) {
    if (!p.known) return false;
    if (!p.frame.masked) {
        out = p.frame.value;
        return true;
    }
    if (cfg.scaleZero < 0 || cfg.scaleZeroDevice != address) return false;
    out = p.frame.value ^ cfg.scaleZero;
    return true;
}

}  // namespace

void Scale::begin(Config &config) {
    config_ = &config;
    switch (config.scale) {
    case ScaleSource::Hx711:
        device = "HX711";
        family = ScaleFamily::Hx711;
        if (hx.begin(config.hxDout, config.hxSck)) setState(State::Connected);
        else lastError = "the HX711 pins are not set";
        return;
    case ScaleSource::Bluetooth:
#ifdef HAS_BLE_SCALE
        bleBegin(config);
#endif
        return;
    case ScaleSource::Off:
        return;
    }
}

void Scale::loop() {
    if (!config_ || state == State::Off) return;
    if (config_->scale == ScaleSource::Hx711) {
        hxLoop(*config_);
        return;
    }
#ifdef HAS_BLE_SCALE
    bleLoop(*config_);
#endif
}

void Scale::status(JsonObject out) {
    const Config &cfg = *config_;
    out["source"] = scaleSourceName(cfg.scale);
    if (cfg.scale == ScaleSource::Off) {
        out["state"] = "off";
        return;
    }
    bool wired = cfg.scale == ScaleSource::Hx711;
    bool up = state == State::Connected && (!wired || hx.alive());
    if (wired) {
        out["state"] = state != State::Connected ? "off" : hx.alive() ? "connected" : "no_answer";
    } else {
        out["state"] = state == State::Connected    ? "connected"
                       : state == State::Connecting ? "connecting"
                                                    : "searching";
    }
    if (device.length()) out["device"] = device;
    if (address.length()) out["address"] = address;
    if (family != ScaleFamily::None) out["family"] = scaleFamilyName(family);
    if (wired) out["calibrated"] = cfg.hxFactor != 0;
    Pan now = snapshot();
    int32_t weight;
    if (up && now.known) {
        if (grams(cfg, now, weight)) {
            out["grams"] = weight;
            out["settled"] = now.frame.settled;
            out["age"] = millis() - now.at;
        } else {
            out["needs_zero"] = true;
        }
    }
    out["moves"] = now.moves;
#ifdef HAS_BLE_SCALE
    // Tare: Renpho's command, or (AiLink) the empty pan taken as zero.
    out["can_tare"] = wired ? hx.alive() : up && (renphoCommands || family == ScaleFamily::AiLink);
#else
    out["can_tare"] = up;
#endif
    if (lastError.length()) out["error"] = lastError;
}

void Scale::nearby(JsonArray out) {
#ifdef HAS_BLE_SCALE
    Seen copy[NEARBY];
    LOCK();
    memcpy(copy, seen, sizeof(copy));
    UNLOCK();
    // Likely scales first, then the strongest signal.
    std::sort(copy, copy + NEARBY, [](const Seen &a, const Seen &b) {
        bool likelyA = a.why && a.why != WhySerial, likelyB = b.why && b.why != WhySerial;
        return likelyA != likelyB ? likelyA : a.rssi > b.rssi;
    });
    uint32_t now = millis();
    for (const Seen &s : copy) {
        if (!s.address[0] || now - s.at > NEARBY_AGE) continue;
        JsonObject o = out.add<JsonObject>();
        // Copies: copy[] is gone by the time the answer is written.
        o["name"] = String(s.name);
        o["address"] = String(s.address);
        o["rssi"] = s.rssi;
        o["why"] = whyText(s.why);
    }
#else
    (void)out;
#endif
}

String Scale::tare() {
    Config &cfg = *config_;
    if (cfg.scale == ScaleSource::Off) return "no scale is set up (scale=off)";
    if (cfg.scale == ScaleSource::Hx711) {
        if (!hx.alive()) return "no answer from the HX711; check its wiring";
        if (hxCount < HX_WINDOW) return "wait a second for the readings";
        cfg.hxOffset = lroundf(hxMean(HX_WINDOW));
        saveConfig(cfg);
        hxCount = 0;    // readings start again from the new zero
        clearPan();
        return "";
    }
#ifdef HAS_BLE_SCALE
    if (state != State::Connected) return "the scale is not connected";
    if (family == ScaleFamily::AiLink) {
        // The scale cannot be told; the bridge takes what it shows as zero.
        Pan now = snapshot();
        if (!now.known || now.frame.settled || isCutOff(now) || millis() - now.at < FOLLOW_UP)
            return "wait until the empty pan has rested for a moment";
        cfg.scaleZero = now.frame.value;
        cfg.scaleZeroDevice = address;
        saveConfig(cfg);
        return "";
    }
    if (!renphoCommands) return "use the scale's own Tare button";
    if (!renphoCommands->writeValue(RENPHO_TARE, sizeof(RENPHO_TARE), true)) return "the scale did not take the tare";
    return "";
#else
    return "this board has no Bluetooth";
#endif
}

String Scale::calibrate(float weight) {
    Config &cfg = *config_;
    if (cfg.scale != ScaleSource::Hx711) return "only a wired load cell (scale=hx711) is calibrated";
    if (!hx.alive()) return "no answer from the HX711; check its wiring";
    if (weight <= 0) return "give the known weight in grams";
    if (hxCount < HX_WINDOW) return "wait a second for the readings";
    float span = hxMean(HX_WINDOW) - cfg.hxOffset;
    if (fabsf(span) < HX_MIN_SPAN) return "the load cell barely moved: tare with the pan empty, then put the known weight on";
    cfg.hxFactor = span / weight;
    saveConfig(cfg);
    hxCount = 0;
    return "";
}
