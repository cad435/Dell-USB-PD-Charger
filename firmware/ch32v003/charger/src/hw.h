// Small timing helpers (SysTick runs at HCLK = 48 MHz, FUNCONF_SYSTICK_USE_HCLK).
#pragma once
#include "ch32v003fun.h"

#define TICKS_PER_US (FUNCONF_SYSTEM_CORE_CLOCK / 1000000)
#define TICKS_PER_MS (FUNCONF_SYSTEM_CORE_CLOCK / 1000)

static inline uint32_t now(void) { return SysTick->CNT; }
static inline uint32_t us(uint32_t v) { return v * TICKS_PER_US; }
static inline void wait_until(uint32_t t) { while ((int32_t)(now() - t) < 0) {} }

// Milliseconds since start. Call at least every 89 s (SysTick wraps); no division (RV32EC has no divider).
uint32_t millis(void);
