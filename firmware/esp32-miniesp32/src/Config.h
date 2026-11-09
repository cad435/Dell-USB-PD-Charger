#pragma once
#include <Arduino.h>

namespace cfg {

// MiniESP32 V2.2 PD
constexpr uint8_t kPinOneWire = 17;  // ID line (centre pin). Free pin: no strapping, no capacitor.
                                     // Do NOT use GPIO0: boot button with 100 nF + 10 k (tau = 1 ms) and strapping pin.
constexpr uint8_t kPinVoutEn = 18;   // HIGH = switch the PD voltage to V+
constexpr uint8_t kPinLed = 2;       // on-board LED (active high)
constexpr uint8_t kPinSda = 21;      // CH224Q
constexpr uint8_t kPinScl = 22;

constexpr const char *kHostname = "dell-pd";
constexpr const char *kApName = "MiniESP32-DellPD";

// Power levels: only report a wattage the PD charger can actually deliver at 20 V.
constexpr uint16_t kMinCurrent90W_mA = 4500;
constexpr uint16_t kMinCurrent65W_mA = 3250;
constexpr uint16_t kMinCurrent45W_mA = 2250;

}  // namespace cfg
