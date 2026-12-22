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

// Phase 3-C1.2: the judgement below is the pre-existing acceptance rule
// reorganised to return a detail reason and fail mask for one observation
// set.  No condition is relaxed: HT boundary 56 / TC boundary 112, ADC
// remaining in (B-7, B], a stable GPIO attempt with (1, ODT 7, CNT >= K,
// ADC == B) or (8, ODT 0), and DMA2 HDT progress evidence are all still
// required, in the original priority order.
bool mux_dma_phase_evaluate(bool progressed, uint32_t remaining,
                            uint32_t pins, uint32_t timer_count,
                            uint32_t compare_k, uint32_t *detail_out,
                            uint32_t *fail_mask_out) {
  uint32_t detail = MUX_DMA_DETAIL_NONE;
  uint32_t fail_mask = 0u;
  if (!progressed) {
    fail_mask |= MUX_DMA_FAIL_GPIO_NO_HDT;
    detail = MUX_DMA_DETAIL_GPIO_NO_HDT;
  }
  if (remaining == 1u) {
    if (pins != 7u) {
      fail_mask |= MUX_DMA_FAIL_PIN_MISMATCH;
      if (detail == MUX_DMA_DETAIL_NONE) {
        detail = MUX_DMA_DETAIL_PIN_MISMATCH;
      }
    }
    if (timer_count < compare_k) {
      fail_mask |= MUX_DMA_FAIL_TIMER_PHASE;
      if (detail == MUX_DMA_DETAIL_NONE) {
        detail = MUX_DMA_DETAIL_TIMER_PHASE;
      }
    }
  } else if (remaining == 8u) {
    if (pins != 0u) {
      fail_mask |= MUX_DMA_FAIL_PIN_MISMATCH;
      if (detail == MUX_DMA_DETAIL_NONE) {
        detail = MUX_DMA_DETAIL_PIN_MISMATCH;
      }
    }
  } else {
    fail_mask |= MUX_DMA_FAIL_GPIO_RANGE;
    if (detail == MUX_DMA_DETAIL_NONE) {
      detail = MUX_DMA_DETAIL_GPIO_RANGE;
    }
  }
  if (detail_out != NULL) {
    *detail_out = detail;
  }
  if (fail_mask_out != NULL) {
    *fail_mask_out = fail_mask;
  }
  return fail_mask == 0u;
}

