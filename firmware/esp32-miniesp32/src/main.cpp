// Dell USB-PD adapter - ESP32 firmware for the MiniESP32 V2.2 PD.
//
// - Plug & play: after power-up the PD charger is asked for its capabilities, 20 V is negotiated and the ID
//   image is chosen from the current it offers. The plug stays dead (0 V) until a laptop is detected by its
//   pull-up on the ID line; then the output is switched on and the laptop reads the ID. When the laptop is
//   unplugged, the output goes off again.
// - The ESP32 emulates the Dell adapter ID chip (DS2501/DS2502) on GPIO17. Never report more watts than the
//   charger can deliver at 20 V.
// - Control via WiFi (WiFiManager portal "MiniESP32-DellPD", non-blocking), plain-text HTTP, ArduinoOTA.
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ArduinoOTA.h>
#include <WiFiManager.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include "Config.h"
#include "DellIdImage.h"
#include "EventLog.h"
#include "OneWireMaster.h"
#include "OneWireSlave.h"
#include "PdControl.h"

namespace {

enum class Stage : uint8_t { Off, Waiting, Laptop20V };

const char *stageText(Stage s) {
    switch (s) {
        case Stage::Off: return "off";
        case Stage::Waiting: return "waiting for a laptop (plug at 0 V)";
        case Stage::Laptop20V: return "20 V (laptop connected)";
    }
    return "?";
}

class App {
public:
    void setup() {
        pinMode(cfg::kPinVoutEn, OUTPUT);
        digitalWrite(cfg::kPinVoutEn, LOW);  // output off right away
        pinMode(cfg::kPinLed, OUTPUT);
        digitalWrite(cfg::kPinLed, LOW);
        Serial.begin(115200);
        delay(200);
        log_.printf("Dell USB-PD adapter starting, reset reason: %s", resetReason());

        for (const DellIdImage *img : {&images::w45(), &images::w65(), &images::w90()})
            log_.printf("Image %s: ROM CRC %s", img->name(), img->romCrcOk() ? "ok" : "ERROR");

        // Start the ID emulation first: it runs independently of WiFi and PD.
        slave_.begin(cfg::kPinOneWire, &images::w65());
        log_.printf("1-Wire slave active on GPIO%u", cfg::kPinOneWire);

        if (pd_.begin()) {
            log_.add("PD source found");
            log_.add(pd_.report());
            selectImage();
            autoStep();  // before WiFi: the adapter must also work on the road without WiFi
        } else {
            log_.add("No PD contract (e.g. PC USB port). Output stays off.");
        }

        startWifi();
        startOta();
        startWeb();
        startWatchdog();
    }

    void loop() {
        esp_task_wdt_reset();
        wm_.process();
        server_.handleClient();
        ArduinoOTA.handle();
        if (millis() - lastAutoStep_ >= cfg::kProbeIntervalMs) {
            lastAutoStep_ = millis();
            watchPd();
            autoStep();
        }
        updateLed();
        delay(2);
    }

private:
    // ---------------- PD / output ----------------

    // Power level the charger can deliver at 20 V (0 = none). At 20 V from the live contract, otherwise from
    // the 20 V PDO the charger offers.
    uint8_t capabilityWatt() {
        if (!pd_.present() || !pd_.pdActive()) return 0;
        uint32_t mA = pd_.volts() == 20 ? pd_.currentLimit_mA() : 0;
        if (mA == 0) mA = pd_.fixedPdoCurrent_mA(20000);
        if (mA >= cfg::kMinCurrent90W_mA) return 90;
        if (mA >= cfg::kMinCurrent65W_mA) return 65;
        if (mA >= cfg::kMinCurrent45W_mA) return 45;
        return 0;
    }

    bool requestVoltage(uint8_t v) {
        const bool ok = pd_.requestVoltage(v);  // switches the output off first
        log_.printf("PD: request %u V -> %s, status 0x%02X, current limit %u mA", v, ok ? "ok" : "ERROR",
                    pd_.statusRaw(), pd_.currentLimit_mA());
        return ok;
    }

