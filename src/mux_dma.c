/*
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later
 * version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE. See the GNU General Public License for more
 * details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program. If not, see <https://www.gnu.org/licenses/>.
 */

#include "mux_dma.h"

#include <string.h>

#if HMK_MUX_DMA_ENABLED

mux_dma_state_t mux_dma_state;

// ---------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------

uint32_t mux_dma_scr_word(const uint16_t *pins, uint32_t pin_count,
                          uint32_t step) {
  uint32_t word = 0u;
  for (uint32_t i = 0u; i < pin_count; i++) {
    if (((step >> i) & 1u) != 0u) {
      word |= pins[i];
    } else {
      word |= (uint32_t)pins[i] << 16u;
    }
  }
  return word;
}

void mux_dma_ring_order(uint8_t order[MUX_DMA_STEPS]) {
  for (uint32_t i = 0u; i < MUX_DMA_STEPS; i++) {
    order[i] = (uint8_t)((i + 1u) & (MUX_DMA_STEPS - 1u));
  }
}

bool mux_dma_adc_clock_validate(uint32_t hclk_hz, uint32_t pclk2_hz,
                                uint32_t div_field, uint32_t *adc_hz_out) {
  if (adc_hz_out != NULL) {
    *adc_hz_out = 0u;
  }
  if (hclk_hz == 0u || pclk2_hz == 0u || div_field > 15u) {
    return false;
  }
  const uint32_t adc_hz = hclk_hz / (div_field + 2u);
  if (adc_hz == 0u || adc_hz > 28000000u || adc_hz > pclk2_hz) {
    return false;
  }
  if (adc_hz_out != NULL) {
    *adc_hz_out = adc_hz;
  }
  return true;
}

static uint32_t mux_dma_ceil_ticks(uint32_t timer_hz, uint32_t ns) {
  const uint64_t numerator = (uint64_t)timer_hz * ns;
  return (uint32_t)((numerator + 999999999ull) / 1000000000ull);
}

bool mux_dma_timing(uint32_t timer_hz, uint32_t requested_delay_us,
                    uint32_t adc_hz, uint32_t sample_time_code,
                    uint32_t *period_n_out, uint32_t *compare_k_out) {
  if (timer_hz == 0u || adc_hz == 0u || period_n_out == NULL ||
      compare_k_out == NULL) {
    return false;
  }
  // K: requested settle time (at least the 2 us safe-side default) plus
  // 0.5 us for GPIO DMA latency and margin.
  const uint32_t settle_us = requested_delay_us < 2u ? 2u : requested_delay_us;
  const uint32_t compare_k =
      mux_dma_ceil_ticks(timer_hz, (settle_us * 1000u) + 500u);
  // N-K: trigger delay + all 7 conversions + margin, at least 6.5 us.
  // Sample times in half cycles by code: 1.5,7.5,13.5,28.5,41.5,55.5,71.5,
  // 239.5; conversion adds 12.5 cycles per rank.
  static const uint16_t sample_half_cycles[8] = {3u,  15u, 27u,  57u,
                                                 83u, 111u, 143u, 479u};
  const uint32_t code = sample_time_code < 8u ? sample_time_code : 7u;
  const uint32_t conv_half_cycles =
      (uint32_t)MUX_DMA_LANES * (sample_half_cycles[code] + 25u);
  const uint64_t conv_ticks =
      ((uint64_t)timer_hz * conv_half_cycles + (2ull * adc_hz) - 1u) /
      (2ull * adc_hz);
  uint32_t tail = mux_dma_ceil_ticks(timer_hz, 6500u);
  const uint32_t conv_with_margin =
      (uint32_t)conv_ticks + mux_dma_ceil_ticks(timer_hz, 500u);
  if (conv_with_margin > tail) {
    tail = conv_with_margin;
  }
  const uint32_t period_n = compare_k + tail;
  if (compare_k == 0u || period_n <= compare_k || period_n > 0xFFFFu) {
    return false;
  }
  *period_n_out = period_n;
  *compare_k_out = compare_k;
  return true;
}