void mux_dma_evaluate(const mux_dma_observation_t *observation,
                      mux_dma_verdict_t *verdict) {
  memset(verdict, 0, sizeof(*verdict));
  verdict->fault_reason = MUX_DMA_FAULT_NONE;
  verdict->detail_reason = MUX_DMA_DETAIL_NONE;
  if (observation == NULL) {
    verdict->fault_reason = MUX_DMA_FAULT_ORDER;
    verdict->detail_reason = MUX_DMA_DETAIL_UNKNOWN;
    return;
  }
  const mux_dma_observation_t *obs = observation;
  uint32_t fail_mask = 0u;

  // GPIO phase: the first stable attempt satisfying the phase rule wins,
  // exactly like the ISR retry loop.  Transient unstable attempts that a
  // later stable attempt recovers from are not final-rejection evidence.
  uint32_t normalized = 0u;
  bool phase_ok = false;
  uint32_t phase_detail = MUX_DMA_DETAIL_NONE;
  if (obs->attempt_count > 0u) {
    bool any_stable = false;
    uint32_t stable_fail_mask = 0u;
    uint32_t last_stable_detail = MUX_DMA_DETAIL_NONE;
    const uint32_t attempts =
        obs->attempt_count < 3u ? obs->attempt_count : 3u;
    for (uint32_t i = 0u; i < attempts; i++) {
      const mux_dma_attempt_t *attempt = &obs->attempts[i];
      if (attempt->before != attempt->after) {
        continue;
      }
      any_stable = true;
      uint32_t detail = MUX_DMA_DETAIL_NONE;
      uint32_t mask = 0u;
      if (mux_dma_phase_evaluate(obs->progressed, attempt->after,
                                 attempt->odt, attempt->cnt,
                                 obs->compare_k, &detail, &mask)) {
        phase_ok = true;
        normalized = attempt->after;
        break;
      }
      stable_fail_mask |= mask;
      last_stable_detail = detail;
    }
    if (!phase_ok) {
      normalized = 0u;
      if (!obs->progressed) {
        fail_mask |= MUX_DMA_FAIL_GPIO_NO_HDT;
        phase_detail = MUX_DMA_DETAIL_GPIO_NO_HDT;
      }
      if (!any_stable) {
        fail_mask |= MUX_DMA_FAIL_GPIO_UNSTABLE;
        if (phase_detail == MUX_DMA_DETAIL_NONE) {
          phase_detail = MUX_DMA_DETAIL_GPIO_UNSTABLE;
        }
      } else {
        fail_mask |= stable_fail_mask;
        if (phase_detail == MUX_DMA_DETAIL_NONE) {
          phase_detail = last_stable_detail;
        }
      }
    }
  } else if (obs->gpio_normalized_valid) {
    normalized = obs->gpio_normalized;
    phase_ok = normalized == 1u || normalized == 8u;
    if (!phase_ok) {
      fail_mask |= MUX_DMA_FAIL_GPIO_RANGE;
      phase_detail = MUX_DMA_DETAIL_GPIO_RANGE;
    }
  }
  verdict->gpio_normalized = normalized;
  verdict->phase_ok = phase_ok;

  const uint32_t boundary =
      (obs->half_flag && !obs->full_flag)
          ? MUX_DMA_HALF_HALFWORDS
          : ((obs->full_flag && !obs->half_flag)
                 ? MUX_DMA_FRAME_HALFWORDS
                 : (obs->expected_half ? MUX_DMA_HALF_HALFWORDS
                                       : MUX_DMA_FRAME_HALFWORDS));
  const bool adc_range = obs->adc_remaining > boundary ||
                         obs->adc_remaining <= boundary - MUX_DMA_LANES;
  if (adc_range) {
    fail_mask |= MUX_DMA_FAIL_ADC_RANGE;
  }
  // ADC already advanced into the next step while GPIO still shows the
  // pre-overflow position.
  const bool skew = normalized == 1u && obs->adc_remaining < boundary;
  if (skew) {
    fail_mask |= MUX_DMA_FAIL_ADC_GPIO_SKEW;
  }
  const bool gpio_check_fail =
      normalized != 8u &&
      !(normalized == 1u && obs->adc_remaining == boundary);

  if (obs->error_flag) {
    fail_mask |= MUX_DMA_FAIL_DMA1_DTERR;
  }
  if (obs->gpio_error) {
    fail_mask |= MUX_DMA_FAIL_DMA2_DTERR;
  }
  if (obs->half_flag && obs->full_flag) {
    fail_mask |= MUX_DMA_FAIL_HT_TC_BOTH;
  } else if (!obs->half_flag && !obs->full_flag) {
    fail_mask |= MUX_DMA_FAIL_HT_TC_MISSING;
  } else if (obs->half_flag != obs->expected_half) {
    fail_mask |= MUX_DMA_FAIL_HT_TC_ORDER;
  }
  if (obs->post_copy) {
    if (obs->post_ht) {
      fail_mask |= MUX_DMA_FAIL_NEXT_HT_DURING_COPY;
    }
    if (obs->post_tc) {
      fail_mask |= MUX_DMA_FAIL_NEXT_TC_DURING_COPY;
    }
    if (obs->post_adc_error) {
      fail_mask |= MUX_DMA_FAIL_DMA1_DTERR;
    }
    if (obs->post_gpio_error) {
      fail_mask |= MUX_DMA_FAIL_DMA2_DTERR;
    }
  }
  verdict->fail_mask = fail_mask;

  // Existing priority: DMA1 error, both flags, missing/order, remaining.
  if (obs->error_flag) {
    verdict->fault_reason = MUX_DMA_FAULT_DMA_ERROR;
    verdict->detail_reason = MUX_DMA_DETAIL_DMA1_ERROR;
    return;
  }
  if (obs->half_flag && obs->full_flag) {
    verdict->fault_reason = MUX_DMA_FAULT_BOTH_FLAGS;
    verdict->detail_reason = MUX_DMA_DETAIL_HT_TC_BOTH;
    return;
  }
  if (!obs->half_flag && !obs->full_flag) {
    verdict->fault_reason = MUX_DMA_FAULT_ORDER;
    verdict->detail_reason = MUX_DMA_DETAIL_HT_TC_MISSING;
    return;
  }
  if (obs->half_flag != obs->expected_half) {
    verdict->fault_reason = MUX_DMA_FAULT_ORDER;
    verdict->detail_reason = MUX_DMA_DETAIL_HT_TC_ORDER;
    return;
  }
  if (adc_range || gpio_check_fail) {
    verdict->fault_reason = MUX_DMA_FAULT_REMAINING;
    if (!phase_ok && phase_detail != MUX_DMA_DETAIL_NONE) {
      // The phase loop runs before the remaining check in the ISR, so a
      // phase failure is the primary cause; ADC_RANGE stays in the mask.
      verdict->detail_reason = phase_detail;
    } else if (adc_range) {
      verdict->detail_reason = MUX_DMA_DETAIL_ADC_RANGE;
    } else if (skew) {
      verdict->detail_reason = MUX_DMA_DETAIL_ADC_GPIO_SKEW;
    } else {
      verdict->detail_reason = MUX_DMA_DETAIL_GPIO_RANGE;
    }
    return;
  }
  // Post-copy overwrite guard, original priority: GPIO error, ADC error,
  // then a next completion during the copy.
  if (obs->post_copy &&
      (obs->post_gpio_error || obs->post_adc_error || obs->post_ht ||
       obs->post_tc)) {
    if (obs->post_gpio_error) {
      verdict->fault_reason = MUX_DMA_FAULT_GPIO_DMA_ERROR;
      verdict->detail_reason = MUX_DMA_DETAIL_DMA2_ERROR;
    } else if (obs->post_adc_error) {
      verdict->fault_reason = MUX_DMA_FAULT_DMA_ERROR;
      verdict->detail_reason = MUX_DMA_DETAIL_DMA1_ERROR;
    } else {
      verdict->fault_reason = MUX_DMA_FAULT_BOTH_FLAGS;
      verdict->detail_reason = MUX_DMA_DETAIL_NEXT_DURING_COPY;
    }
    return;
  }
  verdict->fault_reason = MUX_DMA_FAULT_NONE;
  verdict->detail_reason = MUX_DMA_DETAIL_NONE;
}