    // Pick the image matching the charger (auto) or the forced one.
    void selectImage() {
        uint8_t watt = forcedWatt_;
        if (!watt) {
            watt = capabilityWatt();
            if (!watt) watt = 65;  // 20 V output is locked anyway
        }
        const DellIdImage *img = images::forWatt(watt);
        if (img && img != slave_.image()) {
            slave_.setImage(img);
            log_.printf("ID image: %s%s", img->name(), forcedWatt_ ? " (forced)" : " (auto)");
        }
    }

    // Reason why 20 V must not be switched to the plug ("" = allowed).
    String outputBlocker(bool force) {
        if (!pd_.present()) return "no PD charger";
        if (!pd_.pdActive()) return "no active PD contract";
        const uint8_t cap = capabilityWatt();
        if (!cap) return "charger delivers less than 2.25 A at 20 V";
        if (slave_.image()->watt() > cap && !force)
            return String("ID reports ") + slave_.image()->watt() + " W, charger only " + cap + " W (force=1 to override)";
        return "";
    }

    // Output off, 20 V negotiated in the background, waiting for a laptop.
    void enterWaiting(const char *why) {
        pd_.setOutput(false);
        if (pd_.volts() != 20 && !requestVoltage(20)) {
            stage_ = Stage::Off;
            return;
        }
        selectImage();
        stage_ = Stage::Waiting;
        presentCount_ = absentCount_ = 0;
        log_.printf("Plug off, waiting for a laptop (%s)", why);
    }

    void enterLaptop(const char *why) {
        selectImage();
        const String blocker = outputBlocker(false);
        if (blocker.length()) {
            log_.printf("20 V refused: %s", blocker.c_str());
            return;
        }
        if (pd_.volts() != 20 && !requestVoltage(20)) {
            enterWaiting("20 V request failed");
            return;
        }
        pd_.setOutput(true);  // the laptop sees power appear and reads the ID
        stage_ = Stage::Laptop20V;
        presentCount_ = absentCount_ = 0;
        log_.printf("20 V on the plug (%s), ID %u W", why, slave_.image()->watt());
    }

    // Plug & play state machine, called every kProbeIntervalMs.
    void autoStep() {
        if (!autoOutput_ || !pd_.present()) return;

        const int16_t rise = slave_.probeRise();
        lastRise_ = rise;
        if (rise >= 0 && rise <= cfg::kLaptopRiseMax_x100ns) {
            if (presentCount_ < 255) ++presentCount_;
            absentCount_ = 0;
        } else if (rise >= 0) {
            if (absentCount_ < 255) ++absentCount_;
            presentCount_ = 0;
        }

        switch (stage_) {
            case Stage::Off:
                if (!capabilityWatt()) {
                    const String why = outputBlocker(false);
                    if (why != lastBlocker_) log_.printf("Auto mode waits: %s", why.c_str());
                    lastBlocker_ = why;
                    return;
                }
                lastBlocker_ = "";
                enterWaiting("start");
                break;
            case Stage::Waiting:
                if (presentCount_ >= cfg::kPresentProbes) enterLaptop("laptop detected");
                break;
            case Stage::Laptop20V:
                if (absentCount_ >= cfg::kAbsentProbes) enterWaiting("laptop unplugged");
                break;
        }
    }

    void watchPd() {
        if (pd_.output() && !pd_.pdActive()) {
            pd_.setOutput(false);
            pd_.invalidate();  // CH224Q falls back to 9 V; the auto mode starts over
            stage_ = Stage::Off;
            log_.add("PD contract lost -> output OFF");
        }
    }

    void pauseAuto(const char *why) {
        if (autoOutput_) log_.printf("Auto mode paused (%s)", why);
        autoOutput_ = false;
        stage_ = Stage::Off;
    }

    void updateLed() {
        // LED: on = 20 V, slow blink = waiting for a laptop, off = off; short inverse flash on every 1-Wire session
        const uint32_t n = slave_.sessionCount();
        if (n != lastSessions_) {
            lastSessions_ = n;
            ledFlashUntil_ = millis() + 80;
        }
        bool on = false;
        if (stage_ == Stage::Waiting) on = (millis() / 500) % 2;
        else if (pd_.output()) on = true;
        const bool flash = static_cast<int32_t>(ledFlashUntil_ - millis()) > 0;
        digitalWrite(cfg::kPinLed, (on != flash) ? HIGH : LOW);
    }

