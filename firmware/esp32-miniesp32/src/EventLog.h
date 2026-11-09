#pragma once
#include <Arduino.h>

// Ring buffer for text messages (used from the loop task only), mirrored to Serial.
class EventLog {
public:
    static constexpr size_t kSize = 60;

    void add(const String &msg) {
        char ts[16];
        snprintf(ts, sizeof(ts), "[%7.1f] ", millis() / 1000.0);
        lines_[head_] = String(ts) + msg;
        Serial.println(lines_[head_]);
        head_ = (head_ + 1) % kSize;
        if (count_ < kSize) ++count_;
    }

    void printf(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
        char buf[200];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        add(buf);
    }

    String dump() const {
        String r;
        const size_t first = (head_ + kSize - count_) % kSize;
        for (size_t i = 0; i < count_; ++i) {
            r += lines_[(first + i) % kSize];
            r += '\n';
        }
        return r;
    }

    void clear() { head_ = count_ = 0; }

private:
    String lines_[kSize];
    size_t head_ = 0, count_ = 0;
};