uint32_t mux_dma_validate_irq(bool error_flag, bool half_flag, bool full_flag,
                              bool expected_half, uint32_t adc_remaining,
                              uint32_t gpio_remaining) {
  mux_dma_observation_t observation;
  memset(&observation, 0, sizeof(observation));
  observation.error_flag = error_flag;
  observation.half_flag = half_flag;
  observation.full_flag = full_flag;
  observation.expected_half = expected_half;
  observation.progressed = true;
  observation.adc_remaining = adc_remaining;
  observation.gpio_normalized_valid = true;
  observation.gpio_normalized = gpio_remaining;
  mux_dma_verdict_t verdict;
  mux_dma_evaluate(&observation, &verdict);
  return verdict.fault_reason;
}

bool mux_dma_phase_ok(bool progressed, uint32_t remaining, uint32_t pins,
                      uint32_t timer_count, uint32_t compare_k) {
  return mux_dma_phase_evaluate(progressed, remaining, pins, timer_count,
                                compare_k, NULL, NULL);
}

bool mux_dma_can_publish(bool initialized, bool half_flag) {
  return initialized || !half_flag;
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
  // error/fallback/recovery counts, the latched fault reason and the
  // C1.1 first-fault record (plus its secondary counter) are the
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
// Phase 3-C1.1 first-fault record (observation only)
// ---------------------------------------------------------------------------

static bool mux_dma_fault_field_valid(const uint32_t *fields,
                                      uint32_t index) {
  return (fields[MUX_DMA_FF_VALID_MASK_0 + index / 32u] &
          (1u << (index % 32u))) != 0u;
}

uint32_t mux_dma_fault_record_state(void) {
  return __atomic_load_n((uint32_t *)&mux_dma_state.fault_record_state,
                         __ATOMIC_ACQUIRE);
}

void mux_dma_fault_note_secondary(void) {
  (void)__atomic_fetch_add((uint32_t *)&mux_dma_state.secondary_fault_count,
                           1u, __ATOMIC_ACQ_REL);
}

uint32_t *mux_dma_fault_reserve(void) {
  uint32_t expected = MUX_DMA_FAULT_STATE_EMPTY;
  if (!__atomic_compare_exchange_n(
          (uint32_t *)&mux_dma_state.fault_record_state, &expected,
          MUX_DMA_FAULT_STATE_WRITING, false, __ATOMIC_ACQ_REL,
          __ATOMIC_ACQUIRE)) {
    // A record already exists (or is being written): count, never wait.
    mux_dma_fault_note_secondary();
    return NULL;
  }
  memset(mux_dma_state.fault_record_fields, 0,
         sizeof(mux_dma_state.fault_record_fields));
  return mux_dma_state.fault_record_fields;
}

void mux_dma_fault_set(uint32_t *fields, uint32_t index, uint32_t value) {
  if (fields == NULL || index >= MUX_DMA_FAULT_RECORD_FIELDS) {
    return;
  }
  fields[index] = value;
  fields[MUX_DMA_FF_VALID_MASK_0 + index / 32u] |= 1u << (index % 32u);
}

static void mux_dma_fault_set_if_unset(uint32_t *fields, uint32_t index,
                                       uint32_t value) {
  if (!mux_dma_fault_field_valid(fields, index)) {
    mux_dma_fault_set(fields, index, value);
  }
}

static void mux_dma_fault_set_if_unset_nonzero(uint32_t *fields,
                                               uint32_t index,
                                               uint32_t value) {
  if (value != 0u) {
    mux_dma_fault_set_if_unset(fields, index, value);
  }
}

void mux_dma_fault_publish(uint32_t *fields) {
  if (fields == NULL) {
    return;
  }
  mux_dma_state_t *state = &mux_dma_state;
  const mux_dma_audit_t *audit = &state->audit;
  mux_dma_fault_set(fields, MUX_DMA_FF_VERSION,
                    MUX_DMA_FAULT_RECORD_VERSION);
  mux_dma_fault_set(fields, MUX_DMA_FF_BYTE_LENGTH,
                    MUX_DMA_FAULT_RECORD_BYTES);
  // Only the first fault is kept, so the record id is fixed at 1.
  mux_dma_fault_set(fields, MUX_DMA_FF_RECORD_ID, 1u);
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_RESET_ID_AT_FAULT,
                             state->reset_id);
  mux_dma_fault_set(fields, MUX_DMA_FF_SECONDARY_COUNT_AT_CAPTURE,
                    state->secondary_fault_count);
  mux_dma_fault_set(fields, MUX_DMA_FF_MODE, MUX_DMA_MODE);
  mux_dma_fault_set_if_unset_nonzero(fields, MUX_DMA_FF_HCLK_HZ,
                                     audit->hclk_hz);
  mux_dma_fault_set_if_unset_nonzero(fields, MUX_DMA_FF_TMR2_HZ,
                                     audit->tmr2_hz);
  mux_dma_fault_set_if_unset_nonzero(fields, MUX_DMA_FF_ADC_HZ,
                                     audit->adc_hz);
  mux_dma_fault_set_if_unset_nonzero(fields, MUX_DMA_FF_PCLK2_HZ,
                                     audit->pclk2_hz);
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_ADC_DIV_FIELD,
                             audit->adc_div_field);
  mux_dma_fault_set_if_unset_nonzero(fields, MUX_DMA_FF_REQUESTED_DELAY_US,
                                     audit->requested_delay_us);
  mux_dma_fault_set_if_unset_nonzero(fields, MUX_DMA_FF_TMR_PERIOD_N,
                                     audit->tmr_period_n);
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_TMR_COMPARE_K,
                             audit->tmr_compare_k);
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_HALF_COUNT,
                             state->half_count);
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_FULL_COUNT,
                             state->full_count);
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_IRQ_ENTRIES,
                             state->irq_entries);
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_PUBLISHED_GENERATIONS,
                             state->published_generations);
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_REJECTED_FRAMES,
                             state->rejected_frames);
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_MAX_ISR_CYCLES_AT_FAULT,
                             state->max_isr_cycles);
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_ERROR_COUNT_AT_FAULT,
                             state->error_count);
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_FALLBACK_COUNT_AT_FAULT,
                             state->fallback_count);
  mux_dma_fault_set_if_unset(
      fields, MUX_DMA_FF_GPIO_DMA_ERROR_COUNT_AT_FAULT,
      state->gpio_dma_error_count);
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_RECOVERY_COUNT_AT_FAULT,
                             state->recovery_count);
  if (state->cmd_seen) {
    mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_CMD_LAST_ID,
                               state->cmd_last_id);
    mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_CMD_LAST_OP,
                               state->cmd_last_op);
    if (state->cmd_page_valid) {
      mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_CMD_LAST_PAGE,
                                 state->cmd_last_page);
    }
    mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_CMD_LAST_START_CYCLE,
                               state->cmd_last_start_cycle);
    if (state->cmd_end_valid && !state->cmd_in_progress) {
      mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_CMD_LAST_END_CYCLE,
                                 state->cmd_last_end_cycle);
    }
    mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_CMD_IN_PROGRESS,
                               state->cmd_in_progress ? 1u : 0u);
  }
  if (state->cmd_commit_count != 0u) {
    mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_CMD_LAST_COMMIT_ID,
                               state->cmd_last_commit_id);
  }
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_COMMIT_COUNT_AT_FAULT,
                             state->cmd_commit_count);
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_SEQ_LEN, audit->seq_len);
  mux_dma_fault_set_if_unset(fields, MUX_DMA_FF_SAMPLE_TIME_CODE,
                             audit->sample_time_code);
  mux_dma_fault_set(fields, MUX_DMA_FF_RESERVED1, 0u);
  mux_dma_fault_set(fields, MUX_DMA_FF_RESERVED0, 0u);
  // The masks describe themselves as observed.
  mux_dma_fault_set(fields, MUX_DMA_FF_VALID_MASK_0,
                    fields[MUX_DMA_FF_VALID_MASK_0]);
  mux_dma_fault_set(fields, MUX_DMA_FF_VALID_MASK_1,
                    fields[MUX_DMA_FF_VALID_MASK_1]);
  mux_dma_fault_set(fields, MUX_DMA_FF_VALID_MASK_2,
                    fields[MUX_DMA_FF_VALID_MASK_2]);
  __atomic_thread_fence(__ATOMIC_RELEASE);
  __atomic_store_n((uint32_t *)&state->fault_record_state,
                   MUX_DMA_FAULT_STATE_VALID, __ATOMIC_RELEASE);
}

