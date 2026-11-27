#pragma once
#include <Arduino.h>
#include <driver/gpio.h>
#include <soc/gpio_reg.h>
#include <esp_cpu.h>
#include "DellIdImage.h"

// How a 1-Wire session (reset until end) finished, for the log.
enum class OwEnd : uint8_t {
    Done,          // command served completely (up to the end of memory)
    Timeout,       // master stopped in the middle of a command
    Reset,         // new reset in the middle of a command
    MatchMiss,     // Match ROM with a foreign ID
    SearchMiss,    // Search ROM: master took the other branch
    RomOnly,       // nothing followed the ROM command (e.g. only Read ROM)
    UnknownRom,    // unknown ROM command
    UnknownMem,    // unknown memory command (e.g. 0xC3, not implemented)
    WriteIgnored,  // write command (0x0F/0x55) ignored
};

const char *owEndText(OwEnd e);

class DellIdImage;

struct OwSession {
    uint32_t ms = 0;        // millis() after the session
    uint16_t resetUs = 0;   // length of the reset pulse
    uint8_t romCmd = 0;     // 0x33 / 0xCC / 0x55 / 0xF0, 0 = none
    uint8_t memCmd = 0;     // 0xF0 / 0xAA / ..., 0 = none
    uint16_t addr = 0;      // start address of the memory command
    uint16_t sent = 0;      // data bytes sent (without CRCs)
    OwEnd end = OwEnd::Done;
    const DellIdImage *img = nullptr;  // image the data came from
    char text[13] = {};                // first data bytes sent, as text (Read Memory)

    // Memory was read and the master stopped on its own afterwards (timeout or reset) = normal end.
    bool masterFinished() const {
        return memCmd != 0 && sent > 0 && (end == OwEnd::Done || end == OwEnd::Timeout || end == OwEnd::Reset);
    }
};

// Emulates a DS2501/DS2502 as 1-Wire slave.
//
// The GPIO ISR stores the falling edge and wakes a task (core 1, highest priority). The task serves the whole
// session with interrupts disabled by polling the pin against the CPU cycle counter (measure reset, send presence,
// receive/send bits). This way WiFi (core 0) cannot disturb the microsecond timing.
// Supported: ROM 0x33/0xCC/0x55/0xF0, memory 0xF0 (Read Memory) and 0xAA (Read Status).
class OneWireSlave {
public:
    static constexpr size_t kLogSize = 48;

    void begin(uint8_t pin, const DellIdImage *image);
    void setImage(const DellIdImage *image) { image_ = image; }
    const DellIdImage *image() const { return image_; }

    // Laptop detection without a 1-Wire session: pull the line low for 3 us and measure how fast it rises.
    // Returns the rise time in units of 100 ns, or -1 if not measurable (line low, session running, paused).
    int16_t probeRise();

    // Release the pin for other use (e.g. reading as master) and take it back afterwards.
    void pause();
    void resume();
    bool paused() const { return paused_; }

    uint32_t sessionCount() const { return total_; }
    uint32_t wakeCount() const { return wakes_; }
    uint32_t muteCount() const { return mutes_; }  // how often the pin interrupt was muted because of noise
    // Copies the most recent sessions (oldest first); returns the count.
    size_t copyLog(OwSession *out, size_t max) const;
    void clearLog();

private:
    enum : int8_t { kZero = 0, kOne = 1, kTimeout = -1, kReset = -2 };

    static void IRAM_ATTR isr(void *arg);
    static void taskEntry(void *arg);
    void run();
    void configurePin();

    // --- timing primitives (run with interrupts disabled) ---
    uint32_t now() const { return esp_cpu_get_cycle_count(); }
    uint32_t us(uint32_t v) const { return v * mhz_; }
    bool high() const { return (REG_READ(inReg_) & mask_) != 0; }
    void pullLow() { REG_WRITE(clrReg_, mask_); }
    void release() { REG_WRITE(setReg_, mask_); }
    void waitUntil(uint32_t t) const {
        while (static_cast<int32_t>(now() - t) < 0) {
        }
    }
    bool waitFall(uint32_t timeoutUs, uint32_t &tFall) const;
    int8_t waitRise(uint32_t tFall);
    int8_t recvBit();
    int8_t sendBit(bool bit);
    int recvByte();
    int8_t sendByte(uint8_t v);
    void presence();
    OwEnd session(OwSession &s);
    OwEnd memoryCommand(OwSession &s, uint8_t cmd, const DellIdImage &img);
    void pushLog(const OwSession &s);

    uint8_t pin_ = 0;
    uint32_t mask_ = 0, inReg_ = 0, setReg_ = 0, clrReg_ = 0, intClrReg_ = 0;
    uint32_t mhz_ = 240;
    const DellIdImage *volatile image_ = nullptr;
    volatile uint32_t isrFall_ = 0;
    volatile bool paused_ = false;
    volatile bool busy_ = false;
    TaskHandle_t task_ = nullptr;
    portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
    mutable portMUX_TYPE logMux_ = portMUX_INITIALIZER_UNLOCKED;
    uint16_t lastLowUs_ = 0;
    uint8_t crcTable_[256] = {};  // CRC-8 (Maxim) lookup table: one lookup per byte, in DRAM
    uint8_t crcStep(uint8_t crc, uint8_t b) const { return crcTable_[crc ^ b]; }

    void throttleNoise(bool hadSession);

    OwSession log_[kLogSize];
    size_t logHead_ = 0, logCount_ = 0;
    uint32_t total_ = 0, wakes_ = 0, mutes_ = 0;
    uint32_t noiseWindowMs_ = 0, noiseWakes_ = 0;
};
