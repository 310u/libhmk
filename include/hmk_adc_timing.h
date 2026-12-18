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

// Raw HID command 169, version 1. All words are little endian on AT32.
typedef enum {
  HMK_ADC_NO_FAILURE = 0,
  HMK_ADC_PERIOD_INVALID = 1,
  HMK_ADC_CAL_PREP_TIMEOUT = 2,
  HMK_ADC_CAL_TIMEOUT = 3,
  HMK_ADC_FIRST_SCAN_TIMEOUT = 4,
  HMK_ADC_DMA_ERROR = 5,
  HMK_ADC_RUNTIME_STALL = 6,
} hmk_adc_failure_stage_t;

typedef struct {
  uint32_t version;
  uint32_t stage;
  uint32_t timer_hz;
  uint32_t delay_us;
  uint32_t tmr_ctrl1;
  uint32_t tmr_ctrl2;
  uint32_t tmr_ists;
  uint32_t tmr_counter;
  uint32_t tmr_period;
  uint32_t adc_ctrl2;
  uint32_t adc_status;
  uint32_t dma_remaining;
  uint32_t dma_completed;
  uint32_t mux_channel;
  uint32_t first_scan_elapsed_us;
} hmk_adc_failure_t;

_Static_assert(sizeof(hmk_adc_failure_t) == 60u, "ADC snapshot wire format");

static inline hmk_adc_failure_stage_t
hmk_adc_failure_reason(hmk_adc_failure_stage_t stage, bool dma_error) {
  return dma_error ? HMK_ADC_DMA_ERROR : stage;
}
