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


void mux_dma_evaluate_ext(const mux_dma_observation_t *base_observation,
                          const mux_dma_ext_attempt_t ext_attempts[3],
                          uint32_t period_n,
                          mux_dma_ext_verdict_t *verdict) {
  memset(verdict, 0, sizeof(*verdict));
  if (base_observation == NULL || ext_attempts == NULL) {
    verdict->verdict.fault_reason = MUX_DMA_FAULT_ORDER;
    verdict->verdict.detail_reason = MUX_DMA_DETAIL_UNKNOWN;
    return;
  }
  const uint32_t attempts =
      base_observation->attempt_count < 3u ? base_observation->attempt_count
                                           : 3u;

  // Re-evaluate with the last attempt's adc_after: the ADC remaining
  // at the end of the synchronised observation, not the stale value
  // from before the GPIO reads.
  mux_dma_observation_t base = *base_observation;
  if (attempts > 0u) {
    base.adc_remaining = ext_attempts[attempts - 1u].adc_after;
  }
  mux_dma_evaluate(&base, &verdict->verdict);

  bool adc_changed = false;
  bool timer_wrap = false;
  for (uint32_t i = 0u; i < attempts; i++) {
    const mux_dma_ext_attempt_t *attempt = &ext_attempts[i];
    if (attempt->adc_before != attempt->adc_after) {
      adc_changed = true;
    }
    if (attempt->cnt_after < attempt->cnt_before) {
      timer_wrap = true;
    }
  }
  verdict->adc_changed = adc_changed;
  verdict->timer_wrap_suspected = timer_wrap;
  if (attempts > 0u) {
    verdict->span_valid = true;
    // Unsigned deltas from ISR entry; correct across one cycle wrap.
    verdict->span_cycles = ext_attempts[attempts - 1u].t1_delta -
                           ext_attempts[0].t0_delta;
  }
  const bool span_exceeded = verdict->span_valid && period_n > 0u &&
                             verdict->span_cycles >= period_n;
  if (period_n > 0u && attempts > 0u) {
    for (uint32_t i = 0u; i < attempts; i++) {
      if (ext_attempts[i].t1_delta - ext_attempts[0].t0_delta >=
          period_n) {
        verdict->time_limit_exceeded_count++;
      }
    }
  }

  // Retry reasons: why each attempt was not the accepted one.  The
  // accepted attempt is the first stable phase-ok attempt, matching
  // the legacy loop; timing incoherence still marks it.
  int32_t accepted = -1;
  for (uint32_t i = 0u; i < attempts; i++) {
    const mux_dma_attempt_t *attempt = &base_observation->attempts[i];
    if (attempt->before == attempt->after &&
        mux_dma_phase_ok(base_observation->progressed, attempt->after,
                         attempt->odt, attempt->cnt,
                         base_observation->compare_k)) {
      accepted = (int32_t)i;
      break;
    }
  }
  for (uint32_t i = 0u; i < attempts; i++) {
    const mux_dma_ext_attempt_t *attempt = &ext_attempts[i];
    uint32_t reason = MUX_DMA_RETRY_NONE;
    if (attempt->cnt_after < attempt->cnt_before) {
      reason = MUX_DMA_RETRY_TIMER_WRAP;
    } else if (attempt->adc_before != attempt->adc_after) {
      reason = MUX_DMA_RETRY_ADC_CHANGED;
    } else if (period_n > 0u &&
               attempt->t1_delta - ext_attempts[0].t0_delta >=
                   period_n) {
      reason = MUX_DMA_RETRY_TIME_LIMIT;
    } else if ((int32_t)i != accepted) {
      reason = attempt->gpio_before != attempt->gpio_after
                   ? MUX_DMA_RETRY_GPIO_UNSTABLE
                   : MUX_DMA_RETRY_PHASE_MISMATCH;
    }
    verdict->retry_reasons[i] = reason;
  }

  // Timing incoherence rejects in the new judgement only; the legacy
  // verdict (and publication) is untouched.  Higher-priority legacy
  // faults keep their reason/detail.
  if ((adc_changed || timer_wrap || span_exceeded) &&
      (verdict->verdict.fault_reason == MUX_DMA_FAULT_NONE ||
       verdict->verdict.fault_reason == MUX_DMA_FAULT_REMAINING)) {
    verdict->verdict.fault_reason = MUX_DMA_FAULT_REMAINING;
    verdict->verdict.detail_reason = MUX_DMA_DETAIL_ADC_GPIO_SKEW;
    verdict->verdict.fail_mask |= MUX_DMA_FAIL_ADC_GPIO_SKEW;
    if (timer_wrap) {
      verdict->verdict.fail_mask |= MUX_DMA_FAIL_TIMER_PHASE;
    }
  }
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
// Phase 3-C1.1 first-fault record + C1.2 unit A extension
// ---------------------------------------------------------------------------

uint32_t mux_dma_fault_record_state(void) {
  return __atomic_load_n((uint32_t *)&mux_dma_state.fault_record_state,
                         __ATOMIC_ACQUIRE);
}

void mux_dma_fault_note_secondary(void) {
  (void)__atomic_fetch_add((uint32_t *)&mux_dma_state.secondary_fault_count,
                           1u, __ATOMIC_ACQ_REL);
}

void mux_dma_command_context_snapshot(mux_dma_command_context_t *out) {
  const uint32_t index =
      __atomic_load_n((uint32_t *)&mux_dma_state.cmd_ctx_index,
                      __ATOMIC_ACQUIRE) &
      1u;
  *out = mux_dma_state.cmd_ctx[index];
}

// Single-writer publish: fill the inactive copy from the completed
// one plus the caller's update, then release-store the index.  The
// ISR only ever reads the completed side.
static mux_dma_command_context_t *mux_dma_cmd_ctx_begin_update(void) {
  const uint32_t index =
      __atomic_load_n((uint32_t *)&mux_dma_state.cmd_ctx_index,
                      __ATOMIC_ACQUIRE) &
      1u;
  mux_dma_state.cmd_ctx[index ^ 1u] = mux_dma_state.cmd_ctx[index];
  return &mux_dma_state.cmd_ctx[index ^ 1u];
}

static void mux_dma_cmd_ctx_publish(void) {
  const uint32_t index =
      __atomic_load_n((uint32_t *)&mux_dma_state.cmd_ctx_index,
                      __ATOMIC_ACQUIRE) &
      1u;
  __atomic_thread_fence(__ATOMIC_RELEASE);
  __atomic_store_n((uint32_t *)&mux_dma_state.cmd_ctx_index, index ^ 1u,
                   __ATOMIC_RELEASE);
}

void mux_dma_note_command_begin(uint32_t command_id, uint32_t op,
                                uint32_t page, bool page_valid,
                                uint32_t start_cycle) {
  mux_dma_command_context_t *ctx = mux_dma_cmd_ctx_begin_update();
  ctx->id = command_id;
  ctx->op = op;
  ctx->page = page;
  ctx->page_valid = page_valid;
  ctx->start_cycle = start_cycle;
  ctx->end_valid = false;
  ctx->in_progress = true;
  ctx->seen = true;
  mux_dma_cmd_ctx_publish();
}

void mux_dma_note_command_end(uint32_t end_cycle) {
  mux_dma_command_context_t *ctx = mux_dma_cmd_ctx_begin_update();
  ctx->end_cycle = end_cycle;
  ctx->end_valid = true;
  ctx->in_progress = false;
  mux_dma_cmd_ctx_publish();
}

mux_dma_fault_capture_t *mux_dma_fault_capture_begin(void) {
  uint32_t expected = MUX_DMA_FAULT_STATE_EMPTY;
  if (!__atomic_compare_exchange_n(
          (uint32_t *)&mux_dma_state.fault_record_state, &expected,
          MUX_DMA_FAULT_STATE_WRITING, false, __ATOMIC_ACQ_REL,
          __ATOMIC_ACQUIRE)) {
    // A record already exists (or is being written): count, never wait.
    mux_dma_fault_note_secondary();
    return NULL;
  }
  mux_dma_fault_capture_t *capture = &mux_dma_state.fault_capture;
  memset(capture, 0, sizeof(*capture));
  // Snapshot counters/audit/command context now: deferred packing
  // must not pick up values from after the fault (RESET, fallback or
  // a later command must not rewrite the first fault's context).
  mux_dma_state_t *state = &mux_dma_state;
  capture->reset_id_at_fault = state->reset_id;
  capture->secondary_count_at_capture = state->secondary_fault_count;
  capture->half_count = state->half_count;
  capture->full_count = state->full_count;
  capture->irq_entries = state->irq_entries;
  capture->published_generations = state->published_generations;
  capture->rejected_frames = state->rejected_frames;
  capture->max_isr_cycles = state->max_isr_cycles;
  capture->error_count = state->error_count;
  capture->fallback_count = state->fallback_count;
  capture->gpio_dma_error_count = state->gpio_dma_error_count;
  capture->recovery_count = state->recovery_count;
  capture->audit = state->audit;
  mux_dma_command_context_snapshot(&capture->cmd);
  return capture;
}

void mux_dma_fault_capture_defer(void) {
  __atomic_thread_fence(__ATOMIC_RELEASE);
  __atomic_store_n((bool *)&mux_dma_state.fault_capture_pack_pending, true,
                   __ATOMIC_RELEASE);
}

bool mux_dma_fault_capture_pack_pending(void) {
  return __atomic_load_n((bool *)&mux_dma_state.fault_capture_pack_pending,
                         __ATOMIC_ACQUIRE);
}

static void mux_dma_fault_field_set(uint32_t *fields, uint32_t mask_base,
                                    uint32_t index, uint32_t value) {
  fields[index] = value;
  fields[mask_base + index / 32u] |= 1u << (index % 32u);
}

static bool mux_dma_fault_field_valid(const uint32_t *fields,
                                      uint32_t mask_base, uint32_t index) {
  return (fields[mask_base + index / 32u] & (1u << (index % 32u))) != 0u;
}

static void mux_dma_fault_field_set_if_unset(uint32_t *fields,
                                             uint32_t mask_base,
                                             uint32_t index, uint32_t value) {
  if (!mux_dma_fault_field_valid(fields, mask_base, index)) {
    mux_dma_fault_field_set(fields, mask_base, index, value);
  }
}

static void mux_dma_fault_field_set_if_unset_nonzero(uint32_t *fields,
                                                     uint32_t mask_base,
                                                     uint32_t index,
                                                     uint32_t value) {
  if (value != 0u) {
    mux_dma_fault_field_set_if_unset(fields, mask_base, index, value);
  }
}

#define MUX_DMA_FF_SET(index, value)                                           \
  mux_dma_fault_field_set(fields, MUX_DMA_FF_VALID_MASK_0, (index), (value))
#define MUX_DMA_FE_SET(index, value)                                           \
  mux_dma_fault_field_set(ext, MUX_DMA_FE_VALID_MASK_0, (index), (value))

// Pack both tables from the raw capture and publish VALID last.
// Runs outside the ISR only; a no-op unless a capture is WRITING.
void mux_dma_fault_capture_pack(void) {
  if (mux_dma_fault_record_state() != MUX_DMA_FAULT_STATE_WRITING) {
    return;
  }
  __atomic_store_n((bool *)&mux_dma_state.fault_capture_pack_pending, false,
                   __ATOMIC_RELEASE);
  const mux_dma_fault_capture_t *capture = &mux_dma_state.fault_capture;
  uint32_t *fields = mux_dma_state.fault_record_fields;
  uint32_t *ext = mux_dma_state.fault_ext_fields;
  memset(fields, 0, sizeof(mux_dma_state.fault_record_fields));
  memset(ext, 0, sizeof(mux_dma_state.fault_ext_fields));
  const uint32_t valid = capture->valid_flags;

  // --- v1 common context (semantics unchanged from C1.1) ---
  MUX_DMA_FF_SET(MUX_DMA_FF_SOURCE, capture->source);
  MUX_DMA_FF_SET(MUX_DMA_FF_STAGE, capture->stage);
  MUX_DMA_FF_SET(MUX_DMA_FF_FAULT_REASON, capture->fault_reason);
  MUX_DMA_FF_SET(MUX_DMA_FF_DETAIL_REASON, capture->detail_reason);
  MUX_DMA_FF_SET(MUX_DMA_FF_FAIL_MASK, capture->fail_mask);
  MUX_DMA_FF_SET(MUX_DMA_FF_UPTIME_MS, capture->uptime_ms);
  if ((valid & MUX_DMA_CAPTURE_VALID_ENTRY) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_ISR_ENTRY_CYCLE, capture->entry_cycle);
  }
  MUX_DMA_FF_SET(MUX_DMA_FF_DETECT_CYCLE, capture->detect_cycle);
  if ((valid & MUX_DMA_CAPTURE_VALID_PREV_GOOD) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_PREV_GOOD_ENTRY_CYCLE,
                   capture->prev_good_entry_cycle);
    if ((valid & MUX_DMA_CAPTURE_VALID_ENTRY) != 0u) {
      // Unsigned subtraction: correct across one 32-bit cycle wrap.
      MUX_DMA_FF_SET(MUX_DMA_FF_ENTRY_DELTA_CYCLES,
                     capture->entry_cycle -
                         capture->prev_good_entry_cycle);
    }
    MUX_DMA_FF_SET(MUX_DMA_FF_PREV_GOOD_ISR_CYCLES,
                   capture->prev_good_isr_cycles);
    MUX_DMA_FF_SET(MUX_DMA_FF_PREV_GOOD_FLAGS, capture->prev_good_flags);
    MUX_DMA_FF_SET(MUX_DMA_FF_PREV_GOOD_ADC_REMAINING,
                   capture->prev_good_adc_remaining);
    MUX_DMA_FF_SET(MUX_DMA_FF_PREV_GOOD_GPIO_REMAINING,
                   capture->prev_good_gpio_remaining);
    MUX_DMA_FF_SET(MUX_DMA_FF_PREV_GOOD_ODT, capture->prev_good_odt);
    MUX_DMA_FF_SET(MUX_DMA_FF_PREV_GOOD_TIMER_COUNT,
                   capture->prev_good_timer_count);
    MUX_DMA_FF_SET(MUX_DMA_FF_PREV_GOOD_PUBLISHED,
                   capture->prev_good_published);
  }
  MUX_DMA_FF_SET(MUX_DMA_FF_ADC_START_PATH_AT_FAULT,
                 capture->adc_start_path);
  MUX_DMA_FF_SET(MUX_DMA_FF_START_SERIAL, capture->start_serial);
  MUX_DMA_FF_SET(MUX_DMA_FF_DELAY_RECONFIG_COUNT,
                 capture->delay_reconfig_count);
  MUX_DMA_FF_SET(MUX_DMA_FF_INITIAL_HT_HELD_COUNT,
                 capture->initial_ht_held_count);
  MUX_DMA_FF_SET(MUX_DMA_FF_DELAY_RECONFIG_PENDING,
                 capture->delay_reconfig_pending);
  MUX_DMA_FF_SET(MUX_DMA_FF_FAULT_PENDING_AT_DETECT,
                 capture->fault_pending_at_detect);
  MUX_DMA_FF_SET(MUX_DMA_FF_ADC_INITIALIZED_AT_FAULT,
                 capture->adc_initialized);
  MUX_DMA_FF_SET(MUX_DMA_FF_MUX_ACTIVE_AT_FAULT, capture->mux_active);
  if ((valid & MUX_DMA_CAPTURE_VALID_FIRST_HT_PENDING) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_FIRST_HT_PENDING, capture->first_ht_pending);
  }
  MUX_DMA_FF_SET(MUX_DMA_FF_FULL_SCAN_GENERATION,
                 capture->full_scan_generation);
  MUX_DMA_FF_SET(MUX_DMA_FF_REQUESTED_DELAY_US,
                 capture->requested_delay_us);
  MUX_DMA_FF_SET(MUX_DMA_FF_CCTRL_AT_FAULT, capture->cctrl);

  // --- v1 observation groups ---
  if ((valid & MUX_DMA_CAPTURE_VALID_EXPECT) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_EXPECT_HALF, capture->expect_half);
    MUX_DMA_FF_SET(MUX_DMA_FF_EXPECTED_BOUNDARY,
                   capture->expected_boundary);
  }
  if ((valid & MUX_DMA_CAPTURE_VALID_DMA1_FLAGS) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_DMA1_FLAGS, capture->dma1_flags);
  }
  if ((valid & MUX_DMA_CAPTURE_VALID_ADC_REMAINING) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_ADC_DMA_REMAINING, capture->adc_remaining);
  }
  if ((valid & MUX_DMA_CAPTURE_VALID_DMA2_FLAGS) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_DMA2_FLAGS, capture->dma2_flags);
  }
  if ((valid & MUX_DMA_CAPTURE_VALID_ATTEMPTS) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_GPIO_ATTEMPT_COUNT, capture->attempt_count);
    const uint32_t attempts =
        capture->attempt_count < 3u ? capture->attempt_count : 3u;
    for (uint32_t i = 0u; i < attempts; i++) {
      const uint32_t base = MUX_DMA_FF_ATTEMPT0_BEFORE + i * 4u;
      MUX_DMA_FF_SET(base + 0u, capture->attempts[i].before);
      MUX_DMA_FF_SET(base + 1u, capture->attempts[i].after);
      MUX_DMA_FF_SET(base + 2u, capture->attempts[i].odt);
      MUX_DMA_FF_SET(base + 3u, capture->attempts[i].cnt);
    }
  }
  if ((valid & MUX_DMA_CAPTURE_VALID_GPIO_RAW) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_GPIO_REMAINING_RAW,
                   capture->gpio_remaining_raw);
  }
  if ((valid & MUX_DMA_CAPTURE_VALID_ODT_FINAL) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_ODT_FINAL, capture->odt_final);
  }
  if ((valid & MUX_DMA_CAPTURE_VALID_CNT_FINAL) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_TIMER_COUNT_FINAL,
                   capture->timer_count_final);
  }
  if ((valid & MUX_DMA_CAPTURE_VALID_GPIO_NORMALIZED) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_GPIO_REMAINING_NORMALIZED,
                   capture->gpio_remaining_normalized);
  }
  if ((valid & MUX_DMA_CAPTURE_VALID_PERIOD) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_TMR_PERIOD_N, capture->period_n);
    MUX_DMA_FF_SET(MUX_DMA_FF_TMR_COMPARE_K, capture->compare_k);
  }
  if ((valid & MUX_DMA_CAPTURE_VALID_POST_COPY_FLAGS) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_POST_COPY_FLAGS, capture->post_copy_flags);
  }
  if ((valid & (MUX_DMA_CAPTURE_VALID_AT_DETECT |
                MUX_DMA_CAPTURE_VALID_ADC_AT_DETECT)) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_ADC_REMAINING_AT_DETECT,
                   capture->adc_remaining_at_detect);
  }
  if ((valid & (MUX_DMA_CAPTURE_VALID_AT_DETECT |
                MUX_DMA_CAPTURE_VALID_ODT_CNT_AT_DETECT)) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_ODT_AT_DETECT, capture->odt_at_detect);
    MUX_DMA_FF_SET(MUX_DMA_FF_TMR_COUNTER_AT_DETECT,
                   capture->tmr_counter_at_detect);
  }
  if ((valid & MUX_DMA_CAPTURE_VALID_DMA2_AT_DETECT) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_DMA2_REMAINING_AT_DETECT,
                   capture->dma2_remaining_at_detect);
  }
  if ((valid & MUX_DMA_CAPTURE_VALID_TIMEOUT) != 0u) {
    MUX_DMA_FF_SET(MUX_DMA_FF_STALL_THRESHOLD_MS,
                   capture->stall_threshold_ms);
    MUX_DMA_FF_SET(MUX_DMA_FF_GENERATION_AGE_MS,
                   capture->generation_age_ms);
  }

  // --- v1 identity / snapshot stamps (C1.1 publish semantics) ---
  const mux_dma_audit_t *audit = &capture->audit;
  MUX_DMA_FF_SET(MUX_DMA_FF_VERSION, MUX_DMA_FAULT_RECORD_VERSION);
  MUX_DMA_FF_SET(MUX_DMA_FF_BYTE_LENGTH, MUX_DMA_FAULT_RECORD_BYTES);
  // Only the first fault is kept, so the record id is fixed at 1.
  MUX_DMA_FF_SET(MUX_DMA_FF_RECORD_ID, 1u);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_RESET_ID_AT_FAULT,
                                   capture->reset_id_at_fault);
  MUX_DMA_FF_SET(MUX_DMA_FF_SECONDARY_COUNT_AT_CAPTURE,
                 capture->secondary_count_at_capture);
  MUX_DMA_FF_SET(MUX_DMA_FF_MODE, MUX_DMA_MODE);
  mux_dma_fault_field_set_if_unset_nonzero(fields, MUX_DMA_FF_VALID_MASK_0,
                                           MUX_DMA_FF_HCLK_HZ,
                                           audit->hclk_hz);
  mux_dma_fault_field_set_if_unset_nonzero(fields, MUX_DMA_FF_VALID_MASK_0,
                                           MUX_DMA_FF_TMR2_HZ,
                                           audit->tmr2_hz);
  mux_dma_fault_field_set_if_unset_nonzero(fields, MUX_DMA_FF_VALID_MASK_0,
                                           MUX_DMA_FF_ADC_HZ, audit->adc_hz);
  mux_dma_fault_field_set_if_unset_nonzero(fields, MUX_DMA_FF_VALID_MASK_0,
                                           MUX_DMA_FF_PCLK2_HZ,
                                           audit->pclk2_hz);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_ADC_DIV_FIELD,
                                   audit->adc_div_field);
  mux_dma_fault_field_set_if_unset_nonzero(
      fields, MUX_DMA_FF_VALID_MASK_0, MUX_DMA_FF_REQUESTED_DELAY_US,
      audit->requested_delay_us);
  mux_dma_fault_field_set_if_unset_nonzero(fields, MUX_DMA_FF_VALID_MASK_0,
                                           MUX_DMA_FF_TMR_PERIOD_N,
                                           audit->tmr_period_n);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_TMR_COMPARE_K,
                                   audit->tmr_compare_k);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_HALF_COUNT,
                                   capture->half_count);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_FULL_COUNT,
                                   capture->full_count);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_IRQ_ENTRIES,
                                   capture->irq_entries);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_PUBLISHED_GENERATIONS,
                                   capture->published_generations);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_REJECTED_FRAMES,
                                   capture->rejected_frames);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_MAX_ISR_CYCLES_AT_FAULT,
                                   capture->max_isr_cycles);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_ERROR_COUNT_AT_FAULT,
                                   capture->error_count);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_FALLBACK_COUNT_AT_FAULT,
                                   capture->fallback_count);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_GPIO_DMA_ERROR_COUNT_AT_FAULT,
                                   capture->gpio_dma_error_count);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_RECOVERY_COUNT_AT_FAULT,
                                   capture->recovery_count);
  if (capture->cmd.seen) {
    mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                     MUX_DMA_FF_CMD_LAST_ID,
                                     capture->cmd.id);
    mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                     MUX_DMA_FF_CMD_LAST_OP,
                                     capture->cmd.op);
    if (capture->cmd.page_valid) {
      mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                       MUX_DMA_FF_CMD_LAST_PAGE,
                                       capture->cmd.page);
    }
    mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                     MUX_DMA_FF_CMD_LAST_START_CYCLE,
                                     capture->cmd.start_cycle);
    if (capture->cmd.end_valid && !capture->cmd.in_progress) {
      mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                       MUX_DMA_FF_CMD_LAST_END_CYCLE,
                                       capture->cmd.end_cycle);
    }
    mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                     MUX_DMA_FF_CMD_IN_PROGRESS,
                                     capture->cmd.in_progress ? 1u : 0u);
  }
  if (capture->cmd.commit_count != 0u) {
    mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                     MUX_DMA_FF_CMD_LAST_COMMIT_ID,
                                     capture->cmd.commit_id);
  }
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_COMMIT_COUNT_AT_FAULT,
                                   capture->cmd.commit_count);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_SEQ_LEN, audit->seq_len);
  mux_dma_fault_field_set_if_unset(fields, MUX_DMA_FF_VALID_MASK_0,
                                   MUX_DMA_FF_SAMPLE_TIME_CODE,
                                   audit->sample_time_code);
  MUX_DMA_FF_SET(MUX_DMA_FF_RESERVED1, 0u);
  MUX_DMA_FF_SET(MUX_DMA_FF_RESERVED0, 0u);
  // The masks describe themselves as observed.
  MUX_DMA_FF_SET(MUX_DMA_FF_VALID_MASK_0, fields[MUX_DMA_FF_VALID_MASK_0]);
  MUX_DMA_FF_SET(MUX_DMA_FF_VALID_MASK_1, fields[MUX_DMA_FF_VALID_MASK_1]);
  MUX_DMA_FF_SET(MUX_DMA_FF_VALID_MASK_2, fields[MUX_DMA_FF_VALID_MASK_2]);

  // --- extension table (same reservation, determined before VALID) ---
  MUX_DMA_FE_SET(MUX_DMA_FE_VERSION, MUX_DMA_FAULT_EXT_VERSION);
  MUX_DMA_FE_SET(MUX_DMA_FE_BYTE_LENGTH, MUX_DMA_FAULT_EXT_BYTES);
  MUX_DMA_FE_SET(MUX_DMA_FE_RECORD_ID, 1u);
  if ((valid & MUX_DMA_CAPTURE_VALID_ENTRY) != 0u) {
    MUX_DMA_FE_SET(MUX_DMA_FE_MATCH_ISR_ENTRY_CYCLE, capture->entry_cycle);
  }
  MUX_DMA_FE_SET(MUX_DMA_FE_MATCH_DETECT_CYCLE, capture->detect_cycle);
  MUX_DMA_FE_SET(MUX_DMA_FE_MATCH_START_SERIAL, capture->start_serial);
  MUX_DMA_FE_SET(MUX_DMA_FE_MATCH_UPTIME_MS, capture->uptime_ms);
  if ((valid & MUX_DMA_CAPTURE_VALID_EXT_ATTEMPTS) != 0u) {
    MUX_DMA_FE_SET(MUX_DMA_FE_ENTRY_TO_FIRST_GPIO_CYCLES,
                   capture->entry_to_first_gpio_cycles);
    const uint32_t attempts =
        capture->attempt_count < 3u ? capture->attempt_count : 3u;
    for (uint32_t i = 0u; i < attempts; i++) {
      const mux_dma_ext_attempt_t *attempt = &capture->ext_attempts[i];
      const uint32_t base = MUX_DMA_FE_ATTEMPT0_T0_DELTA + i * 11u;
      MUX_DMA_FE_SET(base + 0u, attempt->t0_delta);
      MUX_DMA_FE_SET(base + 1u, attempt->t1_delta);
      MUX_DMA_FE_SET(base + 2u, attempt->adc_before);
      MUX_DMA_FE_SET(base + 3u, attempt->adc_after);
      MUX_DMA_FE_SET(base + 4u, attempt->cnt_before);
      MUX_DMA_FE_SET(base + 5u, attempt->cnt_after);
      MUX_DMA_FE_SET(base + 6u, attempt->gpio_before);
      MUX_DMA_FE_SET(base + 7u, attempt->gpio_after);
      MUX_DMA_FE_SET(base + 8u, attempt->odt);
      MUX_DMA_FE_SET(base + 9u, attempt->flags_before);
      MUX_DMA_FE_SET(base + 10u, attempt->flags_after);
    }
  }
  if ((valid & MUX_DMA_CAPTURE_VALID_NEW_VERDICT) != 0u) {
    const mux_dma_ext_verdict_t *nv = &capture->new_verdict;
    const uint32_t attempts =
        capture->attempt_count < 3u ? capture->attempt_count : 3u;
    for (uint32_t i = 0u; i < attempts; i++) {
      MUX_DMA_FE_SET(MUX_DMA_FE_RETRY_REASON0 + i, nv->retry_reasons[i]);
    }
    MUX_DMA_FE_SET(MUX_DMA_FE_TIME_LIMIT_EXCEEDED_COUNT,
                   nv->time_limit_exceeded_count);
    if (nv->span_valid) {
      MUX_DMA_FE_SET(MUX_DMA_FE_OBSERVATION_SPAN_CYCLES, nv->span_cycles);
    }
    MUX_DMA_FE_SET(MUX_DMA_FE_TIMER_WRAP_SUSPECTED,
                   nv->timer_wrap_suspected ? 1u : 0u);
    MUX_DMA_FE_SET(MUX_DMA_FE_ADC_CHANGED_DURING_ATTEMPTS,
                   nv->adc_changed ? 1u : 0u);
    MUX_DMA_FE_SET(MUX_DMA_FE_NEW_FAULT_REASON, nv->verdict.fault_reason);
    MUX_DMA_FE_SET(MUX_DMA_FE_NEW_DETAIL_REASON, nv->verdict.detail_reason);
    MUX_DMA_FE_SET(MUX_DMA_FE_NEW_FAIL_MASK, nv->verdict.fail_mask);
    MUX_DMA_FE_SET(MUX_DMA_FE_NEW_GPIO_NORMALIZED,
                   nv->verdict.gpio_normalized);
  }
  MUX_DMA_FE_SET(MUX_DMA_FE_OLD_FAULT_REASON, capture->fault_reason);
  MUX_DMA_FE_SET(MUX_DMA_FE_OLD_DETAIL_REASON, capture->detail_reason);
  MUX_DMA_FE_SET(MUX_DMA_FE_OLD_FAIL_MASK, capture->fail_mask);
  if ((valid & MUX_DMA_CAPTURE_VALID_PREV_GOOD) != 0u) {
    MUX_DMA_FE_SET(MUX_DMA_FE_PREV_GOOD_T0_CYCLE,
                   capture->prev_good_t0_cycle);
    MUX_DMA_FE_SET(MUX_DMA_FE_PREV_GOOD_ADC_AFTER,
                   capture->prev_good_adc_after);
    MUX_DMA_FE_SET(MUX_DMA_FE_PREV_GOOD_GPIO_AFTER,
                   capture->prev_good_gpio_after);
    MUX_DMA_FE_SET(MUX_DMA_FE_PREV_GOOD_CNT_AFTER,
                   capture->prev_good_cnt_after);
    MUX_DMA_FE_SET(MUX_DMA_FE_PREV_GOOD_START_SERIAL,
                   capture->prev_good_start_serial);
  }
  // adc_overrun is deliberately never set: no such flag exists in
  // the AT32 ADC status register, so it reads as null (unobserved).
  if ((valid & MUX_DMA_CAPTURE_VALID_HW_JUDGEMENT) != 0u) {
    MUX_DMA_FE_SET(MUX_DMA_FE_ADC_STS_AT_JUDGEMENT,
                   capture->adc_sts_at_judgement);
    MUX_DMA_FE_SET(MUX_DMA_FE_DMA1_STS_ENTRY, capture->dma1_sts_entry);
    MUX_DMA_FE_SET(MUX_DMA_FE_DMA1_STS_AT_JUDGEMENT,
                   capture->dma1_sts_at_judgement);
    MUX_DMA_FE_SET(MUX_DMA_FE_DMA2_STS_ENTRY, capture->dma2_sts_entry);
    MUX_DMA_FE_SET(MUX_DMA_FE_DMA2_STS_AT_JUDGEMENT,
                   capture->dma2_sts_at_judgement);
    MUX_DMA_FE_SET(MUX_DMA_FE_TMR_IDEN_AT_JUDGEMENT,
                   capture->tmr_iden_at_judgement);
    MUX_DMA_FE_SET(MUX_DMA_FE_TMR_ISTS_AT_JUDGEMENT,
                   capture->tmr_ists_at_judgement);
    MUX_DMA_FE_SET(MUX_DMA_FE_TMR_CTRL1_AT_JUDGEMENT,
                   capture->tmr_ctrl1_at_judgement);
    MUX_DMA_FE_SET(MUX_DMA_FE_ADC_CTRL2_AT_JUDGEMENT,
                   capture->adc_ctrl2_at_judgement);
    MUX_DMA_FE_SET(MUX_DMA_FE_TMR_DMA_REQUEST_ENABLED,
                   capture->tmr_dma_request_enabled);
    MUX_DMA_FE_SET(MUX_DMA_FE_ADC_TRIGGER_ENABLED,
                   capture->adc_trigger_enabled);
  }
  MUX_DMA_FE_SET(MUX_DMA_FE_INITIAL_HT_STATE, capture->initial_ht_state);
  MUX_DMA_FE_SET(MUX_DMA_FE_RECONFIG_SOURCE, capture->reconfig_source);
  MUX_DMA_FE_SET(MUX_DMA_FE_RECONFIG_REQUESTED_DELAY_US,
                 capture->reconfig_requested_delay_us);
  MUX_DMA_FE_SET(MUX_DMA_FE_RECONFIG_OLD_PERIOD_N,
                 capture->reconfig_old_period_n);
  MUX_DMA_FE_SET(MUX_DMA_FE_RECONFIG_OLD_COMPARE_K,
                 capture->reconfig_old_compare_k);
  MUX_DMA_FE_SET(MUX_DMA_FE_RECONFIG_NEW_PERIOD_N,
                 capture->reconfig_new_period_n);
  MUX_DMA_FE_SET(MUX_DMA_FE_RECONFIG_NEW_COMPARE_K,
                 capture->reconfig_new_compare_k);
  if ((valid & MUX_DMA_CAPTURE_VALID_PUBLISHED_SINCE_RESTART) != 0u) {
    MUX_DMA_FE_SET(MUX_DMA_FE_PUBLISHED_SINCE_RESTART,
                   capture->published_since_restart);
  }
  MUX_DMA_FE_SET(MUX_DMA_FE_DELAY_RECONFIG_IN_PROGRESS,
                 capture->delay_reconfig_in_progress);
  MUX_DMA_FE_SET(MUX_DMA_FE_VALID_MASK_0, ext[MUX_DMA_FE_VALID_MASK_0]);
  MUX_DMA_FE_SET(MUX_DMA_FE_VALID_MASK_1, ext[MUX_DMA_FE_VALID_MASK_1]);
  MUX_DMA_FE_SET(MUX_DMA_FE_VALID_MASK_2, ext[MUX_DMA_FE_VALID_MASK_2]);

  // Both tables are complete; publish VALID last, exactly once.
  __atomic_thread_fence(__ATOMIC_RELEASE);
  __atomic_store_n((uint32_t *)&mux_dma_state.fault_record_state,
                   MUX_DMA_FAULT_STATE_VALID, __ATOMIC_RELEASE);
}

