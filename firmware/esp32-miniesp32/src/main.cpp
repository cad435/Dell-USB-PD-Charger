// Dell USB-PD adapter - ESP32 firmware for the MiniESP32 V2.2 PD.
//
// - The CH224Q requests 20 V from the PD charger. The output (V+) stays off until it is enabled via /out?on=1.
// - The ESP32 emulates the Dell adapter ID chip (DS2501/DS2502) on GPIO17. The reported wattage follows the
//   current the PD charger offers at 20 V (never report more than the charger can deliver).
// - Control via WiFi (WiFiManager portal "MiniESP32-DellPD"), plain-text HTTP, updates via ArduinoOTA.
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
        log_.printf("1-Wire slave active on GPIO%u, image %s", cfg::kPinOneWire, slave_.image()->name());

        if (pd_.begin()) {
            log_.add("PD source found");
            log_.add(pd_.report());
            requestVoltage(20);
        } else {
            log_.add("No PD contract (e.g. PC USB port). Output stays locked.");
        }

        startWifi();
        startOta();
        startWeb();
        startWatchdog();
        lastStatusCheck_ = millis();
    }

    void loop() {
        esp_task_wdt_reset();
        server_.handleClient();
        ArduinoOTA.handle();
        watchPd();
        updateLed();
        delay(2);
    }

