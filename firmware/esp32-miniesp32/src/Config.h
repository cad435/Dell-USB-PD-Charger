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

// Plug & play: the plug stays dead (0 V) until a laptop is detected, then 20 V.
// Detection: every kProbeIntervalMs the ID line is pulled low for 3 us with the ESP32's own pull-up switched off.
// Only the laptop's pull-up (powered from its battery) can pull it up again; an open cable stays low.
// /out?on=0 pauses this until the next restart, /out?on=1 resumes it.
constexpr bool kAutoOutput = true;
constexpr uint32_t kProbeIntervalMs = 500;
constexpr int16_t kLaptopRiseMax_x100ns = 500;  // rises within 50 us (test window 100 us) = external pull-up present
constexpr uint8_t kPresentProbes = 2;          // consecutive "present" probes before switching to 20 V
constexpr uint8_t kAbsentProbes = 3;           // consecutive "absent" probes before falling back to 5 V

// Power levels: only report a wattage the PD charger can actually deliver at 20 V.
constexpr uint16_t kMinCurrent90W_mA = 4500;
constexpr uint16_t kMinCurrent65W_mA = 3250;
constexpr uint16_t kMinCurrent45W_mA = 2250;

}  // namespace cfg
