#pragma once
#include <Arduino.h>

namespace crc {

// Dallas/Maxim CRC-8 (reflected polynomial 0x8C), as used by 1-Wire.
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

// CRC-16/ARC (reflected 0xA001, init 0) over the Dell ID string.
inline uint16_t arc16(const uint8_t *d, size_t n) {
    uint16_t crc = 0;
    while (n--) {
        crc ^= *d++;
        for (uint8_t i = 0; i < 8; ++i) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
    return crc;
}

}  // namespace crc

// Memory image of a Dell adapter ID chip (DS2501: 64 bytes, DS2502: 128 bytes).
class DellIdImage {
public:
    static constexpr size_t kMaxMem = 128;
    static constexpr size_t kStatusSize = 8;

    // idString: 40 characters "DELL00AC<WWW><VVV><AAA><serial, 23 chars>"; withCrc16: store CRC-16/ARC at offset 40/41.
    DellIdImage(const char *name, uint8_t watt, const uint8_t (&rom)[8], uint8_t memSize, const char *idString,
                bool withCrc16, const uint8_t (&status)[kStatusSize])
        : name_(name), watt_(watt), memSize_(memSize) {
        memcpy(rom_, rom, sizeof(rom_));
        memset(mem_, 0xFF, sizeof(mem_));
        const size_t len = strnlen(idString, 40);
        memcpy(mem_, idString, len);
        if (withCrc16) {
            const uint16_t c = crc::arc16(mem_, 40);
            mem_[40] = c & 0xFF;
            mem_[41] = c >> 8;
        }
        memcpy(status_, status, sizeof(status_));
        // Pre-compute the data CRC for every start address: inside a 1-Wire session there is no time to
        // calculate between the address bytes and the first read slot (the laptop keeps reading right away).
        for (size_t a = 0; a < memSize_; ++a) memCrc_[a] = crc::maxim8(mem_ + a, memSize_ - a);
        for (size_t a = 0; a < kStatusSize; ++a) statusCrc_[a] = crc::maxim8(status_ + a, kStatusSize - a);
    }

    uint8_t memCrcFrom(size_t addr) const { return addr < memSize_ ? memCrc_[addr] : 0; }
    uint8_t statusCrcFrom(size_t addr) const { return addr < kStatusSize ? statusCrc_[addr] : 0; }

    const char *name() const { return name_; }
    uint8_t watt() const { return watt_; }
    const uint8_t *rom() const { return rom_; }
    const uint8_t *mem() const { return mem_; }
    uint8_t memSize() const { return memSize_; }
    const uint8_t *status() const { return status_; }
    bool romCrcOk() const { return crc::maxim8(rom_, 7) == rom_[7]; }

private:
    const char *name_;
    uint8_t watt_;
    uint8_t memSize_;
    uint8_t rom_[8];
    uint8_t mem_[kMaxMem];
    uint8_t status_[kStatusSize];
    uint8_t memCrc_[kMaxMem] = {};
    uint8_t statusCrc_[kStatusSize] = {};
};

// Images taken from two genuine Dell adapters (see docs/dumps) and a 45 W example string.
namespace images {

inline const DellIdImage &w65() {
    static const DellIdImage img("65W genuine (DS2501)", 65, {0x11, 0xB1, 0xF2, 0x7F, 0x09, 0x00, 0x00, 0x6F}, 64,
                                 "DELL00AC065195033CN01XRN14866126E5OOGA01", false,
                                 {0x4D, 0x7F, 0x7F, 0xE8, 0x03, 0x24, 0xFF, 0xDF});
    return img;
}

inline const DellIdImage &w90() {
    static const DellIdImage img("90W genuine (DS2502)", 90, {0x09, 0x57, 0xE7, 0x55, 0x1B, 0x00, 0x00, 0x3E}, 128,
                                 "DELL00AC090195046CN0Y4M8K7243847728B5A02", true,
                                 {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00});
    return img;
}

inline const DellIdImage &w45() {
    static const DellIdImage img("45W synthetic (DS2502)", 45, {0x09, 0x52, 0x8D, 0xED, 0x65, 0x00, 0x00, 0xEF}, 128,
                                 "DELL00AC045195023CN0CDF577243865Q27F2A05", true,
                                 {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00});
    return img;
}

inline const DellIdImage *forWatt(uint8_t watt) {
    switch (watt) {
        case 90: return &w90();
        case 65: return &w65();
        case 45: return &w45();
        default: return nullptr;
    }
}

}  // namespace images