#undef MUX_DMA_FF_SET
#undef MUX_DMA_FE_SET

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
  {
    mux_dma_command_context_t *ctx = mux_dma_cmd_ctx_begin_update();
    ctx->commit_id = state->snapshot_id;
    ctx->commit_count++;
    mux_dma_cmd_ctx_publish();
  }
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


bool mux_dma_command_fault_ext_info(uint8_t *payload) {
  if (payload == NULL) {
    return false;
  }
  const uint32_t record_state = mux_dma_fault_record_state();
  const uint32_t record_id =
      record_state == MUX_DMA_FAULT_STATE_EMPTY ? 0u : 1u;
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = (uint8_t)MUX_DMA_OP_FAULT_EXT_INFO;
  mux_dma_put_u16(payload + 2, 0u);
  mux_dma_put_u16(payload + 4,
                  record_state == MUX_DMA_FAULT_STATE_VALID
                      ? (uint16_t)MUX_DMA_FAULT_EXT_PAGES
                      : (uint16_t)0u);
  mux_dma_put_u16(payload + 6, (uint16_t)MUX_DMA_FAULT_EXT_INFO_BYTES);
  mux_dma_put_u32(payload + 8, record_id);
  mux_dma_put_u32(payload + 12, mux_dma_state.reset_id);
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  mux_dma_put_u32(data + 0, record_state);
  mux_dma_put_u32(data + 4, MUX_DMA_FAULT_EXT_VERSION);
  mux_dma_put_u32(data + 8, MUX_DMA_FAULT_EXT_BYTES);
  mux_dma_put_u32(data + 12, record_id);
  mux_dma_put_u32(data + 16, MUX_DMA_FAULT_EXT_PAGES);
  mux_dma_put_u32(data + 20, mux_dma_state.secondary_fault_count);
  mux_dma_put_u32(data + 24, mux_dma_state.reset_id);
  // Match fields, valid only once the record pair is VALID.
  const bool valid_record = record_state == MUX_DMA_FAULT_STATE_VALID;
  mux_dma_put_u32(data + 28,
                  valid_record ? mux_dma_state.fault_ext_fields
                                     [MUX_DMA_FE_MATCH_DETECT_CYCLE]
                               : 0u);
  mux_dma_put_u32(data + 32,
                  valid_record ? mux_dma_state.fault_ext_fields
                                     [MUX_DMA_FE_MATCH_START_SERIAL]
                               : 0u);
  mux_dma_put_u32(data + 36,
                  valid_record ? mux_dma_state.fault_ext_fields
                                     [MUX_DMA_FE_MATCH_ISR_ENTRY_CYCLE]
                               : 0u);
  return true;
}

