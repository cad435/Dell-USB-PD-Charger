#include "OneWireSlave.h"

namespace {
constexpr uint32_t kResetMinUs = 400;        // master reset is >= 480 us; everything from 400 us counts as reset
constexpr uint32_t kSampleUs = 30;           // sample point for master write slots (write-1 <= 15 us, write-0 >= 60 us)
constexpr uint32_t kHoldZeroUs = 30;         // how long we hold the line low to send a 0 (master samples at <= 15 us)
constexpr uint32_t kSlotTimeoutUs = 3000;    // max. gap between two slots within one command
constexpr uint32_t kMaxLowUs = 3000;         // low for longer = line stuck
constexpr uint32_t kIdleUs = 10000;          // after a session, keep watching this long for the next reset
constexpr uint32_t kMaxCriticalUs = 150000;  // upper limit with interrupts disabled (interrupt watchdog: 300 ms)
constexpr size_t kMaxPending = 8;
constexpr uint32_t kNoiseWindowMs = 100;     // window for counting wake-ups without a session
constexpr uint32_t kMaxNoiseWakes = 500;     // > 5 kHz of stray edges = noise (open cable without the laptop's pull-up)
constexpr uint32_t kMuteMs = 20;             // mute the pin interrupt this long, so loop/WiFi/OTA keep running
}  // namespace

const char *owEndText(OwEnd e) {
    switch (e) {
        case OwEnd::Done: return "ok";
        case OwEnd::Timeout: return "timeout (master stopped)";
        case OwEnd::Reset: return "new reset during command";
        case OwEnd::MatchMiss: return "Match ROM: other ID";
        case OwEnd::SearchMiss: return "Search ROM: other branch";
        case OwEnd::RomOnly: return "ROM command only";
        case OwEnd::UnknownRom: return "unknown ROM command";
        case OwEnd::UnknownMem: return "unknown memory command";
        case OwEnd::WriteIgnored: return "write command ignored";
    }
    return "?";
}

void OneWireSlave::begin(uint8_t pin, const DellIdImage *image) {
    pin_ = pin;
    image_ = image;
    mhz_ = getCpuFrequencyMhz();
    for (unsigned i = 0; i < 256; ++i) {
        const uint8_t b = static_cast<uint8_t>(i);
        crcTable_[i] = crc::maxim8(&b, 1);
    }
    if (pin_ < 32) {
        mask_ = 1u << pin_;
        inReg_ = GPIO_IN_REG;
        setReg_ = GPIO_OUT_W1TS_REG;
        clrReg_ = GPIO_OUT_W1TC_REG;
        intClrReg_ = GPIO_STATUS_W1TC_REG;
    } else {
        mask_ = 1u << (pin_ - 32);
        inReg_ = GPIO_IN1_REG;
        setReg_ = GPIO_OUT1_W1TS_REG;
        clrReg_ = GPIO_OUT1_W1TC_REG;
        intClrReg_ = GPIO_STATUS1_W1TC_REG;
    }
    configurePin();
    xTaskCreatePinnedToCore(taskEntry, "ow-slave", 4096, this, configMAX_PRIORITIES - 1, &task_, 1);
    attachInterruptArg(pin_, isr, this, FALLING);
}

void OneWireSlave::configurePin() {
    pinMode(pin_, OUTPUT_OPEN_DRAIN | PULLUP);  // open drain + internal pull-up (the laptop has its own pull-up)
    digitalWrite(pin_, HIGH);                   // released
}

void OneWireSlave::pause() {
    paused_ = true;
    detachInterrupt(pin_);
    const uint32_t t0 = millis();
    while (busy_ && millis() - t0 < 500) delay(1);
}

void OneWireSlave::resume() {
    configurePin();
    paused_ = false;
    attachInterruptArg(pin_, isr, this, FALLING);
}