    // ---------------- WiFi / OTA / watchdog ----------------

    void startWifi() {
        WiFi.mode(WIFI_STA);
        WiFi.setHostname(cfg::kHostname);
        wm_.setConfigPortalBlocking(false);  // the loop (auto mode) keeps running while the portal is open
        wm_.setConnectTimeout(10);
        wm_.setConfigPortalTimeout(180);
        if (wm_.autoConnect(cfg::kApName)) {
            log_.printf("WiFi connected, IP %s", WiFi.localIP().toString().c_str());
        } else {
            log_.printf("WiFi not connected, setup portal \"%s\" open for 3 min", cfg::kApName);
        }
        WiFi.setAutoReconnect(true);
    }

    void startOta() {
        ArduinoOTA.setHostname(cfg::kHostname);
        ArduinoOTA.onStart([this]() {
            pd_.setOutput(false);
            slave_.pause();
            esp_task_wdt_delete(nullptr);  // the upload blocks the loop for several seconds
            log_.add("OTA update starting, output OFF");
        });
        ArduinoOTA.onError([this](ota_error_t e) {
            log_.printf("OTA error %d -> restart", static_cast<int>(e));
            delay(200);
            ESP.restart();  // back to a clean state (watchdog re-armed, emulation running)
        });
        ArduinoOTA.begin();
    }

    // Loop watchdog: if the loop task hangs for 10 s (HTTP and OTA would be dead), the ESP32 restarts.
    void startWatchdog() {
        esp_task_wdt_config_t c = {};
        c.timeout_ms = 10000;
        c.idle_core_mask = 1u << 0;  // keep watching the idle task of core 0 like the Arduino default
        c.trigger_panic = true;
        if (esp_task_wdt_reconfigure(&c) != ESP_OK) esp_task_wdt_init(&c);
        esp_task_wdt_add(nullptr);
        log_.add("Loop watchdog armed (10 s)");
    }

    static const char *resetReason() {
        switch (esp_reset_reason()) {
            case ESP_RST_POWERON: return "power-on";
            case ESP_RST_SW: return "software restart";
            case ESP_RST_PANIC: return "panic/exception";
            case ESP_RST_INT_WDT: return "interrupt watchdog";
            case ESP_RST_TASK_WDT: return "task watchdog (loop hung)";
            case ESP_RST_WDT: return "other watchdog";
            case ESP_RST_BROWNOUT: return "brown-out";
            case ESP_RST_EXT: return "external reset";
            default: return "other";
        }
    }

    // ---------------- HTTP ----------------

    void send(const String &body) { server_.send(200, "text/plain; charset=utf-8", body); }

