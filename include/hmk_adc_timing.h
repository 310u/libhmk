#pragma once

#include <stdbool.h>
#include <stdint.h>

static inline uint32_t hmk_adc_timer_clock_hz(uint32_t ahb_hz,
                                              uint32_t apb1_hz) {
  if (ahb_hz == 0u || apb1_hz == 0u || apb1_hz > ahb_hz)
    return 0u;

  return apb1_hz == ahb_hz ? apb1_hz : apb1_hz * 2u;
}

static inline bool hmk_adc_hw_trigger_period(uint32_t timer_hz,
                                             uint32_t delay_us, uint32_t div,
                                             uint32_t *period_out) {
  if (timer_hz == 0u || delay_us == 0u || delay_us > 50u || !period_out)
    return false;

  const uint64_t numerator = (uint64_t)timer_hz * delay_us;
  const uint64_t denominator = ((uint64_t)div + 1u) * 1000000u;
  const uint64_t ceil_period = (numerator + denominator - 1u) / denominator;

  *period_out = (uint32_t)(ceil_period - 1u);
  return true;
}

static inline bool hmk_adc_generation_stalled(uint32_t now_ms,
                                              uint32_t last_change_ms,
                                              uint32_t timeout_ms) {
  return (uint32_t)(now_ms - last_change_ms) >= timeout_ms;
}

// The first DMA callback runs inside init, before the first full scan exists.
static inline bool hmk_adc_try_hw(volatile bool *active, bool (*init)(bool)) {
  *active = true;
  if (init(true))
    return true;
  *active = false;
  return false;
}

static inline bool hmk_adc_wait_failed(uint32_t now, uint32_t start,
                                       uint32_t timeout, bool fault) {
  return fault || (uint32_t)(now - start) >= timeout;
}