bool mux_dma_command_fault_ext_page(uint16_t page_index,
                                    uint32_t expected_record_id,
                                    uint8_t *payload) {
  if (payload == NULL ||
      mux_dma_fault_record_state() != MUX_DMA_FAULT_STATE_VALID ||
      expected_record_id != 1u || page_index >= MUX_DMA_FAULT_EXT_PAGES) {
    return false;
  }
  const uint32_t offset = (uint32_t)page_index * MUX_DMA_PAGE_DATA_BYTES;
  uint32_t data_bytes = MUX_DMA_FAULT_EXT_BYTES - offset;
  if (data_bytes > MUX_DMA_PAGE_DATA_BYTES) {
    data_bytes = MUX_DMA_PAGE_DATA_BYTES;
  }
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = (uint8_t)MUX_DMA_OP_FAULT_EXT_PAGE;
  mux_dma_put_u16(payload + 2, page_index);
  mux_dma_put_u16(payload + 4, (uint16_t)MUX_DMA_FAULT_EXT_PAGES);
  mux_dma_put_u16(payload + 6, (uint16_t)data_bytes);
  mux_dma_put_u32(payload + 8, 1u);
  mux_dma_put_u32(payload + 12, mux_dma_state.reset_id);
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  for (uint32_t i = 0u; i < data_bytes; i++) {
    const uint32_t byte_index = offset + i;
    const uint32_t field =
        mux_dma_state.fault_ext_fields[byte_index / 4u];
    data[i] = (uint8_t)(field >> ((byte_index % 4u) * 8u));
  }
  return true;
}

#endif // HMK_MUX_DMA_ENABLED
