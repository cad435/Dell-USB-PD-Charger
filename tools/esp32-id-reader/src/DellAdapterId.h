#pragma once
#include <Arduino.h>

namespace crc {

// Dallas/Maxim CRC-8 (polynomial x^8+x^5+x^4+1, reflected 0x8C), as used by 1-Wire.
inline uint8_t maxim8(const uint8_t *d, size_t n, uint8_t crc = 0) {
    while (n--) {
        uint8_t b = *d++;
        for (uint8_t i = 0; i < 8; ++i, b >>= 1) {
            const bool mix = (crc ^ b) & 1;
            crc >>= 1;
            if (mix) crc ^= 0x8C;
        }
    }
    return crc;
}

// CRC-16/ARC (reflected 0xA001, init 0), protects the Dell ID string on some adapters.
inline uint16_t arc16(const uint8_t *d, size_t n) {
    uint16_t crc = 0;
    while (n--) {
        crc ^= *d++;
        for (uint8_t i = 0; i < 8; ++i) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
    return crc;
}

}  // namespace crc

// Dell adapter ID in the DS250x memory from address 0:
//   0..3 "DELL" | 4..7 type "00AC" | 8..10 watts | 11..13 voltage x0.1 V | 14..16 current x0.1 A |
//   17..39 serial number (23 chars) | 40..41 CRC-16/ARC over 0..39, LSB first (optional, FF FF if absent).
class DellAdapterId {
public:
    static constexpr size_t kTextLen = 40;

    explicit DellAdapterId(const uint8_t *mem) : mem_(mem) {}

    bool hasDellHeader() const { return memcmp(mem_, "DELL", 4) == 0; }
    uint16_t storedCrc() const { return static_cast<uint16_t>(mem_[40] | (mem_[41] << 8)); }
    uint16_t calcCrc() const { return crc::arc16(mem_, kTextLen); }

    void print(Print &out) const {
        if (!hasDellHeader()) {
            out.println("  No \"DELL\" header, see hex dump.");
            return;
        }
        out.printf("  ID string  : \"%.*s\"\n", (int)kTextLen, reinterpret_cast<const char *>(mem_));
        out.printf("  Type       : %.4s\n", reinterpret_cast<const char *>(mem_ + 4));
        printField(out, "Power      ", num3(8), false, "W");
        printField(out, "Voltage    ", num3(11), true, "V");
        printField(out, "Current    ", num3(14), true, "A");
        out.printf("  Serial     : %.23s\n", reinterpret_cast<const char *>(mem_ + 17));
        const uint16_t s = storedCrc(), c = calcCrc();
        if (s == 0xFFFF)
            out.printf("  CRC-16/ARC : not stored (bytes 40/41 = FF FF), calculated would be 0x%04X\n", c);
        else
            out.printf("  CRC-16/ARC : stored 0x%04X, calculated 0x%04X -> %s\n", s, c, s == c ? "OK" : "MISMATCH");
    }

private:
    static void printField(Print &out, const char *label, int v, bool tenths, const char *unit) {
        if (v < 0) out.printf("  %s: ? (not digits)\n", label);
        else if (tenths) out.printf("  %s: %d.%d %s\n", label, v / 10, v % 10, unit);
        else out.printf("  %s: %d %s\n", label, v, unit);
    }

    int num3(size_t off) const {
        int v = 0;
        for (size_t i = 0; i < 3; ++i) {
            const char ch = static_cast<char>(mem_[off + i]);
            if (ch < '0' || ch > '9') return -1;
            v = v * 10 + (ch - '0');
        }
        return v;
    }

    const uint8_t *mem_;
};