void mux_dma_note_command_begin(uint32_t command_id, uint32_t op,
                                uint32_t page, bool page_valid,
                                uint32_t start_cycle) {
  mux_dma_state.cmd_last_id = command_id;
  mux_dma_state.cmd_last_op = op;
  mux_dma_state.cmd_last_page = page;
  mux_dma_state.cmd_page_valid = page_valid;
  mux_dma_state.cmd_last_start_cycle = start_cycle;
  mux_dma_state.cmd_end_valid = false;
  mux_dma_state.cmd_in_progress = true;
  mux_dma_state.cmd_seen = true;
}

void mux_dma_note_command_end(uint32_t end_cycle) {
  mux_dma_state.cmd_last_end_cycle = end_cycle;
  mux_dma_state.cmd_end_valid = true;
  mux_dma_state.cmd_in_progress = false;
}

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
  state->cmd_last_commit_id = state->snapshot_id;
  state->cmd_commit_count++;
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

bool mux_dma_command_fault_info(uint32_t current_adc_start_path,
                                uint8_t *payload) {
  if (payload == NULL) {
    return false;
  }
  const uint32_t record_state = mux_dma_fault_record_state();
  const uint32_t record_id =
      record_state == MUX_DMA_FAULT_STATE_EMPTY ? 0u : 1u;
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = (uint8_t)MUX_DMA_OP_FAULT_INFO;
  mux_dma_put_u16(payload + 2, 0u);
  mux_dma_put_u16(payload + 4,
                  record_state == MUX_DMA_FAULT_STATE_VALID
                      ? (uint16_t)MUX_DMA_FAULT_RECORD_PAGES
                      : (uint16_t)0u);
  mux_dma_put_u16(payload + 6, (uint16_t)MUX_DMA_FAULT_INFO_BYTES);
  // Header id slots: record_id and the *current* reset_id (the at-fault
  // reset_id lives inside the record and may differ after a RESET).
  mux_dma_put_u32(payload + 8, record_id);
  mux_dma_put_u32(payload + 12, mux_dma_state.reset_id);
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  mux_dma_put_u32(data + 0, record_state);
  mux_dma_put_u32(data + 4, MUX_DMA_FAULT_RECORD_VERSION);
  mux_dma_put_u32(data + 8, MUX_DMA_FAULT_RECORD_BYTES);
  mux_dma_put_u32(data + 12, record_id);
  mux_dma_put_u32(data + 16, MUX_DMA_FAULT_RECORD_PAGES);
  mux_dma_put_u32(data + 20, mux_dma_state.secondary_fault_count);
  mux_dma_put_u32(data + 24, mux_dma_state.reset_id);
  mux_dma_put_u32(data + 28, current_adc_start_path);
  mux_dma_put_u32(data + 32, mux_dma_state.fault_reason);
  mux_dma_put_u32(data + 36,
                  record_state == MUX_DMA_FAULT_STATE_VALID
                      ? mux_dma_state.fault_record_fields
                            [MUX_DMA_FF_DETAIL_REASON]
                      : 0u);
  return true;
}

