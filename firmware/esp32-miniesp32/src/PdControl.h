#pragma once
#include <Arduino.h>
#include <Wire.h>
#include <CH224Q_Arduino.h>
#include "Config.h"

// CH224Q (USB-PD sink) + output switch (VOUT_EN).
// The output is only switched on explicitly and is switched off before every voltage change.
class PdControl {
public:
    // Probe the CH224Q. Returns true if a PD contract exists (false on a PC USB port without PD).
    bool begin() {
        pinMode(cfg::kPinVoutEn, OUTPUT);
        setOutput(false);
        present_ = ch_.begin() == 0;  // sets 5 V (library default), waits 1 s
        volts_ = present_ ? 5 : 0;
        return present_;
    }

    bool present() const { return present_; }
    uint8_t volts() const { return volts_; }

    // Request 5/9/12/15/20 V. Switches the output off first.
    bool requestVoltage(uint8_t v) {
        uint8_t mode;
        switch (v) {
            case 5: mode = CH224Q_MODE_5V; break;
            case 9: mode = CH224Q_MODE_9V; break;
            case 12: mode = CH224Q_MODE_12V; break;
            case 15: mode = CH224Q_MODE_15V; break;
            case 20: mode = CH224Q_MODE_20V; break;
            default: return false;
        }
        setOutput(false);
        const bool ok = ch_.setMode(mode) == 0;
        delay(300);
        volts_ = ok ? v : 0;
        return ok;
    }

    // Register 0x09 raw: bit0 BC, bit1 QC2, bit2 QC3, bit3 PD, bit4 EPR, bit5 EPR capable, bit6 AVS capable.
    uint8_t statusRaw() {
        uint8_t v = 0;
        readReg(CH224Q_STATUS, v);
        return v;
    }
    bool pdActive() { return (statusRaw() & (CH224Q_STATUS_PD_ACTIVATED | CH224Q_STATUS_EPR_ACTIVATED)) != 0; }

    // Register 0x50: max. current of the current PD contract (50 mA/LSB).
    // Read directly: CH224Q::getMaxCurrent_mA() (v0.0.7) only overwrites the low byte of its uint16_t member.
    uint16_t currentLimit_mA() {
        uint8_t v = 0;
        if (!readReg(CH224Q_CURRENT_CAPABILTY, v)) return 0;
        return static_cast<uint16_t>(v) * 50;
    }

    int8_t pdoCount() { return ch_.getNumberPDOs(); }
    PDOInfo pdo(uint8_t i) { return decodePDO(ch_.getPDORawValue(i)); }

    // Max. current of the fixed PDO with exactly this voltage (0 = not offered).
    uint32_t fixedPdoCurrent_mA(uint32_t mV) {
        const int8_t n = pdoCount();
        for (int8_t i = 0; i < n && i < 13; ++i) {
            const PDOInfo p = pdo(static_cast<uint8_t>(i));
            if (p.type == PDOType::Fixed && p.max_voltage_mV == mV) return p.max_current_mA;
        }
        return 0;
    }

    void setOutput(bool on) {
        out_ = on;
        digitalWrite(cfg::kPinVoutEn, on ? HIGH : LOW);
    }
    bool output() const { return out_; }

    String report() {
        String r;
        char line[96];
        const uint8_t st = statusRaw();
        snprintf(line, sizeof(line), "CH224Q: %s, status 0x%02X (%s%s%s%s%s), requested %u V, current limit %u mA\n",
                 present_ ? "PD source found" : "no PD", st, st & 0x01 ? "BC " : "", st & 0x02 ? "QC2 " : "",
                 st & 0x04 ? "QC3 " : "", st & 0x08 ? "PD " : "", st & 0x10 ? "EPR " : "", volts_, currentLimit_mA());
        r += line;
        const int8_t n = pdoCount();
        snprintf(line, sizeof(line), "Source PDOs: %d\n", n);
        r += line;
        for (int8_t i = 0; i < n && i < 13; ++i) {
            const uint32_t raw = ch_.getPDORawValue(static_cast<uint8_t>(i));
            String s;
            PDO2String(decodePDO(raw), &s);
            snprintf(line, sizeof(line), "  [%d] 0x%08lX ", i, static_cast<unsigned long>(raw));
            r += line;
            r += s;
            r += "\n";
        }
        return r;
    }

private:
    bool readReg(uint8_t reg, uint8_t &v) {
        Wire.beginTransmission(CH224Q_DEFAULT_I2C_ADDRESS);
        Wire.write(reg);
        if (Wire.endTransmission(false) != 0) return false;
        if (Wire.requestFrom(static_cast<uint8_t>(CH224Q_DEFAULT_I2C_ADDRESS), static_cast<uint8_t>(1)) != 1) return false;
        v = Wire.read();
        return true;
    }

    CH224Q ch_;
    bool present_ = false;
    uint8_t volts_ = 0;
    bool out_ = false;
};