int16_t OneWireSlave::probeRise() {
    constexpr uint32_t kWindowUs = 100;
    if (paused_ || busy_) return -1;
    // The internal pull-up is switched off during the test: the line can only rise again if something outside
    // pulls it up, i.e. the laptop. (With the internal pull-up a short open cable rises in ~1 us as well.)
    gpio_pullup_dis(static_cast<gpio_num_t>(pin_));
    portENTER_CRITICAL(&mux_);
    if (!high()) {  // a master reset/slot is in progress -> do not disturb
        portEXIT_CRITICAL(&mux_);
        gpio_pullup_en(static_cast<gpio_num_t>(pin_));
        return -1;
    }
    pullLow();
    waitUntil(now() + us(3));
    release();
    const uint32_t t1 = now();
    while (!high() && now() - t1 < us(kWindowUs)) {
    }
    const uint32_t dt = now() - t1;
    REG_WRITE(intClrReg_, mask_);  // our own test edge must not wake the session task
    portEXIT_CRITICAL(&mux_);
    gpio_pullup_en(static_cast<gpio_num_t>(pin_));
    // Rise time in 100 ns; kWindowUs*10 = no rise at all = no external pull-up = no laptop.
    return dt >= us(kWindowUs) ? static_cast<int16_t>(kWindowUs * 10) : static_cast<int16_t>(dt * 10 / mhz_);
}

void IRAM_ATTR OneWireSlave::isr(void *arg) {
    auto *self = static_cast<OneWireSlave *>(arg);
    self->isrFall_ = esp_cpu_get_cycle_count();
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(self->task_, &woken);
    if (woken) portYIELD_FROM_ISR();
}

void OneWireSlave::taskEntry(void *arg) { static_cast<OneWireSlave *>(arg)->run(); }

void OneWireSlave::run() {
    OwSession pending[kMaxPending];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (paused_) continue;
        ++wakes_;
        size_t nPending = 0;

        busy_ = true;
        portENTER_CRITICAL(&mux_);
        const uint32_t start = now();
        // Only a reset starts a session. If the line is already high again it was a short slot
        // (e.g. the master keeps reading 0xFF after we finished) -> ignore.
        bool reset = !high() && waitRise(isrFall_) == kReset;
        while (reset && now() - start < us(kMaxCriticalUs)) {
            OwSession s;
            s.resetUs = lastLowUs_;
            s.end = session(s);
            if (nPending < kMaxPending) pending[nPending++] = s;
            if (s.end == OwEnd::Reset) continue;  // reset already measured -> next session right away
            // Briefly wait for a reset that follows immediately, without re-enabling interrupts.
            reset = false;
            const uint32_t idle0 = now();
            uint32_t tf;
            while (!reset) {
                const uint32_t elapsed = (now() - idle0) / mhz_;
                if (elapsed >= kIdleUs || !waitFall(kIdleUs - elapsed, tf)) break;
                reset = waitRise(tf) == kReset;
            }
        }
        REG_WRITE(intClrReg_, mask_);  // drop edges that piled up during the session
        portEXIT_CRITICAL(&mux_);
        busy_ = false;
        ulTaskNotifyTake(pdTRUE, 0);

        const uint32_t ms = millis();
        for (size_t i = 0; i < nPending; ++i) {
            OwSession &s = pending[i];
            s.ms = ms;
            if (s.memCmd == 0xF0 && s.sent && s.img) {  // bytes read, as text for the log (outside the session)
                const size_t n = s.sent < sizeof(s.text) - 1 ? s.sent : sizeof(s.text) - 1;
                for (size_t k = 0; k < n; ++k) {
                    const uint8_t c = s.img->mem()[s.addr + k];
                    s.text[k] = (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '.';
                }
                s.text[n] = 0;
            }
            pushLog(s);
        }
        throttleNoise(nPending != 0);
    }
}