uint32_t mux_dma_validate_irq(bool error_flag, bool half_flag, bool full_flag,
                              bool expected_half, uint32_t adc_remaining,
                              uint32_t gpio_remaining) {
  if (error_flag) {
    return MUX_DMA_FAULT_DMA_ERROR;
  }
  if (half_flag && full_flag) {
    return MUX_DMA_FAULT_BOTH_FLAGS;
  }
  if (!half_flag && !full_flag) {
    return MUX_DMA_FAULT_ORDER;
  }
  if (half_flag != expected_half) {
    return MUX_DMA_FAULT_ORDER;
  }
  // ADC DMA remaining: at half it has just crossed 56; by ISR entry the
  // next step may already be converting, so allow a small window below.
  // At full the counter reloads to 112 (circular) and the next frame's
  // first step may already be in flight.
  if (half_flag) {
    if (adc_remaining > MUX_DMA_HALF_HALFWORDS ||
        adc_remaining <= MUX_DMA_HALF_HALFWORDS - MUX_DMA_LANES) {
      return MUX_DMA_FAULT_REMAINING;
    }
    // Each half is one full 8-step frame.  GPIO ring: CPU pre-set step 0,
    // DMA wrote steps 1..7 (remaining 1); the next step-0 overflow may
    // race the ISR (remaining reloads to 8, then 7 after the write).
    if (gpio_remaining != 1u && gpio_remaining != 7u &&
        gpio_remaining != 8u) {
      return MUX_DMA_FAULT_REMAINING;
    }
  } else {
    if (adc_remaining > MUX_DMA_FRAME_HALFWORDS ||
        adc_remaining <= MUX_DMA_FRAME_HALFWORDS - MUX_DMA_LANES) {
      return MUX_DMA_FAULT_REMAINING;
    }
    // GPIO ring: steps 1..7 written (remaining 1); the step-0 overflow
    // may race (remaining reloads to 8, then 7 after the write).
    if (gpio_remaining != 1u && gpio_remaining != 7u &&
        gpio_remaining != 8u) {
      return MUX_DMA_FAULT_REMAINING;
    }
  }
  return MUX_DMA_FAULT_NONE;
}