private:
    // ---------------- PD / output ----------------

    // Power level the charger can safely deliver in the current contract (0 = none).
    uint8_t capabilityWatt() {
        if (pd_.volts() != 20 || !pd_.pdActive()) return 0;
        uint32_t mA = pd_.currentLimit_mA();
        if (mA == 0) mA = pd_.fixedPdoCurrent_mA(20000);
        if (mA >= cfg::kMinCurrent90W_mA) return 90;
        if (mA >= cfg::kMinCurrent65W_mA) return 65;
        if (mA >= cfg::kMinCurrent45W_mA) return 45;
        return 0;
    }

    void requestVoltage(uint8_t v) {
        const bool ok = pd_.requestVoltage(v);
        log_.printf("PD: request %u V -> %s, status 0x%02X, current limit %u mA", v, ok ? "ok" : "ERROR",
                    pd_.statusRaw(), pd_.currentLimit_mA());
        selectImage();
    }

    // Pick the image matching the charger (auto) or the forced one.
    void selectImage() {
        uint8_t watt = forcedWatt_;
        if (!watt) {
            watt = capabilityWatt();
            if (!watt) watt = 65;  // output is locked anyway
        }
        const DellIdImage *img = images::forWatt(watt);
        if (img && img != slave_.image()) {
            slave_.setImage(img);
            log_.printf("ID image: %s%s", img->name(), forcedWatt_ ? " (forced)" : " (auto)");
        }
    }

    // Reason why the output must not be switched on ("" = allowed).
    String outputBlocker(bool force) {
        if (!pd_.present()) return "no PD charger";
        if (pd_.volts() != 20) return "not at 20 V";
        if (!pd_.pdActive()) return "no active PD contract";
        const uint8_t cap = capabilityWatt();
        if (!cap) return "charger delivers less than 2.25 A at 20 V";
        if (slave_.image()->watt() > cap && !force)
            return String("ID reports ") + slave_.image()->watt() + " W, charger only " + cap + " W (force=1 to override)";
        return "";
    }

    void watchPd() {
        if (millis() - lastStatusCheck_ < 1000) return;
        lastStatusCheck_ = millis();
        if (pd_.output() && !pd_.pdActive()) {
            pd_.setOutput(false);
            log_.add("PD contract lost -> output OFF");
        }
    }

    void updateLed() {
        // LED: on = output on; short flash on every 1-Wire session
        const uint32_t n = slave_.sessionCount();
        if (n != lastSessions_) {
            lastSessions_ = n;
            ledFlashUntil_ = millis() + 80;
        }
        const bool flash = static_cast<int32_t>(ledFlashUntil_ - millis()) > 0;
        digitalWrite(cfg::kPinLed, (pd_.output() != flash) ? HIGH : LOW);
    }

    // ---------------- WiFi / OTA ----------------

    void startWifi() {
        WiFi.mode(WIFI_STA);
        WiFi.setHostname(cfg::kHostname);
        WiFiManager wm;
        wm.setConnectTimeout(20);
        wm.setConfigPortalTimeout(180);
        if (wm.autoConnect(cfg::kApName)) {
            log_.printf("WiFi connected, IP %s", WiFi.localIP().toString().c_str());
        } else {
            log_.add("WiFi not connected (portal timeout). Emulation keeps running.");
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
            requestVoltage(static_cast<uint8_t>(v));
            send(status());
        });
        server_.on("/out", [this]() {
            const bool on = server_.arg("on") == "1";
            if (on) {
                const String why = outputBlocker(server_.arg("force") == "1");
                if (why.length()) {
                    log_.printf("Output ON refused: %s", why.c_str());
                    return send("REFUSED: " + why + "\n");
                }
            }
            pd_.setOutput(on);
            log_.printf("Output %s", on ? "ON" : "OFF");
            send(status());
        });
        server_.on("/id", [this]() {
            const String w = server_.arg("w");
            if (w == "auto") forcedWatt_ = 0;
            else if (w == "45" || w == "65" || w == "90") forcedWatt_ = static_cast<uint8_t>(w.toInt());
            else return send("w = auto|45|65|90\n");
            if (pd_.output() && slave_.image()->watt() != (forcedWatt_ ? forcedWatt_ : capabilityWatt())) {
                pd_.setOutput(false);  // the laptop only reads the ID when power appears
                log_.add("ID change while output was on -> output OFF");
            }
            selectImage();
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
               "/status              state (PD, PDOs, ID image, output, 1-Wire)\n"
               "/log[?clear=1]       events + 1-Wire sessions (what the laptop read)\n"
               "/pd?v=20             request voltage (5|9|12|15|20), switches the output OFF first\n"
               "/out?on=1|0          output ON/OFF (ON only at 20 V with enough current; &force=1)\n"
               "/id?w=auto|45|65|90  select ID image\n"
               "/read                read a real ID chip on GPIO17 as master (test with a genuine adapter)\n"
               "/reboot\n";
    }

    String status() {
        String r;
        char line[160];
        snprintf(line, sizeof(line), "Uptime %lu s, WiFi %s (%s), RSSI %d dBm\n", millis() / 1000,
                 WiFi.isConnected() ? "connected" : "disconnected", WiFi.localIP().toString().c_str(), WiFi.RSSI());
        r += line;
        r += pd_.report();
        const uint8_t cap = capabilityWatt();
        snprintf(line, sizeof(line), "Charger is good for: %s\n", cap ? (String(cap) + " W").c_str() : "nothing (output locked)");
        r += line;
        const DellIdImage *img = slave_.image();
        snprintf(line, sizeof(line), "ID image: %s (%s), string \"%.40s\"\n", img->name(), forcedWatt_ ? "forced" : "auto",
                 reinterpret_cast<const char *>(img->mem()));
        r += line;
        const String why = outputBlocker(false);
        snprintf(line, sizeof(line), "Output: %s%s%s\n", pd_.output() ? "ON" : "OFF",
                 (!pd_.output() && why.length()) ? " - locked: " : "", (!pd_.output()) ? why.c_str() : "");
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
    PdControl pd_;
    OneWireSlave slave_;
    EventLog log_;
    uint8_t forcedWatt_ = 0;  // 0 = auto
    uint32_t lastStatusCheck_ = 0;
    uint32_t lastSessions_ = 0;
    uint32_t ledFlashUntil_ = 0;
};

App g_app;

}  // namespace

void setup() { g_app.setup(); }
void loop() { g_app.loop(); }