// Every falling edge wakes this task. Without the laptop the ID line only has the weak internal pull-up and an
// open cable can pick up noise; an edge storm would starve the loop task on core 1 (HTTP and OTA stop responding).
// If too many wake-ups without a session pile up, mute the pin interrupt briefly. A real reset during the mute
// is lost, but the laptop retries every 0.5 s.
void OneWireSlave::throttleNoise(bool hadSession) {
    if (hadSession) return;
    const uint32_t nowMs = millis();
    if (nowMs - noiseWindowMs_ >= kNoiseWindowMs) {
        noiseWindowMs_ = nowMs;
        noiseWakes_ = 0;
    }
    if (++noiseWakes_ <= kMaxNoiseWakes) return;
    gpio_intr_disable(static_cast<gpio_num_t>(pin_));
    ++mutes_;
    vTaskDelay(pdMS_TO_TICKS(kMuteMs));
    REG_WRITE(intClrReg_, mask_);
    ulTaskNotifyTake(pdTRUE, 0);
    noiseWakes_ = 0;
    if (!paused_) gpio_intr_enable(static_cast<gpio_num_t>(pin_));
}

bool IRAM_ATTR OneWireSlave::waitFall(uint32_t timeoutUs, uint32_t &tFall) const {
    const uint32_t t0 = now(), lim = us(timeoutUs);
    while (high())
        if (now() - t0 > lim) return false;
    tFall = now();
    return true;
}

int8_t IRAM_ATTR OneWireSlave::waitRise(uint32_t tFall) {
    const uint32_t lim = us(kMaxLowUs);
    while (!high())
        if (now() - tFall > lim) return kTimeout;
    const uint32_t lowUs = (now() - tFall) / mhz_;
    lastLowUs_ = lowUs > 0xFFFF ? 0xFFFF : static_cast<uint16_t>(lowUs);
    return lowUs >= kResetMinUs ? kReset : kZero;
}

int8_t IRAM_ATTR OneWireSlave::recvBit() {
    uint32_t tf;
    if (!waitFall(kSlotTimeoutUs, tf)) return kTimeout;
    waitUntil(tf + us(kSampleUs));
    const bool bit = high();
    const int8_t r = waitRise(tf);
    if (r != kZero) return r;
    return bit ? kOne : kZero;
}

int8_t IRAM_ATTR OneWireSlave::sendBit(bool bit) {
    uint32_t tf;
    if (!waitFall(kSlotTimeoutUs, tf)) return kTimeout;
    if (!bit) {
        pullLow();
        waitUntil(tf + us(kHoldZeroUs));
        release();
    }
    return waitRise(tf);
}

int IRAM_ATTR OneWireSlave::recvByte() {
    uint8_t v = 0;
    for (uint8_t i = 0; i < 8; ++i) {
        const int8_t b = recvBit();
        if (b < 0) return b;
        if (b) v |= static_cast<uint8_t>(1u << i);
    }
    return v;
}

int8_t IRAM_ATTR OneWireSlave::sendByte(uint8_t v) {
    for (uint8_t i = 0; i < 8; ++i, v >>= 1) {
        const int8_t r = sendBit(v & 1);
        if (r < 0) return r;
    }
    return 0;
}

void IRAM_ATTR OneWireSlave::presence() {
    const uint32_t t = now();  // right after the rising edge of the reset pulse
    waitUntil(t + us(20));
    pullLow();
    waitUntil(t + us(140));
    release();
    const uint32_t t2 = now();
    while (!high() && now() - t2 < us(300)) {
    }
}

#define OW_CHECK(expr)                         \
    do {                                       \
        const int _r = (expr);                 \
        if (_r == kReset) return OwEnd::Reset; \
        if (_r < 0) return OwEnd::Timeout;     \
    } while (0)