    void startWeb() {
        server_.on("/", [this]() { send(help()); });
        server_.on("/status", [this]() { send(status()); });
        server_.on("/log", [this]() {
            if (server_.hasArg("clear")) {
                log_.clear();
                slave_.clearLog();
                send("Log cleared\n");
                return;
            }
            send(log_.dump() + "\n" + sessions(OneWireSlave::kLogSize));
        });
        server_.on("/pd", [this]() {
            const int v = server_.arg("v").toInt();
            if (v != 5 && v != 9 && v != 12 && v != 15 && v != 20) return send("v = 5|9|12|15|20\n");
            pauseAuto("manual voltage");
            requestVoltage(static_cast<uint8_t>(v));
            selectImage();
            send(status());
        });
        server_.on("/out", [this]() {
            const String on = server_.arg("on");
            if (on == "0") {
                pd_.setOutput(false);
                pauseAuto("output switched off manually");
                log_.add("Output OFF (manual)");
            } else if (on == "1") {
                autoOutput_ = true;
                stage_ = Stage::Off;
                log_.add("Auto mode on");
                autoStep();
            } else if (on == "20") {
                pauseAuto("manual 20 V");
                const String why = outputBlocker(server_.arg("force") == "1");
                if (why.length()) {
                    log_.printf("Manual 20 V refused: %s", why.c_str());
                    return send("REFUSED: " + why + "\n");
                }
                if (pd_.volts() != 20 && !requestVoltage(20)) return send("REFUSED: 20 V request failed\n");
                pd_.setOutput(true);
                log_.add("Output ON at 20 V (manual)");
            } else {
                return send("on = 0 (off, auto paused) | 1 (auto mode) | 20 (manual 20 V now, &force=1)\n");
            }
            send(status());
        });
        server_.on("/id", [this]() {
            const String w = server_.arg("w");
            if (w == "auto") forcedWatt_ = 0;
            else if (w == "45" || w == "65" || w == "90") forcedWatt_ = static_cast<uint8_t>(w.toInt());
            else return send("w = auto|45|65|90\n");
            const DellIdImage *before = slave_.image();
            selectImage();
            if (slave_.image() != before && stage_ == Stage::Laptop20V) {
                // the laptop only reads the ID when power appears: replug electrically
                enterWaiting("ID changed");  // laptop still detected -> back on in ~1 s and it reads the new ID
            }
            send(status());
        });
        server_.on("/read", [this]() { send(readAsMaster()); });
        server_.on("/reboot", [this]() {
            pd_.setOutput(false);
            send("Rebooting\n");
            delay(200);
            ESP.restart();
        });
        server_.begin();
        log_.add("HTTP server on port 80");
    }

    String help() {
        return String("Dell USB-PD adapter (MiniESP32)\n") +
               "/status              state (PD, PDOs, ID image, output, laptop detection, 1-Wire)\n"
               "/log[?clear=1]       events + 1-Wire sessions (what the laptop read)\n"
               "/out?on=1            auto mode: plug off, 20 V while a laptop is detected (default)\n"
               "/out?on=0            output off, auto mode paused until restart\n"
               "/out?on=20           manual 20 V now (auto paused; &force=1)\n"
               "/pd?v=20             request a voltage manually (5|9|12|15|20, auto paused)\n"
               "/id?w=auto|45|65|90  select ID image\n"
               "/read                read a real ID chip on GPIO17 as master (test with a genuine adapter)\n"
               "/reboot\n";
    }

    String status() {
        String r;
        char line[192];
        snprintf(line, sizeof(line), "Uptime %lu s, WiFi %s (%s), RSSI %d dBm\n", millis() / 1000,
                 WiFi.isConnected() ? "connected" : "disconnected", WiFi.localIP().toString().c_str(), WiFi.RSSI());
        r += line;
        r += pd_.report();
        const uint8_t cap = capabilityWatt();
        snprintf(line, sizeof(line), "Charger is good for: %s\n", cap ? (String(cap) + " W at 20 V").c_str() : "nothing (20 V locked)");
        r += line;
        const DellIdImage *img = slave_.image();
        snprintf(line, sizeof(line), "ID image: %s (%s), string \"%.40s\"\n", img->name(), forcedWatt_ ? "forced" : "auto",
                 reinterpret_cast<const char *>(img->mem()));
        r += line;
        snprintf(line, sizeof(line), "Output: %s at %u V | mode: %s | stage: %s\n", pd_.output() ? "ON" : "OFF",
                 pd_.volts(), autoOutput_ ? "auto" : "manual (auto paused)", stageText(stage_));
        r += line;
        char rise[16];
        if (lastRise_ >= 0) snprintf(rise, sizeof(rise), "%d.%d us", lastRise_ / 10, lastRise_ % 10);
        else snprintf(rise, sizeof(rise), "n/a");
        snprintf(line, sizeof(line), "Laptop detection: ID line rise %s (laptop if <= %d.%d us), present %u / absent %u\n",
                 rise, cfg::kLaptopRiseMax_x100ns / 10, cfg::kLaptopRiseMax_x100ns % 10, presentCount_, absentCount_);
        r += line;
        snprintf(line, sizeof(line), "1-Wire GPIO%u: %lu sessions, %lu wake-ups, %lu noise mutes%s\n", cfg::kPinOneWire,
                 static_cast<unsigned long>(slave_.sessionCount()), static_cast<unsigned long>(slave_.wakeCount()),
                 static_cast<unsigned long>(slave_.muteCount()), slave_.paused() ? " (paused)" : "");
        r += line;
        r += sessions(8);
        return r;
    }