void mux_dma_stage_frame(uint16_t frame[MUX_DMA_STEPS][MUX_DMA_LANES],
                         const volatile uint16_t *half) {
  for (uint32_t step = 0u; step < MUX_DMA_STEPS; step++) {
    for (uint32_t lane = 0u; lane < MUX_DMA_LANES; lane++) {
      frame[step][lane] = half[step * MUX_DMA_LANES + lane];
    }
  }
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

void mux_dma_init(void) {
  memset(&mux_dma_state, 0, sizeof(mux_dma_state));
  mux_dma_state.expect_half = true;
}

void mux_dma_reset_diagnostics(void) {
  mux_dma_state_t *state = &mux_dma_state;
  state->half_count = 0u;
  state->full_count = 0u;
  state->irq_entries = 0u;
  state->published_generations = 0u;
  state->rejected_frames = 0u;
  state->max_isr_cycles = 0u;
  state->read_failed = false;
  state->reset_id++;
  // error/fallback/recovery counts and the latched fault reason are the
  // since-boot history and deliberately survive.
}

void mux_dma_note_fault(uint32_t reason) {
  mux_dma_state.fault_reason = reason;
  mux_dma_state.fault_latched = true;
  mux_dma_state.error_count++;
}

void mux_dma_note_fallback(void) { mux_dma_state.fallback_count++; }
void mux_dma_note_recovery(void) { mux_dma_state.recovery_count++; }

// ---------------------------------------------------------------------------
// Command 172 serialization
// ---------------------------------------------------------------------------

static void mux_dma_put_u16(uint8_t *dst, uint16_t value) {
  dst[0] = (uint8_t)(value & 0xFFu);
  dst[1] = (uint8_t)((value >> 8u) & 0xFFu);
}

static void mux_dma_put_u32(uint8_t *dst, uint32_t value) {
  dst[0] = (uint8_t)(value & 0xFFu);
  dst[1] = (uint8_t)((value >> 8u) & 0xFFu);
  dst[2] = (uint8_t)((value >> 16u) & 0xFFu);
  dst[3] = (uint8_t)((value >> 24u) & 0xFFu);
}

static uint32_t mux_dma_features(void) {
  uint32_t features = MUX_DMA_FEATURE_SUPPORTED | MUX_DMA_FEATURE_SNAPSHOT |
                      MUX_DMA_FEATURE_RESET | MUX_DMA_FEATURE_AUDIT;
#if HMK_ADC_MUX_TIMER_DMA
  features |= MUX_DMA_FEATURE_MUX_DMA;
#endif
  return features;
}

static uint32_t mux_dma_state_flags(void) {
  const mux_dma_state_t *state = &mux_dma_state;
  uint32_t flags = 0u;
  if (state->snapshot_valid) {
    flags |= MUX_DMA_FLAG_SNAPSHOT_VALID;
  }
  if (state->audit.clock_valid) {
    flags |= MUX_DMA_FLAG_CLOCK_VALID;
  }
  if (state->read_failed) {
    flags |= MUX_DMA_FLAG_READ_FAILED;
  }
  if (state->error_count != 0u) {
    flags |= MUX_DMA_FLAG_DMA_ERROR;
  }
  if (state->fallback_count != 0u) {
    flags |= MUX_DMA_FLAG_HW_FALLBACK;
  }
  if (state->fault_latched) {
    flags |= MUX_DMA_FLAG_FAULT_LATCHED;
  }
  if (state->audit.clock_rejected) {
    flags |= MUX_DMA_FLAG_CLOCK_REJECTED;
  }
  return flags;
}

static void mux_dma_fill_header(uint8_t *payload, uint8_t operation,
                                uint16_t page_index, uint16_t page_count,
                                uint16_t data_bytes) {
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = operation;
  mux_dma_put_u16(payload + 2, page_index);
  mux_dma_put_u16(payload + 4, page_count);
  mux_dma_put_u16(payload + 6, data_bytes);
  mux_dma_put_u32(payload + 8, mux_dma_state.snapshot_id);
  mux_dma_put_u32(payload + 12, mux_dma_state.reset_id);
}

#define MUX_DMA_CONTROL_BYTES 24u

static void mux_dma_fill_control(uint8_t *payload, uint8_t operation,
                                 uint32_t clock_hz) {
  mux_dma_fill_header(payload, operation, 0u, 1u,
                      (uint16_t)MUX_DMA_CONTROL_BYTES);
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  mux_dma_put_u32(data + 0, mux_dma_features());
  mux_dma_put_u32(data + 4, clock_hz);
  mux_dma_put_u32(data + 8, mux_dma_state_flags());
  mux_dma_put_u32(data + 12, MUX_DMA_SNAPSHOT_BYTES);
  mux_dma_put_u16(data + 16, (uint16_t)MUX_DMA_MAX_PAGES);
  data[18] = (uint8_t)MUX_DMA_MODE;
  data[19] = 0u;
  mux_dma_put_u32(data + 20, mux_dma_state.audit.tmr_period_n);
}

bool mux_dma_command_query(uint8_t *payload) {
  if (payload == NULL) {
    return false;
  }
  mux_dma_fill_control(payload, (uint8_t)MUX_DMA_OP_QUERY, 0u);
  return true;
}

bool mux_dma_command_reset_response(uint8_t *payload) {
  if (payload == NULL) {
    return false;
  }
  mux_dma_fill_control(payload, (uint8_t)MUX_DMA_OP_RESET, 0u);
  return true;
}

bool mux_dma_command_commit(const mux_dma_snapshot_source_t *source,
                            uint8_t *payload) {
  if (payload == NULL || source == NULL) {
    return false;
  }
  mux_dma_state_t *state = &mux_dma_state;
  const mux_dma_audit_t *audit = &state->audit;
  state->snapshot_id++;
  state->read_failed = false;

  uint32_t fields[MUX_DMA_SNAPSHOT_FIELDS];
  memset(fields, 0, sizeof(fields));
  fields[MUX_DMA_F_VERSION] = MUX_DMA_FORMAT_VERSION;
  fields[MUX_DMA_F_MODE] = MUX_DMA_MODE;
  fields[MUX_DMA_F_STATE_FLAGS] = mux_dma_state_flags() |
                                 MUX_DMA_FLAG_SNAPSHOT_VALID;
  fields[MUX_DMA_F_RESET_ID] = state->reset_id;
  fields[MUX_DMA_F_SNAPSHOT_ID] = state->snapshot_id;
  fields[MUX_DMA_F_CLOCK_HZ] = source->clock_hz;
  fields[MUX_DMA_F_HCLK_HZ] = audit->hclk_hz;
  fields[MUX_DMA_F_PCLK1_HZ] = audit->pclk1_hz;
  fields[MUX_DMA_F_PCLK2_HZ] = audit->pclk2_hz;
  fields[MUX_DMA_F_TMR2_HZ] = audit->tmr2_hz;
  fields[MUX_DMA_F_ADC_HZ] = audit->adc_hz;
  fields[MUX_DMA_F_ADC_DIV_FIELD] = audit->adc_div_field;
  fields[MUX_DMA_F_CCTRL_AFTER_DIV_SET] = audit->cctrl_after_div_set;
  fields[MUX_DMA_F_CCTRL_AFTER_RESET] = audit->cctrl_after_reset;
  fields[MUX_DMA_F_CCTRL_AFTER_REAPPLY] = audit->cctrl_after_reapply;
  fields[MUX_DMA_F_CCTRL_AFTER_CAL] = audit->cctrl_after_cal;
  fields[MUX_DMA_F_CCTRL_RUNTIME] = source->cctrl_runtime;
  fields[MUX_DMA_F_SPT1_RAW] = audit->spt1_raw;
  fields[MUX_DMA_F_SPT2_RAW] = audit->spt2_raw;
  fields[MUX_DMA_F_OSQ1_RAW] = audit->osq1_raw;
  fields[MUX_DMA_F_OSQ2_RAW] = audit->osq2_raw;
  fields[MUX_DMA_F_OSQ3_RAW] = audit->osq3_raw;
  fields[MUX_DMA_F_SEQ_LEN] = audit->seq_len;
  fields[MUX_DMA_F_SAMPLE_TIME_CODE] = audit->sample_time_code;
  fields[MUX_DMA_F_TMR_PERIOD_N] = audit->tmr_period_n;
  fields[MUX_DMA_F_TMR_COMPARE_K] = audit->tmr_compare_k;
  fields[MUX_DMA_F_REQUESTED_DELAY_US] = audit->requested_delay_us;
  fields[MUX_DMA_F_COMPUTED_WAIT_CYCLES] = audit->computed_wait_cycles;
  // Observed settle wait is not measured on this build: 0 = unmeasured.
  fields[MUX_DMA_F_OBSERVED_WAIT_CYCLES] = 0u;
  fields[MUX_DMA_F_GPIO_DMA_REMAINING] = source->gpio_dma_remaining;
  fields[MUX_DMA_F_ADC_DMA_REMAINING] = source->adc_dma_remaining;
  fields[MUX_DMA_F_HALF_COUNT] = state->half_count;
  fields[MUX_DMA_F_FULL_COUNT] = state->full_count;
  fields[MUX_DMA_F_IRQ_ENTRIES] = state->irq_entries;
  fields[MUX_DMA_F_PUBLISHED_GENERATIONS] = state->published_generations;
  fields[MUX_DMA_F_REJECTED_FRAMES] = state->rejected_frames;
  fields[MUX_DMA_F_ERROR_COUNT] = state->error_count;
  fields[MUX_DMA_F_FALLBACK_COUNT] = state->fallback_count;
  fields[MUX_DMA_F_FAULT_REASON] = state->fault_reason;
  fields[MUX_DMA_F_MAX_ISR_CYCLES] = state->max_isr_cycles;
  fields[MUX_DMA_F_FULL_SCAN_GENERATION] = source->full_scan_generation;
  fields[MUX_DMA_F_ADC_START_PATH] = source->adc_start_path;
  fields[MUX_DMA_F_MATRIX_SCAN_COUNT] = source->matrix_scan_count;
  fields[MUX_DMA_F_MISSED_GENERATION_COUNT] =
      source->missed_generation_count;
  fields[MUX_DMA_F_DEVICE_CYCLE_COUNT] = source->device_cycle_count;
  fields[MUX_DMA_F_GPIO_DMA_ERROR_COUNT] = state->gpio_dma_error_count;
  fields[MUX_DMA_F_RECOVERY_COUNT] = state->recovery_count;
  fields[MUX_DMA_F_RESERVED] = 0u;

  for (uint32_t i = 0u; i < MUX_DMA_SNAPSHOT_FIELDS; i++) {
    mux_dma_put_u32(state->snapshot_data + i * 4u, fields[i]);
  }
  state->snapshot_valid = true;
  mux_dma_fill_control(payload, (uint8_t)MUX_DMA_OP_COMMIT, source->clock_hz);
  return true;
}

bool mux_dma_command_read_page(uint16_t page_index,
                               uint32_t expected_snapshot_id,
                               uint8_t *payload) {
  if (payload == NULL || !mux_dma_state.snapshot_valid ||
      expected_snapshot_id != mux_dma_state.snapshot_id ||
      page_index >= MUX_DMA_MAX_PAGES) {
    return false;
  }
  const uint32_t offset = (uint32_t)page_index * MUX_DMA_PAGE_DATA_BYTES;
  uint32_t data_bytes = MUX_DMA_SNAPSHOT_BYTES - offset;
  if (data_bytes > MUX_DMA_PAGE_DATA_BYTES) {
    data_bytes = MUX_DMA_PAGE_DATA_BYTES;
  }
  mux_dma_fill_header(payload, (uint8_t)MUX_DMA_OP_PAGE, page_index,
                      (uint16_t)MUX_DMA_MAX_PAGES, (uint16_t)data_bytes);
  memcpy(payload + MUX_DMA_PAGE_HEADER_BYTES,
         mux_dma_state.snapshot_data + offset, data_bytes);
  return true;
}

#endif // HMK_MUX_DMA_ENABLED