OwEnd IRAM_ATTR OneWireSlave::session(OwSession &s) {
    presence();
    const DellIdImage &img = *image_;
    s.img = &img;
    const int cmd = recvByte();
    if (cmd == kReset) return OwEnd::Reset;
    if (cmd < 0) return OwEnd::Timeout;
    s.romCmd = static_cast<uint8_t>(cmd);

    switch (cmd) {
        case 0x33:  // Read ROM
            for (uint8_t i = 0; i < 8; ++i) OW_CHECK(sendByte(img.rom()[i]));
            break;
        case 0xCC:  // Skip ROM
            break;
        case 0x55: {  // Match ROM
            bool match = true;
            for (uint8_t i = 0; i < 8; ++i) {
                const int b = recvByte();
                OW_CHECK(b);
                if (b != img.rom()[i]) match = false;
            }
            if (!match) return OwEnd::MatchMiss;
            break;
        }
        case 0xF0:  // Search ROM
            for (uint8_t bit = 0; bit < 64; ++bit) {
                const bool b = (img.rom()[bit >> 3] >> (bit & 7)) & 1;
                OW_CHECK(sendBit(b));
                OW_CHECK(sendBit(!b));
                const int8_t r = recvBit();
                OW_CHECK(r);
                if ((r == kOne) != b) return OwEnd::SearchMiss;
            }
            break;
        default:
            return OwEnd::UnknownRom;
    }

    const int mem = recvByte();
    if (mem == kReset) return OwEnd::Reset;
    if (mem < 0) return OwEnd::RomOnly;
    s.memCmd = static_cast<uint8_t>(mem);
    return memoryCommand(s, s.memCmd, img);
}

OwEnd IRAM_ATTR OneWireSlave::memoryCommand(OwSession &s, uint8_t cmd, const DellIdImage &img) {
    if (cmd == 0x0F || cmd == 0x55) return OwEnd::WriteIgnored;
    if (cmd != 0xF0 && cmd != 0xAA) return OwEnd::UnknownMem;  // 0xC3 (Read Data/Generate CRC) not implemented

    const int a1 = recvByte();
    OW_CHECK(a1);
    const int a2 = recvByte();
    OW_CHECK(a2);
    s.addr = static_cast<uint16_t>(a1 | (a2 << 8));

    // Only a few microseconds remain between the last address bit and the first read slot:
    // header CRC via lookup table (3 lookups), data CRC from the table pre-computed at start-up.
    const bool isMem = cmd == 0xF0;
    const uint8_t *data = isMem ? img.mem() : img.status();
    const size_t len = isMem ? img.memSize() : DellIdImage::kStatusSize;
    const uint8_t hdrCrc = crcStep(crcStep(crcStep(0, cmd), static_cast<uint8_t>(a1)), static_cast<uint8_t>(a2));
    const uint8_t dataCrc = isMem ? img.memCrcFrom(s.addr) : img.statusCrcFrom(s.addr);

    OW_CHECK(sendByte(hdrCrc));
    if (s.addr >= len) return OwEnd::Done;  // master only reads 0xFF from here on
    for (size_t i = s.addr; i < len; ++i) {
        OW_CHECK(sendByte(data[i]));
        ++s.sent;
    }
    OW_CHECK(sendByte(dataCrc));
    return OwEnd::Done;  // afterwards the master reads 0xFF only (line stays high)
}

#undef OW_CHECK

void OneWireSlave::pushLog(const OwSession &s) {
    portENTER_CRITICAL(&logMux_);
    log_[logHead_] = s;
    logHead_ = (logHead_ + 1) % kLogSize;
    if (logCount_ < kLogSize) ++logCount_;
    ++total_;
    portEXIT_CRITICAL(&logMux_);
}

size_t OneWireSlave::copyLog(OwSession *out, size_t max) const {
    portENTER_CRITICAL(&logMux_);
    const size_t n = logCount_ < max ? logCount_ : max;
    const size_t first = (logHead_ + kLogSize - n) % kLogSize;
    for (size_t i = 0; i < n; ++i) out[i] = log_[(first + i) % kLogSize];
    portEXIT_CRITICAL(&logMux_);
    return n;
}

void OneWireSlave::clearLog() {
    portENTER_CRITICAL(&logMux_);
    logHead_ = logCount_ = 0;
    portEXIT_CRITICAL(&logMux_);
}
