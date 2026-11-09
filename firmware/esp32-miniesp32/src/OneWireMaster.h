#pragma once
#include <Arduino.h>
#include <driver/gpio.h>
#include <esp_rom_sys.h>
#include <esp_cpu.h>

// 1-Wire master (standard speed), bit-banged on an open-drain GPIO.
// Needs an external pull-up (4.7 k to 3.3 V) unless the device on the line pulls up itself
// (a genuine Dell adapter does so only while it is plugged into mains).
class OneWireMaster {
public:
    explicit OneWireMaster(uint8_t pin) : pin_(static_cast<gpio_num_t>(pin)) {}

    void begin() { setPin(pin()); }  // configure the GPIO in setup(), not in a static constructor

    void setPin(uint8_t pin) {
        pin_ = static_cast<gpio_num_t>(pin);
        gpio_reset_pin(pin_);
        gpio_set_direction(pin_, GPIO_MODE_INPUT_OUTPUT_OD);
        gpio_set_pull_mode(pin_, GPIO_PULLUP_ONLY);
        gpio_set_level(pin_, 1);
    }

    uint8_t pin() const { return static_cast<uint8_t>(pin_); }
    bool lineHigh() const { return gpio_get_level(pin_) != 0; }
    bool stuckLow() const { return stuckLow_; }

    // Reset pulse; true = a slave answered with a presence pulse.
    bool reset() {
        stuckLow_ = !waitHigh(500);
        if (stuckLow_) return false;
        gpio_set_level(pin_, 0);
        esp_rom_delay_us(480);
        portENTER_CRITICAL(&mux_);
        gpio_set_level(pin_, 1);
        esp_rom_delay_us(70);
        const bool presence = gpio_get_level(pin_) == 0;
        portEXIT_CRITICAL(&mux_);
        esp_rom_delay_us(410);
        return presence;
    }

    // Diagnostics: send a reset pulse and sample the line for windowUs afterwards.
    // Stores the edges (time in us after release, new level); returns the number of edges.
    size_t traceReset(uint16_t *tUs, uint8_t *level, size_t max, uint32_t windowUs, uint32_t lowUs = 480) {
        size_t n = 0;
        gpio_set_level(pin_, 0);
        esp_rom_delay_us(lowUs);
        const uint32_t cyclesPerUs = static_cast<uint32_t>(getCpuFrequencyMhz());
        portENTER_CRITICAL(&mux_);
        gpio_set_level(pin_, 1);
        const uint32_t c0 = esp_cpu_get_cycle_count();
        uint8_t last = 0;  // we were just pulling it low ourselves
        for (;;) {
            const uint32_t dt = (esp_cpu_get_cycle_count() - c0) / cyclesPerUs;
            if (dt >= windowUs) break;
            const uint8_t l = gpio_get_level(pin_) ? 1 : 0;
            if (l != last && n < max) {
                tUs[n] = static_cast<uint16_t>(dt);
                level[n] = l;
                ++n;
            }
            last = l;
        }
        portEXIT_CRITICAL(&mux_);
        return n;
    }

    void writeByte(uint8_t v) {
        for (uint8_t i = 0; i < 8; ++i, v >>= 1) writeBit(v & 1);
    }

    uint8_t readByte() {
        uint8_t v = 0;
        for (uint8_t i = 0; i < 8; ++i)
            if (readBit()) v |= static_cast<uint8_t>(1u << i);
        return v;
    }

    void read(uint8_t *buf, size_t n) {
        for (size_t i = 0; i < n; ++i) buf[i] = readByte();
    }

private:
    void writeBit(bool one) {
        portENTER_CRITICAL(&mux_);
        gpio_set_level(pin_, 0);
        esp_rom_delay_us(one ? 6 : 60);
        gpio_set_level(pin_, 1);
        portEXIT_CRITICAL(&mux_);
        esp_rom_delay_us(one ? 64 : 10);
    }

    bool readBit() {
        portENTER_CRITICAL(&mux_);
        gpio_set_level(pin_, 0);
        esp_rom_delay_us(3);
        gpio_set_level(pin_, 1);
        esp_rom_delay_us(10);  // sample 13 us after the falling edge (spec: < 15 us)
        const bool bit = gpio_get_level(pin_) != 0;
        portEXIT_CRITICAL(&mux_);
        esp_rom_delay_us(53);
        return bit;
    }

    bool waitHigh(uint32_t us) const {
        const uint32_t t0 = micros();
        while (!lineHigh())
            if (micros() - t0 > us) return false;
        return true;
    }

    gpio_num_t pin_ = GPIO_NUM_NC;
    bool stuckLow_ = false;
    portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
};