    String sessions(size_t max) {
        OwSession s[OneWireSlave::kLogSize];
        const size_t n = slave_.copyLog(s, max < OneWireSlave::kLogSize ? max : OneWireSlave::kLogSize);
        String r = "Recent 1-Wire queries (time s | reset us | ROM | memory @addr | read | result):\n";
        if (!n) r += "  none\n";
        char line[160];
        for (size_t i = 0; i < n; ++i) {
            const OwSession &e = s[i];
            char result[64];
            if (e.masterFinished())
                snprintf(result, sizeof(result), "ok, laptop done after %u byte%s", e.sent, e.sent == 1 ? "" : "s");
            else
                snprintf(result, sizeof(result), "%s", owEndText(e.end));
            char read[20];
            snprintf(read, sizeof(read), e.text[0] ? "\"%s\"" : "%s", e.text[0] ? e.text : "-");
            snprintf(line, sizeof(line), "  %8.1f | %4u | %02X | %02X @%04X | %3u %-14s | %s\n", e.ms / 1000.0, e.resetUs,
                     e.romCmd, e.memCmd, e.addr, e.sent, read, result);
            r += line;
        }
        return r;
    }

    // Read a real ID chip on GPIO17 as master (emulation paused meanwhile).
    String readAsMaster() {
        String r;
        char line[96];
        slave_.pause();
        OneWireMaster m(cfg::kPinOneWire);
        m.begin();
        delay(5);
        uint8_t rom[8] = {};
        if (!m.reset()) {
            r = m.stuckLow() ? "Line stuck LOW\n" : "No presence\n";
        } else {
            m.writeByte(0x33);
            m.read(rom, 8);
            snprintf(line, sizeof(line), "ROM %02X %02X %02X %02X %02X %02X %02X %02X, CRC %s\n", rom[0], rom[1], rom[2],
                     rom[3], rom[4], rom[5], rom[6], rom[7], crc::maxim8(rom, 7) == rom[7] ? "ok" : "ERROR");
            r += line;
            const size_t len = rom[0] == 0x11 ? 64 : 128;  // DS2501 : DS2502
            uint8_t mem[128];
            m.reset();
            m.writeByte(0xCC);
            const uint8_t hdr[3] = {0xF0, 0, 0};
            for (uint8_t b : hdr) m.writeByte(b);
            const uint8_t hc = m.readByte();
            m.read(mem, len);
            const uint8_t dc = m.readByte();
            snprintf(line, sizeof(line), "Header CRC %s, data CRC %s\n", hc == crc::maxim8(hdr, 3) ? "ok" : "ERROR",
                     dc == crc::maxim8(mem, len) ? "ok" : "ERROR");
            r += line;
            for (size_t row = 0; row < len; row += 16) {
                snprintf(line, sizeof(line), "  %02X:", static_cast<unsigned>(row));
                r += line;
                for (size_t i = 0; i < 16; ++i) {
                    snprintf(line, sizeof(line), " %02X", mem[row + i]);
                    r += line;
                }
                r += "\n";
            }
            snprintf(line, sizeof(line), "ID string \"%.40s\"\n", reinterpret_cast<const char *>(mem));
            r += line;
            m.reset();
        }
        slave_.resume();
        log_.add("Master read on GPIO17 done");
        return r;
    }

    WebServer server_{80};
    WiFiManager wm_;
    PdControl pd_;
    OneWireSlave slave_;
    EventLog log_;
    uint8_t forcedWatt_ = 0;  // 0 = auto
    bool autoOutput_ = cfg::kAutoOutput;
    Stage stage_ = Stage::Off;
    int16_t lastRise_ = -1;
    uint8_t presentCount_ = 0, absentCount_ = 0;
    String lastBlocker_;
    uint32_t lastAutoStep_ = 0;
    uint32_t lastSessions_ = 0;
    uint32_t ledFlashUntil_ = 0;
};

App g_app;

}  // namespace

void setup() { g_app.setup(); }
void loop() { g_app.loop(); }
