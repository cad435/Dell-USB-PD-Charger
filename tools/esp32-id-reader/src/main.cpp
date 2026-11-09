// Dell adapter ID reader: reads the DS2501/DS2502 (1-Wire) in the centre pin of a Dell power adapter plug.
// Read-only 1-Wire commands only: 0x33 Read ROM, 0xCC Skip ROM, 0xF0 Read Memory, 0xAA Read Status.
// The DS250x is an OTP EPROM; write commands (0x0F, 0x55) are never sent.
//
// NOTE: a genuine Dell adapter only answers while it is plugged into mains (it pulls the ID line up itself).
//       Unpowered, the ESP32's weak internal pull-up is not enough.
#include <Arduino.h>
#include "OneWireMaster.h"
#include "DellAdapterId.h"

namespace {

constexpr uint8_t kDefaultPin = 32;
constexpr uint8_t kFamilyDs2501 = 0x11;  // 512 bit = 64 bytes
constexpr uint8_t kFamilyDs2502 = 0x09;  // 1 kbit = 128 bytes
constexpr size_t kMaxMem = 128;
constexpr size_t kStatusSize = 8;
constexpr uint8_t kRetries = 3;

void hexDump(Print &out, const uint8_t *d, size_t n) {
    for (size_t row = 0; row < n; row += 16) {
        out.printf("  %02X: ", (unsigned)row);
        for (size_t i = 0; i < 16; ++i) {
            if (row + i < n) out.printf("%02X ", d[row + i]);
            else out.print("   ");
        }
        out.print(" ");
        for (size_t i = 0; i < 16 && row + i < n; ++i) {
            const uint8_t c = d[row + i];
            out.print((c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '.');
        }
        out.println();
    }
}

// Result of a memory read (Read Memory / Read Status).
struct MemRead {
    bool presence = false;
    bool headerCrcOk = false;
    uint8_t dataCrc = 0;
    bool dataCrcOk = false;  // CRC over the data only (what DS2501/DS2502 send at the end of memory)
};

class AdapterReader {
public:
    AdapterReader(OneWireMaster &ow, Print &out) : ow_(ow), out_(out) {}

    bool readAll() {
        out_.printf("\n=== Dell adapter ID on GPIO%u ===\n", ow_.pin());
        uint8_t rom[8];
        if (!readRom(rom)) return false;

        const size_t memSize = rom[0] == kFamilyDs2501 ? 64 : kMaxMem;
        uint8_t mem[kMaxMem];
        memset(mem, 0xFF, sizeof(mem));
        MemRead r;
        for (uint8_t attempt = 1; attempt <= kRetries; ++attempt) {
            r = readMemory(0xF0, mem, memSize);
            if (!r.presence) {
                out_.println("Read Memory: no presence");
                return false;
            }
            if (r.headerCrcOk && r.dataCrcOk) break;
            out_.printf("Read Memory attempt %u: CRC error (header %s, data 0x%02X)\n", attempt,
                        r.headerCrcOk ? "ok" : "ERROR", r.dataCrc);
        }
        out_.printf("Read Memory (0xF0 from 0x0000, %u bytes): header CRC %s, data CRC 0x%02X %s\n", (unsigned)memSize,
                    r.headerCrcOk ? "ok" : "ERROR", r.dataCrc, r.dataCrcOk ? "ok" : "ERROR");
        hexDump(out_, mem, memSize);
        out_.println("Decoded:");
        DellAdapterId(mem).print(out_);

        uint8_t status[kStatusSize];
        const MemRead s = readMemory(0xAA, status, kStatusSize);
        if (s.presence) {
            out_.printf("Read Status (0xAA, %u bytes): header CRC %s, data CRC %s\n", (unsigned)kStatusSize,
                        s.headerCrcOk ? "ok" : "ERROR", s.dataCrcOk ? "ok" : "ERROR (layout differs on DS2501)");
            hexDump(out_, status, kStatusSize);
        }
        out_.println("=== end ===");
        return true;
    }

private:
    bool readRom(uint8_t rom[8]) {
        if (!ow_.reset()) {
            out_.println(ow_.stuckLow() ? "Line stuck LOW (short or wrong contact?)"
                                        : "No presence (nothing connected, adapter not in mains, or wrong contact?)");
            return false;
        }
        ow_.writeByte(0x33);
        ow_.read(rom, 8);
        const bool ok = crc::maxim8(rom, 7) == rom[7];
        const char *family = rom[0] == kFamilyDs2501 ? " (DS2501)" : rom[0] == kFamilyDs2502 ? " (DS2502)" : " (unknown)";
        out_.printf("ROM ID: %02X-%02X%02X%02X%02X%02X%02X-%02X  family 0x%02X%s, CRC %s\n", rom[0], rom[6], rom[5], rom[4],
                    rom[3], rom[2], rom[1], rom[7], rom[0], family, ok ? "ok" : "ERROR");
        return true;
    }

    MemRead readMemory(uint8_t cmd, uint8_t *buf, size_t n) {
        MemRead r;
        r.presence = ow_.reset();
        if (!r.presence) return r;
        const uint8_t hdr[3] = {cmd, 0x00, 0x00};
        ow_.writeByte(0xCC);
        for (uint8_t b : hdr) ow_.writeByte(b);
        r.headerCrcOk = ow_.readByte() == crc::maxim8(hdr, sizeof(hdr));
        ow_.read(buf, n);
        r.dataCrc = ow_.readByte();
        r.dataCrcOk = r.dataCrc == crc::maxim8(buf, n);
        ow_.reset();
        return r;
    }

    OneWireMaster &ow_;
    Print &out_;
};

class Console {
public:
    Console(Stream &io, OneWireMaster &ow) : io_(io), ow_(ow), reader_(ow, io) {}

    void begin() {
        help();
        io_.printf("Line on GPIO%u is %s.\n", ow_.pin(), ow_.lineHigh() ? "HIGH (ok)" : "LOW (!)");
        io_.println("Watch active: plug in an adapter (adapter itself in mains), it is read automatically.");
    }

    void poll() {
        while (io_.available()) {
            const char c = static_cast<char>(io_.read());
            if (c == '\r' || c == '\n') {
                if (len_) {
                    line_[len_] = 0;
                    execute();
                    len_ = 0;
                }
            } else if (len_ < sizeof(line_) - 1) {
                line_[len_++] = c;
            }
        }
        if (watch_ && millis() - lastPoll_ >= 300) {
            lastPoll_ = millis();
            watchStep();
        }
    }

private:
    void help() {
        io_.println("\nDell adapter ID reader (DS2501/DS2502, read-only)");
        io_.println("  r        read everything (ROM ID, memory, status)");
        io_.println("  w        watch on/off (read automatically when an adapter appears)");
        io_.println("  l        show line level");
        io_.println("  pin N    change 1-Wire GPIO (default 32)");
        io_.println("  t [us]   diagnostics: reset pulse + edge trace");
        io_.println("  h        help");
    }

    void execute() {
        char *arg = strchr(line_, ' ');
        if (arg) *arg++ = 0;
        if (!strcmp(line_, "h") || !strcmp(line_, "?")) help();
        else if (!strcmp(line_, "r")) reader_.readAll();
        else if (!strcmp(line_, "w")) {
            watch_ = !watch_;
            present_ = false;
            io_.printf("Watch %s\n", watch_ ? "on" : "off");
        } else if (!strcmp(line_, "l")) {
            io_.printf("GPIO%u: %s\n", ow_.pin(), ow_.lineHigh() ? "HIGH" : "LOW");
        } else if (!strcmp(line_, "t")) {
            trace(arg ? static_cast<uint32_t>(atoi(arg)) : 480);
        } else if (!strcmp(line_, "pin") && arg) {
            const int p = atoi(arg);
            if (p < 0 || p > 39 || !GPIO_IS_VALID_OUTPUT_GPIO(p)) {
                io_.println("invalid GPIO");
                return;
            }
            ow_.setPin(static_cast<uint8_t>(p));
            present_ = false;
            io_.printf("1-Wire now on GPIO%d\n", p);
        } else {
            io_.println("? (h = help)");
        }
    }

    // Reset pulse + 1 ms edge trace (presence expected: low from 15..60 us for 60..240 us).
    void trace(uint32_t lowUs) {
        uint16_t t[64];
        uint8_t lv[64];
        const size_t n = ow_.traceReset(t, lv, 64, 1000, lowUs);
        io_.printf("Trace after %u us reset low (t = us after release):\n", (unsigned)lowUs);
        if (!n) io_.println("  no edge, line stays LOW");
        for (size_t i = 0; i < n; ++i) io_.printf("  %4u us -> %s\n", t[i], lv[i] ? "HIGH" : "LOW");
    }

    void watchStep() {
        const bool p = ow_.reset();
        const bool stuck = ow_.stuckLow();
        if (p && !present_) {
            io_.println("\n>>> adapter detected");
            delay(50);
            reader_.readAll();
        } else if (!p && present_) {
            io_.println("<<< adapter removed");
        }
        if (stuck && !stuckReported_) io_.println("!!! line stuck LOW (short or wrong contact?)");
        stuckReported_ = stuck;
        present_ = p;
    }

    Stream &io_;
    OneWireMaster &ow_;
    AdapterReader reader_;
    char line_[48] = {};
    size_t len_ = 0;
    bool watch_ = true;
    bool present_ = false;
    bool stuckReported_ = false;
    uint32_t lastPoll_ = 0;
};

OneWireMaster g_ow(kDefaultPin);
Console g_console(Serial, g_ow);

}  // namespace

void setup() {
    Serial.begin(115200);
    delay(300);
    g_ow.begin();
    g_console.begin();
}

void loop() {
    g_console.poll();
    delay(1);
}