bool mux_dma_command_fault_page(uint16_t page_index,
                                uint32_t expected_record_id,
                                uint8_t *payload) {
  if (payload == NULL ||
      mux_dma_fault_record_state() != MUX_DMA_FAULT_STATE_VALID ||
      expected_record_id != 1u ||
      page_index >= MUX_DMA_FAULT_RECORD_PAGES) {
    return false;
  }
  const uint32_t offset = (uint32_t)page_index * MUX_DMA_PAGE_DATA_BYTES;
  uint32_t data_bytes = MUX_DMA_FAULT_RECORD_BYTES - offset;
  if (data_bytes > MUX_DMA_PAGE_DATA_BYTES) {
    data_bytes = MUX_DMA_PAGE_DATA_BYTES;
  }
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = (uint8_t)MUX_DMA_OP_FAULT_PAGE;
  mux_dma_put_u16(payload + 2, page_index);
  mux_dma_put_u16(payload + 4, (uint16_t)MUX_DMA_FAULT_RECORD_PAGES);
  mux_dma_put_u16(payload + 6, (uint16_t)data_bytes);
  mux_dma_put_u32(payload + 8, 1u);
  mux_dma_put_u32(payload + 12, mux_dma_state.reset_id);
  // Serialise the fixed u32LE field table; the record struct itself is
  // never sent.  A VALID record is immutable, so no lock is needed.
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  for (uint32_t i = 0u; i < data_bytes; i++) {
    const uint32_t byte_index = offset + i;
    const uint32_t field =
        mux_dma_state.fault_record_fields[byte_index / 4u];
    data[i] = (uint8_t)(field >> ((byte_index % 4u) * 8u));
  }
  return true;
}

#endif // HMK_MUX_DMA_ENABLED
