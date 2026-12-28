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
#include "mux_diag1.h"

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

  // Unit B diagnostic fix: an incoherent attempt (ADC moved, CNT went
  // backwards, GPIO unstable, observation reaching one period) is
  // discarded on its own; a later coherent attempt inside the same
  // completion and time frame is evaluated instead of carrying the
  // first attempt's incoherence over the whole interrupt.  Whole-
  // interrupt faults (DMA error, HT/TC both/missing/order, post-copy)
  // still apply through the base observation.  With no coherent
  // phase-ok attempt, fall back to the last attempt's adc_after.
  mux_dma_observation_t base = *base_observation;
  if (attempts > 0u) {
    base.adc_remaining = ext_attempts[attempts - 1u].adc_after;
  }
  mux_dma_evaluate(&base, &verdict->verdict);
  int32_t coherent_accepted = -1;
  for (uint32_t i = 0u; i < attempts; i++) {
    const mux_dma_ext_attempt_t *attempt = &ext_attempts[i];
    const mux_dma_attempt_t *gpio_attempt = &base_observation->attempts[i];
    if (attempt->adc_before != attempt->adc_after ||
        attempt->cnt_after < attempt->cnt_before ||
        attempt->gpio_before != attempt->gpio_after ||
        (period_n > 0u &&
         attempt->t1_delta - ext_attempts[0].t0_delta >= period_n) ||
        !mux_dma_phase_ok(base_observation->progressed,
                          gpio_attempt->after, gpio_attempt->odt,
                          gpio_attempt->cnt,
                          base_observation->compare_k)) {
      continue;
    }
    // Static scratch: this runs in the DMA1 ISR fault path only
    // (same priority, no re-entry); keep the ISR stack bounded.
    static mux_dma_observation_t single;
    single = *base_observation;
    single.adc_remaining = attempt->adc_after;
    single.attempt_count = 1u;
    single.attempts[0] = *gpio_attempt;
    mux_dma_verdict_t single_verdict;
    mux_dma_evaluate(&single, &single_verdict);
    if (coherent_accepted < 0) {
      coherent_accepted = (int32_t)i;
      verdict->verdict = single_verdict;
    }
    if (single_verdict.fault_reason == MUX_DMA_FAULT_NONE) {
      coherent_accepted = (int32_t)i;
      verdict->verdict = single_verdict;
      break;
    }
  }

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
  // accepted attempt is the coherent phase-ok attempt selected above
  // (an earlier incoherent attempt keeps its own retry reason).
  const int32_t accepted = coherent_accepted;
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

  // Timing incoherence rejects in the new judgement only when no
  // coherent attempt recovered; the legacy verdict (and publication)
  // is untouched.  Higher-priority legacy faults keep their reason.
  if (coherent_accepted < 0 &&
      (adc_changed || timer_wrap || span_exceeded) &&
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

// ---------------------------------------------------------------------------
// Phase 3-C1.2 unit B: per-attempt phase judgement
// ---------------------------------------------------------------------------

bool mux_dma_phase_config_init(mux_dma_phase_config_t *config,
                               uint32_t period_n, uint32_t compare_k,
                               uint32_t adc_hz, uint32_t hclk_hz,
                               uint32_t tmr2_hz, uint32_t sample_time_code,
                               uint32_t lanes, uint32_t steps) {
  if (config == NULL) {
    return false;
  }
  memset(config, 0, sizeof(*config));
  config->period_n = period_n;
  config->compare_k = compare_k;
  config->adc_hz = adc_hz;
  config->hclk_hz = hclk_hz;
  config->tmr2_hz = tmr2_hz;
  config->sample_time_code = sample_time_code;
  config->proven_config =
      lanes == MUX_DMA_LANES && steps == MUX_DMA_STEPS &&
      period_n == MUX_DMA_PHASE_PROVEN_PERIOD_N &&
      compare_k == MUX_DMA_PHASE_PROVEN_COMPARE_K &&
      adc_hz == MUX_DMA_PHASE_PROVEN_ADC_HZ;
  // B1.1: STEP0_COMPLETE additionally pins both timer/CPU
  // frequencies and the ADC sample-time code; any mismatch excludes
  // the new candidate without changing one-step eligibility.
  config->step0_proven_config =
      config->proven_config &&
      hclk_hz == MUX_DMA_PHASE_PROVEN_HCLK_HZ &&
      tmr2_hz == MUX_DMA_PHASE_PROVEN_TMR2_HZ &&
      sample_time_code == MUX_DMA_PHASE_PROVEN_SAMPLE_TIME_CODE;
  config->step0_earliest_cnt = config->step0_proven_config
                                   ? MUX_DMA_PHASE_STEP0_EARLIEST_CNT
                                   : UINT32_MAX;
  if (period_n == 0u || compare_k == 0u || compare_k >= period_n ||
      period_n > 0xFFFFu || adc_hz == 0u || hclk_hz == 0u ||
      tmr2_hz == 0u) {
    return false;
  }
  // Keep the clock ratio bounded so every product below stays far
  // inside 64 bits; the proven configuration is 216/216 MHz.
  if (hclk_hz > tmr2_hz * 16u || tmr2_hz > hclk_hz * 16u) {
    return false;
  }
  // One step in cycles: delta * tmr2_hz < period_n * hclk_hz, i.e.
  // delta <= (period_n * hclk_hz - 1) / tmr2_hz (precomputed bound).
  const uint64_t step_cycles =
      ((uint64_t)period_n * hclk_hz - 1u) / tmr2_hz;
  const uint64_t frame_cycles =
      ((uint64_t)MUX_DMA_STEPS * period_n * hclk_hz) / tmr2_hz;
  const uint64_t max_interval_cycles =
      ((uint64_t)32u * period_n * hclk_hz + tmr2_hz - 1u) / tmr2_hz;
  if (step_cycles > 0xFFFFFFF0ull || frame_cycles > 0xFFFFFFF0ull ||
      max_interval_cycles > 0xFFFFFFF0ull) {
    return false;
  }
  config->one_step_max_cycles = (uint32_t)step_cycles;
  config->frame_cycles = (uint32_t)frame_cycles;
  config->max_interval_cycles = (uint32_t)max_interval_cycles;
  config->valid = true;
  return true;
}

static bool mux_dma_phase_flags_global(uint32_t flags_after) {
  // A new DMA1 completion, either DMA error, or a second DMA2 HDT
  // during observation rejects the whole interrupt.  DMA2 FDT residue
  // alone is neither an error nor progress evidence.
  return (flags_after & (MUX_DMA_EXT_FLAG_DMA1_HT |
                         MUX_DMA_EXT_FLAG_DMA1_TC |
                         MUX_DMA_EXT_FLAG_DMA1_DTERR |
                         MUX_DMA_EXT_FLAG_DMA2_HT |
                         MUX_DMA_EXT_FLAG_DMA2_DTERR)) != 0u;
}

void mux_dma_phase_classify_attempt(
    const mux_dma_phase_config_t *config, uint32_t boundary,
    uint32_t first_t0_cycle, const mux_dma_phase_attempt_t *attempt,
    mux_dma_phase_attempt_result_t *result) {
  // B1.3: fieldwise init (no memset call on the ISR path).
  result->classification = MUX_DMA_PHASE_CLASS_INVALID;
  result->position = 0;
  result->reject_reason = MUX_DMA_PHASE_REJECT_NONE;
  result->coherent = false;
  result->phase_candidate = false;
  result->global_reject = false;
  result->retryable = false;
  result->boundary_crossed = false;
  if (config == NULL || !config->valid || attempt == NULL) {
    result->reject_reason = MUX_DMA_PHASE_REJECT_CONFIG;
    result->global_reject = true;
    return;
  }
  if (mux_dma_phase_flags_global(attempt->flags_after)) {
    result->global_reject = true;
    result->reject_reason =
        (attempt->flags_after & MUX_DMA_EXT_FLAG_DMA1_DTERR) != 0u
            ? MUX_DMA_PHASE_REJECT_DMA1_ERROR
            : ((attempt->flags_after & MUX_DMA_EXT_FLAG_DMA2_DTERR) != 0u
                   ? MUX_DMA_PHASE_REJECT_DMA2_ERROR
                   : MUX_DMA_PHASE_REJECT_NEW_COMPLETION);
    return;
  }
  // Total time first t0 -> this t1 must stay below one step
  // (unsigned difference: correct across one 32-bit cycle wrap).
  if (attempt->t1_cycle - first_t0_cycle > config->one_step_max_cycles) {
    result->reject_reason = MUX_DMA_PHASE_REJECT_TIME_LIMIT;
    return;
  }
  if (attempt->adc_before != attempt->adc_after) {
    result->reject_reason = MUX_DMA_PHASE_REJECT_ADC_UNSTABLE;
    // Retryable only while the remaining count moves monotonically
    // forward (decreasing) inside the same completed half; an
    // increase is an order anomaly and is rejected at once.
    result->retryable = attempt->adc_after < attempt->adc_before;
    return;
  }
  if (attempt->gpio_before != attempt->gpio_after) {
    result->reject_reason = MUX_DMA_PHASE_REJECT_GPIO_UNSTABLE;
    result->retryable = attempt->gpio_after < attempt->gpio_before;
    return;
  }
  if (attempt->cnt_before >= config->period_n ||
      attempt->cnt_after >= config->period_n ||
      attempt->cnt_after < attempt->cnt_before) {
    result->reject_reason = MUX_DMA_PHASE_REJECT_CNT_INVALID;
    // A CNT wrap inside the attempt may resolve on re-observation;
    // out-of-range values may not.
    result->retryable = attempt->cnt_before < config->period_n &&
                        attempt->cnt_after < config->period_n;
    return;
  }
  // Tail confirmation: a wrapped tail CNT/GPIO means the timer
  // update was crossed after the main observation.  The candidate
  // classification is kept, but continuity must not be confirmed.
  if (attempt->tail_valid &&
      (attempt->tail_cnt < attempt->cnt_after ||
       attempt->tail_gpio != attempt->gpio_after)) {
    result->boundary_crossed = true;
  }
  result->coherent = true;
  const uint32_t adc = attempt->adc_after;
  const uint32_t gpio = attempt->gpio_after;
  if (gpio == 1u) {
    if (attempt->odt != 7u) {
      result->reject_reason = MUX_DMA_PHASE_REJECT_ODT_MISMATCH;
    } else if (adc != boundary) {
      result->reject_reason = MUX_DMA_PHASE_REJECT_ADC_RANGE;
    } else if (attempt->cnt_before < config->compare_k) {
      result->reject_reason = MUX_DMA_PHASE_REJECT_TIMER_PHASE;
    } else {
      result->classification = MUX_DMA_PHASE_CLASS_NORMAL_PRE;
      result->position = -1;
    }
  } else if (gpio == MUX_DMA_STEPS) {
    if (attempt->odt != 0u) {
      result->reject_reason = MUX_DMA_PHASE_REJECT_ODT_MISMATCH;
    } else if (adc + MUX_DMA_LANES == boundary) {
      // B1.1 STEP0_COMPLETE: ADC finished all 7 lanes of step 0,
      // GPIO has not advanced yet.  Independent candidate, limited
      // to the proven configuration (TC=105 / HT=49) and to CNT at
      // or after the earliest-possible bound; the normal-post range
      // is NOT widened to B-7.
      if (!config->step0_proven_config) {
        result->reject_reason = MUX_DMA_PHASE_REJECT_CONFIG;
      } else if (attempt->cnt_before < config->step0_earliest_cnt) {
        result->reject_reason = MUX_DMA_PHASE_REJECT_TIMER_PHASE;
      } else {
        result->classification = MUX_DMA_PHASE_CLASS_STEP0_COMPLETE;
        result->position = 0;
        result->phase_candidate = true;
      }
    } else if (adc > boundary ||
               adc + (MUX_DMA_LANES - 1u) < boundary) {
      result->reject_reason = MUX_DMA_PHASE_REJECT_ADC_RANGE;
    } else {
      result->classification = MUX_DMA_PHASE_CLASS_NORMAL_POST;
      result->position = 0;
    }
  } else if (gpio == MUX_DMA_LANES) {
    if (attempt->odt != 1u) {
      result->reject_reason = MUX_DMA_PHASE_REJECT_ODT_MISMATCH;
    } else if (adc + MUX_DMA_LANES != boundary) {
      // Includes ADC=B/GPIO=7 (past A01/B01/C01), B-6 and B-8.
      result->reject_reason = MUX_DMA_PHASE_REJECT_ADC_RANGE;
    } else if (attempt->cnt_after >= config->compare_k) {
      result->reject_reason = MUX_DMA_PHASE_REJECT_TIMER_PHASE;
    } else {
      result->classification = MUX_DMA_PHASE_CLASS_ONE_STEP;
      result->position = 1;
      result->phase_candidate = true;
    }
  } else {
    result->reject_reason = MUX_DMA_PHASE_REJECT_GPIO_RANGE;
  }
}

// Extra conditions for a phase candidate (ONE_STEP position +1 or
// STEP0_COMPLETE position 0).  Returns MUX_DMA_PHASE_REJECT_NONE
// when the candidate may be adopted.  Continuity is evaluated per
// position: expected = (8 + pos - prev_pos) * N + CNT - prev_CNT.
static uint32_t mux_dma_phase_candidate_check(
    const mux_dma_phase_context_t *context,
    const mux_dma_phase_attempt_t *attempt, int32_t position,
    bool boundary_crossed, mux_dma_phase_selection_t *selection) {
  const mux_dma_phase_config_t *config = context->config;
  // Until the interval check actually runs, continuity is unknown
  // (never NA for a candidate, never mixed with mismatch).
  selection->continuity_status = MUX_DMA_PHASE_CONTINUITY_UNKNOWN;
  if (!config->proven_config) {
    return MUX_DMA_PHASE_REJECT_CONFIG;
  }
  if (!context->initialized) {
    return MUX_DMA_PHASE_REJECT_NOT_INITIALIZED;
  }
  if (!context->prev_valid) {
    return MUX_DMA_PHASE_REJECT_NO_PREV_GOOD;
  }
  if (context->prev_start_serial != context->start_serial) {
    return MUX_DMA_PHASE_REJECT_START_SERIAL;
  }
  if (context->prev_half_flag == context->half_flag) {
    return MUX_DMA_PHASE_REJECT_NOT_ALTERNATING;
  }
  if (context->prev_was_one_step) {
    // No consecutive candidate adoption (either candidate kind);
    // a candidate right after a candidate is never confirmed.
    return MUX_DMA_PHASE_REJECT_CONSECUTIVE_ONE_STEP;
  }
  if (!context->prev_published_normal || !context->prev_position_valid) {
    return MUX_DMA_PHASE_REJECT_PREV_NOT_NORMAL;
  }
  if (!context->prev_time_valid || boundary_crossed) {
    // Missing previous timing, or a tail read showing the boundary
    // was crossed after the main observation: continuity unknown,
    // never filled in and never mixed with confirmed.
    selection->continuity_status = MUX_DMA_PHASE_CONTINUITY_UNKNOWN;
    return MUX_DMA_PHASE_REJECT_CONTINUITY_UNKNOWN;
  }
  // Signed-64 reference form of the instruction's interval check;
  // the interval bounds were precomputed so no product can overflow:
  // lo/hi cycles are first bounded by max_interval_cycles (32 steps),
  // and lo*tmr2_hz then stays below 32*N*hclk_hz.
  const int64_t expected =
      (int64_t)(8 + position - context->prev_position) *
          (int64_t)config->period_n +
      (int64_t)attempt->cnt_after - (int64_t)context->prev_cnt_after;
  const uint32_t lo_cycles = attempt->t0_cycle - context->prev_t1_cycle;
  const uint32_t hi_cycles = attempt->t1_cycle - context->prev_t0_cycle;
  selection->expected_elapsed_ticks = (int32_t)expected;
  if (lo_cycles > config->max_interval_cycles ||
      hi_cycles > config->max_interval_cycles || hi_cycles < lo_cycles) {
    selection->continuity_status = MUX_DMA_PHASE_CONTINUITY_MISMATCH;
    return MUX_DMA_PHASE_REJECT_CONTINUITY_MISMATCH;
  }
  // B1.3: at the proven configuration TMR2 and HCLK are both
  // 216 MHz, where the conversion is exact identity; skip the two
  // 64-bit divisions on the ISR path.  Other ratios keep the
  // general form below, bit for bit.
  int64_t lo_ticks;
  int64_t hi_ticks;
  if (config->tmr2_hz == config->hclk_hz) {
    lo_ticks = (int64_t)lo_cycles;
    hi_ticks = (int64_t)hi_cycles;
  } else {
    lo_ticks =
        (int64_t)(((uint64_t)lo_cycles * config->tmr2_hz) / config->hclk_hz);
    hi_ticks = (int64_t)(((uint64_t)hi_cycles * config->tmr2_hz +
                          config->hclk_hz - 1u) /
                         config->hclk_hz);
  }
  selection->allowed_lo_ticks = (int32_t)lo_ticks;
  selection->allowed_hi_ticks = (int32_t)hi_ticks;
  selection->continuity_values_valid = true;
  if (expected < lo_ticks || expected > hi_ticks) {
    selection->continuity_status = MUX_DMA_PHASE_CONTINUITY_MISMATCH;
    return MUX_DMA_PHASE_REJECT_CONTINUITY_MISMATCH;
  }
  selection->continuity_status = MUX_DMA_PHASE_CONTINUITY_CONFIRMED;
  return MUX_DMA_PHASE_REJECT_NONE;
}

// B1.2 Fix1 P0: validate one ADC remaining pair against the half
// that just completed and against the previous attempt of the same
// ISR.  Scalar inputs only, so both the raw ext attempts (early
// decision) and the comparison phase attempts (final selection)
// share it without copying attempt arrays.  HT expects 1..56, TC
// expects 57..112 (derived from the half/frame sizes); 0 is never
// a normal remaining count.  Within and between attempts the count
// may only stay equal or decrease.  Returns MUX_DMA_EARLY_BIT_*
// cause bits (0 when the pair is consistent) and the reject reason
// to record: a regression or an unstable wrong-half pair is
// ADC_UNSTABLE (it stays in the re-observation denominator as
// skipped_not_reobservable), a stable wrong-half or out-of-frame
// value is ADC_RANGE.
static uint32_t mux_dma_adc_sequence_check(uint32_t boundary, uint32_t before,
                                           uint32_t after, uint32_t prev_after,
                                           bool prev_valid,
                                           uint32_t *reject_reason_out) {
  const uint32_t low =
      boundary <= MUX_DMA_HALF_HALFWORDS ? 1u : MUX_DMA_HALF_HALFWORDS + 1u;
  const uint32_t high = boundary <= MUX_DMA_HALF_HALFWORDS
                            ? MUX_DMA_HALF_HALFWORDS
                            : MUX_DMA_FRAME_HALFWORDS;
  const bool regression = after > before || (prev_valid && before > prev_after);
  uint32_t bits = 0u;
  uint32_t reject_reason = MUX_DMA_PHASE_REJECT_NONE;
  if (before == 0u || before > MUX_DMA_FRAME_HALFWORDS || after == 0u ||
      after > MUX_DMA_FRAME_HALFWORDS) {
    bits |= MUX_DMA_EARLY_BIT_RANGE;
    reject_reason = MUX_DMA_PHASE_REJECT_ADC_RANGE;
  } else if (before < low || before > high || after < low || after > high) {
    bits |= MUX_DMA_EARLY_BIT_HALF_CROSSING;
    reject_reason = (before != after || regression)
                        ? MUX_DMA_PHASE_REJECT_ADC_UNSTABLE
                        : MUX_DMA_PHASE_REJECT_ADC_RANGE;
  }
  if (regression) {
    bits |= MUX_DMA_EARLY_BIT_ADC_INCREASE;
    if (reject_reason == MUX_DMA_PHASE_REJECT_NONE) {
      reject_reason = MUX_DMA_PHASE_REJECT_ADC_UNSTABLE;
    }
  }
  if (reject_reason_out != NULL) {
    *reject_reason_out = reject_reason;
  }
  return bits;
}

// B1.3: selection core shared by the reference mux_dma_phase_select
// and the cached path.  With a cache, attempts below valid_count
// reuse their classification / ADC-sequence validation and the
// candidate continuity outcome; the final assembly below (global
// reject scan over every attempt, sequence reject, first coherent
// decision) always runs over the whole list, so a later anomaly
// still discards an earlier candidate exactly like the reference.
static void mux_dma_phase_select_core(
    const mux_dma_phase_context_t *context,
    const mux_dma_phase_attempt_t attempts[3],
    mux_dma_phase_select_cache_t *cache,
    mux_dma_phase_selection_t *selection) {
  // Fieldwise init (no memset call on the ISR path).
  selection->accepted = false;
  selection->classification = MUX_DMA_PHASE_CLASS_INVALID;
  selection->position = 0;
  selection->selected_valid = false;
  selection->selected_attempt = 0u;
  selection->reject_reason = MUX_DMA_PHASE_REJECT_NONE;
  selection->global_reject = false;
  selection->phase_candidate = false;
  selection->candidate_valid = false;
  selection->candidate_attempt = 0u;
  selection->continuity_status = MUX_DMA_PHASE_CONTINUITY_NA;
  selection->continuity_values_valid = false;
  selection->expected_elapsed_ticks = 0;
  selection->allowed_lo_ticks = 0;
  selection->allowed_hi_ticks = 0;
  selection->additional_observation_needed = false;
  selection->observed_valid = false;
  selection->observed_attempt = 0u;
  selection->candidate_classification = MUX_DMA_PHASE_CLASS_INVALID;
  selection->boundary_crossed = false;
  for (uint32_t i = 0u; i < 3u; i++) {
    selection->attempt_classifications[i] = MUX_DMA_PHASE_CLASS_INVALID;
    selection->attempt_reject_reasons[i] = MUX_DMA_PHASE_REJECT_NONE;
  }
  if (context == NULL || attempts == NULL || context->config == NULL ||
      !context->config->valid) {
    selection->reject_reason = MUX_DMA_PHASE_REJECT_CONFIG;
    selection->global_reject = true;
    return;
  }
  const uint32_t boundary = context->half_flag ? MUX_DMA_HALF_HALFWORDS
                                               : MUX_DMA_FRAME_HALFWORDS;
  const uint32_t attempt_count =
      context->attempt_count < 3u ? context->attempt_count : 3u;
  const uint32_t cached_count =
      cache != NULL && cache->valid_count < attempt_count
          ? cache->valid_count
          : (cache != NULL ? attempt_count : 0u);

  // Whole-interrupt premises at entry.  Half selection is fixed by
  // this event; it is never derived from the DMA2 counters.
  uint32_t global_reason = MUX_DMA_PHASE_REJECT_NONE;
  if (context->dma1_error) {
    global_reason = MUX_DMA_PHASE_REJECT_DMA1_ERROR;
  } else if (context->dma2_error) {
    global_reason = MUX_DMA_PHASE_REJECT_DMA2_ERROR;
  } else if (context->half_flag && context->full_flag) {
    global_reason = MUX_DMA_PHASE_REJECT_HT_TC_BOTH;
  } else if (!context->half_flag && !context->full_flag) {
    global_reason = MUX_DMA_PHASE_REJECT_HT_TC_MISSING;
  } else if (context->half_flag != context->expected_half) {
    global_reason = MUX_DMA_PHASE_REJECT_HT_TC_ORDER;
  } else if (context->fault_pending) {
    global_reason = MUX_DMA_PHASE_REJECT_FAULT_PENDING;
  } else if (!context->progressed) {
    global_reason = MUX_DMA_PHASE_REJECT_NO_HDT;
  } else if (context->route_stopped_or_reconfigured ||
             context->start_serial_changed) {
    global_reason = MUX_DMA_PHASE_REJECT_ROUTE_STOPPED;
  }

  uint32_t first_coherent_reject = MUX_DMA_PHASE_REJECT_NONE;
  uint32_t first_invalid_reject = MUX_DMA_PHASE_REJECT_NONE;
  uint32_t candidate_reject = MUX_DMA_PHASE_REJECT_NONE;
  // The first coherent attempt decides: a stable disallowed position
  // or a rejected one-step candidate is never waited out into a
  // later allowed phase.  Later attempts are only scanned for
  // whole-interrupt errors.
  bool coherent_decided = false;
  bool saw_time_limit = false;
  // Fix1 P0: the whole ADC sequence of this ISR is validated,
  // including attempts after a coherent decision.  The first
  // anomaly's reason is kept; existing global rejects still win.
  uint32_t sequence_reject = MUX_DMA_PHASE_REJECT_NONE;
  for (uint32_t i = 0u; i < attempt_count; i++) {
    // Static scratch (DMA1 ISR only, no re-entry).
    static mux_dma_phase_attempt_result_t result_storage;
    mux_dma_phase_attempt_result_t *result = &result_storage;
    uint32_t attempt_sequence_reject = MUX_DMA_PHASE_REJECT_NONE;
    if (i < cached_count) {
      result = &cache->results[i];
      attempt_sequence_reject = cache->sequence_reject[i];
    } else {
      mux_dma_phase_classify_attempt(context->config, boundary,
                                     attempts[0].t0_cycle, &attempts[i],
                                     result);
      const uint32_t sequence_bits = mux_dma_adc_sequence_check(
          boundary, attempts[i].adc_before, attempts[i].adc_after,
          i > 0u ? attempts[i - 1u].adc_after : 0u, i > 0u,
          &attempt_sequence_reject);
      if (sequence_bits != 0u) {
        result->classification = MUX_DMA_PHASE_CLASS_INVALID;
        result->phase_candidate = false;
        result->coherent = false;
        if (result->reject_reason == MUX_DMA_PHASE_REJECT_NONE) {
          result->reject_reason = attempt_sequence_reject;
        }
      }
      if (cache != NULL) {
        cache->results[i] = *result;
        cache->sequence_reject[i] = attempt_sequence_reject;
      }
    }
    if (attempt_sequence_reject != MUX_DMA_PHASE_REJECT_NONE &&
        sequence_reject == MUX_DMA_PHASE_REJECT_NONE) {
      sequence_reject = attempt_sequence_reject;
    }
    selection->attempt_classifications[i] = result->classification;
    selection->attempt_reject_reasons[i] = result->reject_reason;
    if (result->global_reject && global_reason == MUX_DMA_PHASE_REJECT_NONE) {
      global_reason = result->reject_reason;
    }
    if (result->phase_candidate && !selection->candidate_valid) {
      selection->phase_candidate = true;
      selection->candidate_valid = true;
      selection->candidate_attempt = i;
      selection->candidate_classification = result->classification;
      if (result->boundary_crossed) {
        selection->boundary_crossed = true;
      }
    }
    if (coherent_decided) {
      continue; // later attempts only scanned for global errors above
    }
    if (result->classification == MUX_DMA_PHASE_CLASS_NORMAL_PRE ||
        result->classification == MUX_DMA_PHASE_CLASS_NORMAL_POST) {
      coherent_decided = true;
      selection->selected_valid = true;
      selection->selected_attempt = i;
      selection->observed_valid = true;
      selection->observed_attempt = i;
      selection->classification = result->classification;
      selection->position = result->position;
    } else if (result->classification == MUX_DMA_PHASE_CLASS_ONE_STEP ||
               result->classification ==
                   MUX_DMA_PHASE_CLASS_STEP0_COMPLETE) {
      coherent_decided = true;
      selection->observed_valid = true;
      selection->observed_attempt = i;
      uint32_t extra;
      if (cache != NULL && cache->candidate_checked_attempt == i) {
        // Continuity outcome already proven for this attempt under
        // the same context; restore it without the conversion.
        extra = cache->candidate_extra_reject;
        selection->continuity_status =
            cache->candidate_continuity_status;
        selection->continuity_values_valid =
            cache->candidate_continuity_values_valid;
        selection->expected_elapsed_ticks =
            cache->candidate_expected_elapsed_ticks;
        selection->allowed_lo_ticks = cache->candidate_allowed_lo_ticks;
        selection->allowed_hi_ticks = cache->candidate_allowed_hi_ticks;
      } else {
        extra = mux_dma_phase_candidate_check(
            context, &attempts[i], result->position,
            result->boundary_crossed, selection);
        if (cache != NULL) {
          cache->candidate_checked_attempt = i;
          cache->candidate_extra_reject = extra;
          cache->candidate_continuity_status =
              selection->continuity_status;
          cache->candidate_continuity_values_valid =
              selection->continuity_values_valid;
          cache->candidate_expected_elapsed_ticks =
              selection->expected_elapsed_ticks;
          cache->candidate_allowed_lo_ticks =
              selection->allowed_lo_ticks;
          cache->candidate_allowed_hi_ticks =
              selection->allowed_hi_ticks;
        }
      }
      if (extra == MUX_DMA_PHASE_REJECT_NONE) {
        selection->selected_valid = true;
        selection->selected_attempt = i;
        selection->classification = result->classification;
        selection->position = result->position;
      } else {
        candidate_reject = extra;
        selection->attempt_reject_reasons[i] = extra;
      }
    } else if (result->coherent) {
      coherent_decided = true;
      selection->observed_valid = true;
      selection->observed_attempt = i;
      first_coherent_reject = result->reject_reason;
    } else if (!result->global_reject) {
      if (result->reject_reason == MUX_DMA_PHASE_REJECT_TIME_LIMIT) {
        saw_time_limit = true;
      }
      if (first_invalid_reject == MUX_DMA_PHASE_REJECT_NONE) {
        first_invalid_reject = result->reject_reason;
      }
    }
  }
  if (cache != NULL && cache->valid_count < attempt_count) {
    cache->valid_count = attempt_count;
  }

  if (global_reason != MUX_DMA_PHASE_REJECT_NONE) {
    // A later error/completion discards an earlier candidate too.
    selection->accepted = false;
    selection->selected_valid = false;
    selection->global_reject = true;
    selection->reject_reason = global_reason;
    return;
  }
  if (sequence_reject != MUX_DMA_PHASE_REJECT_NONE) {
    // Fix1 P0: a contradictory ADC sequence rejects the whole
    // comparison, even with an earlier stable value.  No selection,
    // candidate or continuity confirmation may be taken from it, so
    // it can never feed the previous-good / continuity state.  The
    // legacy judgement and publish are not touched here.
    selection->accepted = false;
    selection->selected_valid = false;
    selection->global_reject = true;
    selection->reject_reason = sequence_reject;
    selection->classification = MUX_DMA_PHASE_CLASS_INVALID;
    selection->phase_candidate = false;
    selection->candidate_valid = false;
    selection->candidate_classification = MUX_DMA_PHASE_CLASS_INVALID;
    selection->boundary_crossed = false;
    selection->observed_valid = false;
    selection->continuity_status = MUX_DMA_PHASE_CONTINUITY_NA;
    selection->continuity_values_valid = false;
    selection->additional_observation_needed = false;
    return;
  }
  if (selection->selected_valid) {
    selection->accepted = true;
    selection->reject_reason = MUX_DMA_PHASE_REJECT_NONE;
    return;
  }
  selection->classification = selection->candidate_valid
                                  ? selection->candidate_classification
                                  : MUX_DMA_PHASE_CLASS_INVALID;
  if (candidate_reject != MUX_DMA_PHASE_REJECT_NONE) {
    selection->reject_reason = candidate_reject;
  } else if (first_coherent_reject != MUX_DMA_PHASE_REJECT_NONE) {
    selection->reject_reason = first_coherent_reject;
  } else if (saw_time_limit) {
    // The observation window itself exceeded one step.
    selection->reject_reason = MUX_DMA_PHASE_REJECT_TIME_LIMIT;
  } else if (first_invalid_reject != MUX_DMA_PHASE_REJECT_NONE) {
    selection->reject_reason = first_invalid_reject;
  } else {
    selection->reject_reason = MUX_DMA_PHASE_REJECT_ADDITIONAL_OBSERVATION;
  }
  // The legacy loop stopped early and the rejection is of a kind a
  // further synchronised attempt could have resolved: record that
  // more observation was needed instead of inventing a verdict.
  if (context->additional_observation_possible &&
      attempt_count < 3u &&
      (selection->reject_reason == MUX_DMA_PHASE_REJECT_ADC_UNSTABLE ||
       selection->reject_reason == MUX_DMA_PHASE_REJECT_GPIO_UNSTABLE ||
       selection->reject_reason == MUX_DMA_PHASE_REJECT_CNT_INVALID ||
       selection->reject_reason == MUX_DMA_PHASE_REJECT_ADC_RANGE ||
       selection->reject_reason == MUX_DMA_PHASE_REJECT_GPIO_RANGE ||
       selection->reject_reason == MUX_DMA_PHASE_REJECT_ODT_MISMATCH ||
       selection->reject_reason == MUX_DMA_PHASE_REJECT_TIMER_PHASE)) {
    selection->additional_observation_needed = true;
  }
}

void mux_dma_phase_select(const mux_dma_phase_context_t *context,
                          const mux_dma_phase_attempt_t attempts[3],
                          mux_dma_phase_selection_t *selection) {
  mux_dma_phase_select_core(context, attempts, NULL, selection);
}

void mux_dma_phase_select_cache_init(mux_dma_phase_select_cache_t *cache) {
  cache->valid_count = 0u;
  cache->candidate_checked_attempt = UINT32_MAX;
  cache->candidate_extra_reject = MUX_DMA_PHASE_REJECT_NONE;
  cache->candidate_continuity_status = MUX_DMA_PHASE_CONTINUITY_NA;
  cache->candidate_continuity_values_valid = false;
  cache->candidate_expected_elapsed_ticks = 0;
  cache->candidate_allowed_lo_ticks = 0;
  cache->candidate_allowed_hi_ticks = 0;
}

void mux_dma_phase_select_cached(const mux_dma_phase_context_t *context,
                                 const mux_dma_phase_attempt_t attempts[3],
                                 mux_dma_phase_select_cache_t *cache,
                                 mux_dma_phase_selection_t *selection) {
  mux_dma_phase_select_core(context, attempts, cache, selection);
}

uint32_t mux_dma_phase_interval_bucket(const mux_dma_phase_config_t *config,
                                       uint32_t interval_cycles) {
  if (config == NULL || !config->valid || config->frame_cycles == 0u) {
    return 3u;
  }
  const uint32_t step_cycles = config->frame_cycles / MUX_DMA_STEPS;
  if (interval_cycles < config->frame_cycles) {
    return 0u;
  }
  if (interval_cycles < config->frame_cycles + step_cycles) {
    return 1u;
  }
  if (interval_cycles < config->frame_cycles + 2u * step_cycles) {
    return 2u;
  }
  return 3u;
}

void mux_dma_phase_fault_mapping(const mux_dma_phase_selection_t *selection,
                                 uint32_t *fault_reason_out,
                                 uint32_t *detail_reason_out,
                                 uint32_t *fail_mask_out) {
  uint32_t fault = MUX_DMA_FAULT_REMAINING;
  uint32_t detail = MUX_DMA_DETAIL_PHASE_CANDIDATE_REJECTED;
  uint32_t mask = 0u;
  const uint32_t reason =
      selection != NULL ? selection->reject_reason
                        : MUX_DMA_PHASE_REJECT_ADDITIONAL_OBSERVATION;
  if (selection != NULL && selection->phase_candidate) {
    mask |= MUX_DMA_FAIL_PHASE_ONE_STEP_CANDIDATE;
  }
  switch (reason) {
  case MUX_DMA_PHASE_REJECT_DMA1_ERROR:
    fault = MUX_DMA_FAULT_DMA_ERROR;
    detail = MUX_DMA_DETAIL_DMA1_ERROR;
    mask |= MUX_DMA_FAIL_DMA1_DTERR;
    break;
  case MUX_DMA_PHASE_REJECT_DMA2_ERROR:
    fault = MUX_DMA_FAULT_GPIO_DMA_ERROR;
    detail = MUX_DMA_DETAIL_DMA2_ERROR;
    mask |= MUX_DMA_FAIL_DMA2_DTERR;
    break;
  case MUX_DMA_PHASE_REJECT_HT_TC_BOTH:
  case MUX_DMA_PHASE_REJECT_NEW_COMPLETION:
    fault = MUX_DMA_FAULT_BOTH_FLAGS;
    detail = reason == MUX_DMA_PHASE_REJECT_HT_TC_BOTH
                 ? MUX_DMA_DETAIL_HT_TC_BOTH
                 : MUX_DMA_DETAIL_PHASE_GLOBAL;
    mask |= reason == MUX_DMA_PHASE_REJECT_HT_TC_BOTH
                ? MUX_DMA_FAIL_HT_TC_BOTH
                : MUX_DMA_FAIL_PHASE_NEW_COMPLETION;
    break;
  case MUX_DMA_PHASE_REJECT_HT_TC_MISSING:
    fault = MUX_DMA_FAULT_ORDER;
    detail = MUX_DMA_DETAIL_HT_TC_MISSING;
    mask |= MUX_DMA_FAIL_HT_TC_MISSING;
    break;
  case MUX_DMA_PHASE_REJECT_HT_TC_ORDER:
  case MUX_DMA_PHASE_REJECT_NOT_ALTERNATING:
    fault = MUX_DMA_FAULT_ORDER;
    detail = MUX_DMA_DETAIL_HT_TC_ORDER;
    mask |= MUX_DMA_FAIL_HT_TC_ORDER;
    break;
  case MUX_DMA_PHASE_REJECT_FAULT_PENDING:
    detail = MUX_DMA_DETAIL_FAULT_PENDING;
    mask |= MUX_DMA_FAIL_FAULT_PENDING;
    break;
  case MUX_DMA_PHASE_REJECT_NO_HDT:
    detail = MUX_DMA_DETAIL_GPIO_NO_HDT;
    mask |= MUX_DMA_FAIL_GPIO_NO_HDT;
    break;
  case MUX_DMA_PHASE_REJECT_ADC_UNSTABLE:
  case MUX_DMA_PHASE_REJECT_GPIO_UNSTABLE:
  case MUX_DMA_PHASE_REJECT_CNT_INVALID:
    detail = MUX_DMA_DETAIL_ADC_GPIO_SKEW;
    mask |= MUX_DMA_FAIL_ADC_GPIO_SKEW;
    if (reason == MUX_DMA_PHASE_REJECT_GPIO_UNSTABLE) {
      mask |= MUX_DMA_FAIL_GPIO_UNSTABLE;
    }
    if (reason == MUX_DMA_PHASE_REJECT_CNT_INVALID) {
      mask |= MUX_DMA_FAIL_TIMER_PHASE;
    }
    break;
  case MUX_DMA_PHASE_REJECT_TIME_LIMIT:
    detail = MUX_DMA_DETAIL_PHASE_TIME_LIMIT;
    mask |= MUX_DMA_FAIL_PHASE_TIME_LIMIT;
    break;
  case MUX_DMA_PHASE_REJECT_ADC_RANGE:
    detail = MUX_DMA_DETAIL_ADC_RANGE;
    mask |= MUX_DMA_FAIL_ADC_RANGE;
    break;
  case MUX_DMA_PHASE_REJECT_GPIO_RANGE:
    detail = MUX_DMA_DETAIL_GPIO_RANGE;
    mask |= MUX_DMA_FAIL_GPIO_RANGE;
    break;
  case MUX_DMA_PHASE_REJECT_ODT_MISMATCH:
    detail = MUX_DMA_DETAIL_PIN_MISMATCH;
    mask |= MUX_DMA_FAIL_PIN_MISMATCH;
    break;
  case MUX_DMA_PHASE_REJECT_TIMER_PHASE:
    detail = MUX_DMA_DETAIL_TIMER_PHASE;
    mask |= MUX_DMA_FAIL_TIMER_PHASE;
    break;
  case MUX_DMA_PHASE_REJECT_CONFIG:
    detail = MUX_DMA_DETAIL_PHASE_CONFIG;
    mask |= MUX_DMA_FAIL_PHASE_CONFIG;
    break;
  case MUX_DMA_PHASE_REJECT_NO_PREV_GOOD:
  case MUX_DMA_PHASE_REJECT_PREV_NOT_NORMAL:
  case MUX_DMA_PHASE_REJECT_START_SERIAL:
  case MUX_DMA_PHASE_REJECT_NOT_INITIALIZED:
    detail = MUX_DMA_DETAIL_PHASE_NO_PREV_GOOD;
    mask |= MUX_DMA_FAIL_PHASE_NO_PREV_GOOD;
    break;
  case MUX_DMA_PHASE_REJECT_CONTINUITY_UNKNOWN:
    detail = MUX_DMA_DETAIL_PHASE_CONTINUITY_UNKNOWN;
    mask |= MUX_DMA_FAIL_PHASE_CONTINUITY;
    break;
  case MUX_DMA_PHASE_REJECT_CONTINUITY_MISMATCH:
    detail = MUX_DMA_DETAIL_PHASE_CONTINUITY_MISMATCH;
    mask |= MUX_DMA_FAIL_PHASE_CONTINUITY;
    break;
  case MUX_DMA_PHASE_REJECT_CONSECUTIVE_ONE_STEP:
    detail = MUX_DMA_DETAIL_PHASE_CONSECUTIVE_ONE_STEP;
    mask |= MUX_DMA_FAIL_PHASE_CONSECUTIVE_ONE_STEP;
    break;
  case MUX_DMA_PHASE_REJECT_ROUTE_STOPPED:
    detail = MUX_DMA_DETAIL_PHASE_GLOBAL;
    mask |= MUX_DMA_FAIL_PHASE_NEW_COMPLETION;
    break;
  default:
    break;
  }
  if (fault_reason_out != NULL) {
    *fault_reason_out = fault;
  }
  if (detail_reason_out != NULL) {
    *detail_reason_out = detail;
  }
  if (fail_mask_out != NULL) {
    *fail_mask_out = mask;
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

// Aggregate update sequence helpers (B1.1): odd while a note
// function mutates the aggregate, even when stable.  Release/acquire
// atomics give the target MCU a correct memory order; the snapshot
// reader requires the same even sequence before and after assembly.
// Every live field the op-8 snapshot reads is mutated only inside
// such a section (comparison / ISR-time / entry-interval notes,
// commit's published + adopted counters, note_published, RESET).
static void mux_dma_phase_agg_begin(void) {
  (void)__atomic_fetch_add((uint32_t *)&mux_dma_state.phase_agg_seq, 1u,
                           __ATOMIC_ACQ_REL);
}
static void mux_dma_phase_agg_end(void) {
  (void)__atomic_fetch_add((uint32_t *)&mux_dma_state.phase_agg_seq, 1u,
                           __ATOMIC_RELEASE);
}

void mux_dma_init(void) {
  memset(&mux_dma_state, 0, sizeof(mux_dma_state));
  mux_dma_state.expect_half = true;
}

void mux_dma_reset_diagnostics(void) {
  mux_dma_state_t *state = &mux_dma_state;
  mux_dma_phase_agg_begin();
  state->half_count = 0u;
  state->full_count = 0u;
  state->irq_entries = 0u;
  state->published_generations = 0u;
  state->rejected_frames = 0u;
  state->max_isr_cycles = 0u;
  state->read_failed = false;
  state->reset_id++;
  // A committed phase snapshot (normal + extension) does not
  // survive RESET: ops 9-11 must not serve pre-RESET records
  // under a post-RESET reset_id.  The numbering counter is kept,
  // so the next op 8 never reuses the invalidated id.
  state->phase_snapshot_valid = false;
  state->phase_snapshot_id = 0u;
  state->phase_ext_snapshot_id = 0u;
  state->phase_retry_snapshot_id = 0u;
  state->phase_b13_snapshot_id = 0u;
  // A pending retry-follow association does not survive RESET.
  state->phase_follow_pending = false;
  state->phase_follow_armed = false;
  state->phase_follow_classified = false;
  state->phase_follow_first_pair_open = false;
  mux_dma_phase_agg_end();
#if HMK_MUX_DMA_USB_DIAG
  // Diag1: the committed OP16/17 record does not survive
  // RESET either, and the next ADC ISR is a generation break
  // (unknown, never no-USB).  Counters/evidence survive.
  mux_diag1_note_reset();
#endif
  // error/fallback/recovery counts, the latched fault reason and the
  // C1.1 first-fault record (plus its secondary counter) are the
  // since-boot history and deliberately survive.  The unit B phase
  // aggregate, first-mismatch block and published_since_restart also
  // survive: RESET must not rewrite them (restart -> 100 -> RESET ->
  // 3 published still reads 103).
}

void mux_dma_note_fault(uint32_t reason) {
  mux_dma_state.fault_reason = reason;
  mux_dma_state.fault_latched = true;
  mux_dma_state.error_count++;
}

void mux_dma_note_fallback(void) { mux_dma_state.fallback_count++; }
void mux_dma_note_recovery(void) { mux_dma_state.recovery_count++; }

// ---------------------------------------------------------------------------
// Unit B aggregate, staging transaction, published_since_restart
// ---------------------------------------------------------------------------

void mux_dma_note_restart(void) {
  mux_dma_state.published_since_restart_count = 0u;
  mux_dma_state.published_since_restart_valid = true;
}

void mux_dma_note_published(void) {
  mux_dma_phase_agg_begin();
  mux_dma_state.published_generations++;
  mux_dma_state.published_since_restart_count++;
  mux_dma_phase_agg_end();
}

uint32_t mux_dma_published_since_restart(void) {
  return mux_dma_state.published_since_restart_count;
}

bool mux_dma_published_since_restart_valid(void) {
  return mux_dma_state.published_since_restart_valid;
}

void mux_dma_stage_completed_half(const volatile uint16_t *completed_half) {
  // Exactly the completed 56 halfwords; the next half's first 7 words
  // (already being written by DMA) are never concatenated.
  mux_dma_stage_frame(mux_dma_state.phase_staging, completed_half);
  mux_dma_state.phase_staging_valid = true;
}

bool mux_dma_staging_valid(void) {
  return mux_dma_state.phase_staging_valid;
}

void mux_dma_discard_staged(void) {
  memset(mux_dma_state.phase_staging, 0,
         sizeof(mux_dma_state.phase_staging));
  mux_dma_state.phase_staging_valid = false;
}

mux_dma_publish_route_t mux_dma_publish_route_decide(
    bool legacy_publish, const mux_dma_phase_selection_t *selection,
    bool allow_one_step, bool allow_step0_complete) {
  if (legacy_publish) {
    // B1.1: the legacy judgement is the publishing ground.  The
    // comparison selection (candidate / selected / continuity) is
    // recorded as-is and never turns this into an adoption.
    return MUX_DMA_PUBLISH_ROUTE_LEGACY;
  }
  if (selection == NULL || !selection->accepted ||
      !selection->selected_valid) {
    return MUX_DMA_PUBLISH_ROUTE_INVALID;
  }
  switch (selection->classification) {
  case MUX_DMA_PHASE_CLASS_NORMAL_PRE:
  case MUX_DMA_PHASE_CLASS_NORMAL_POST:
    return MUX_DMA_PUBLISH_ROUTE_NORMAL;
  case MUX_DMA_PHASE_CLASS_ONE_STEP:
    return allow_one_step ? MUX_DMA_PUBLISH_ROUTE_ONE_STEP
                          : MUX_DMA_PUBLISH_ROUTE_INVALID;
  case MUX_DMA_PHASE_CLASS_STEP0_COMPLETE:
    // Independent flag: allowing ONE_STEP never allows STEP0.
    return allow_step0_complete
               ? MUX_DMA_PUBLISH_ROUTE_STEP0_COMPLETE
               : MUX_DMA_PUBLISH_ROUTE_INVALID;
  default:
    return MUX_DMA_PUBLISH_ROUTE_INVALID;
  }
}

bool mux_dma_commit_staged(mux_dma_publish_route_t route,
                           mux_dma_store_frame_fn store, void *ctx) {
  if (!mux_dma_state.phase_staging_valid || store == NULL ||
      route == MUX_DMA_PUBLISH_ROUTE_INVALID) {
    mux_dma_discard_staged();
    return false;
  }
  store(ctx, mux_dma_state.phase_staging);
  mux_dma_state.phase_staging_valid = false;
  // Published + adopted counters move in one aggregate section,
  // only now that store and the generation update completed.
  // LEGACY / NORMAL publications never count as adoptions.
  mux_dma_phase_agg_begin();
  mux_dma_state.published_generations++;
  mux_dma_state.published_since_restart_count++;
  if (route == MUX_DMA_PUBLISH_ROUTE_ONE_STEP) {
    mux_dma_state.phase_one_step_adopted++;
  } else if (route == MUX_DMA_PUBLISH_ROUTE_STEP0_COMPLETE) {
    mux_dma_state.phase_step0_adopted++;
  }
  mux_dma_phase_agg_end();
  return true;
}


uint32_t mux_dma_phase_entry_gpio_bucket(uint32_t cycles) {
  static const uint32_t bounds[MUX_DMA_PHASE_ENTRY_GPIO_BUCKETS - 1u] = {
      200u, 400u, 600u, 800u, 1200u};
  for (uint32_t i = 0u; i < MUX_DMA_PHASE_ENTRY_GPIO_BUCKETS - 1u; i++) {
    if (cycles <= bounds[i]) {
      return i;
    }
  }
  return MUX_DMA_PHASE_ENTRY_GPIO_BUCKETS - 1u;
}

bool mux_dma_phase_additional_observation_allowed(
    const mux_dma_phase_config_t *config, uint32_t first_t0_cycle,
    uint32_t now_cycle) {
  return config != NULL && config->valid &&
         now_cycle - first_t0_cycle <= config->one_step_max_cycles;
}

// B1.2 early re-observation decision, B1.3 shared core.  Unlike
// classify_attempt this never returns on the first anomaly: every
// attempt contributes its cause bits, so a simultaneous GPIO
// increase or CNT anomaly is not masked by an ADC change
// (documented difference from the final judgement's ADC-first
// classification, covered by host tests).  Priority: global
// anomaly > not re-observable > prior stable value > attempt cap
// > deadline before start > re-observe.  The reference entry point
// and the ISR fast path share this core, so their decisions cannot
// drift apart; the fast path only avoids rebuilding the input
// struct and re-deriving the invariant entry premises.
static void mux_dma_early_decide_core(
    uint32_t boundary, uint32_t period_n, uint32_t one_step_max_cycles,
    uint32_t entry_global_reason, const mux_dma_ext_attempt_t *attempts,
    const uint32_t *flags_after, uint32_t attempt_count,
    bool route_stopped_or_serial_changed, uint32_t now_elapsed_cycles,
    mux_dma_early_decision_t *decision) {
  decision->action = MUX_DMA_EARLY_NOT_REOBSERVABLE;
  decision->primary_cause = MUX_DMA_EARLY_CAUSE_NONE;
  decision->cause_bits = 0u;
  decision->detail_reason = MUX_DMA_PHASE_REJECT_NONE;
  decision->stable_attempt = UINT32_MAX;
  decision->deadline_exceeded_during = false;
  const uint32_t count = attempt_count < 3u ? attempt_count : 3u;

  uint32_t global_reason = entry_global_reason;
  if (global_reason == MUX_DMA_PHASE_REJECT_NONE &&
      route_stopped_or_serial_changed) {
    global_reason = MUX_DMA_PHASE_REJECT_ROUTE_STOPPED;
  }

  bool not_reobservable = false;
  uint32_t not_reobservable_reason = MUX_DMA_PHASE_REJECT_NONE;
  uint32_t prev_adc_after = 0u;
  const uint32_t first_t0_delta = count > 0u ? attempts[0].t0_delta : 0u;
  for (uint32_t i = 0u; i < count; i++) {
    const mux_dma_ext_attempt_t *attempt = &attempts[i];
    const uint32_t flags = flags_after[i];
    if (mux_dma_phase_flags_global(flags) &&
        global_reason == MUX_DMA_PHASE_REJECT_NONE) {
      global_reason =
          (flags & MUX_DMA_EXT_FLAG_DMA1_DTERR) != 0u
              ? MUX_DMA_PHASE_REJECT_DMA1_ERROR
              : ((flags & MUX_DMA_EXT_FLAG_DMA2_DTERR) != 0u
                     ? MUX_DMA_PHASE_REJECT_DMA2_ERROR
                     : MUX_DMA_PHASE_REJECT_NEW_COMPLETION);
    }
    // Deadline is measured from the first t0 only (unsigned
    // difference, wrap-safe); the origin is never updated.
    const uint32_t t1_elapsed = attempt->t1_delta - first_t0_delta;
    if (t1_elapsed > one_step_max_cycles) {
      decision->cause_bits |= MUX_DMA_EARLY_BIT_TIME_LIMIT;
      decision->deadline_exceeded_during = true;
    }
    bool stable = true;
    if (attempt->gpio_before > MUX_DMA_STEPS ||
        attempt->gpio_after > MUX_DMA_STEPS) {
      decision->cause_bits |= MUX_DMA_EARLY_BIT_RANGE;
      not_reobservable = true;
      if (not_reobservable_reason == MUX_DMA_PHASE_REJECT_NONE) {
        not_reobservable_reason = MUX_DMA_PHASE_REJECT_GPIO_RANGE;
      }
      stable = false;
    }
    // Fix1 P0: whole-sequence ADC validation (half range, within-
    // and inter-attempt regression).  A contradiction forbids the
    // extra read at once; it is never a same-half ADC change.
    uint32_t sequence_reject = MUX_DMA_PHASE_REJECT_NONE;
    const uint32_t sequence_bits = mux_dma_adc_sequence_check(
        boundary, attempt->adc_before, attempt->adc_after, prev_adc_after,
        i > 0u, &sequence_reject);
    prev_adc_after = attempt->adc_after;
    if (sequence_bits != 0u) {
      decision->cause_bits |= sequence_bits;
      not_reobservable = true;
      if (not_reobservable_reason == MUX_DMA_PHASE_REJECT_NONE) {
        not_reobservable_reason = sequence_reject;
      }
      stable = false;
    } else if (attempt->adc_after < attempt->adc_before) {
      decision->cause_bits |= MUX_DMA_EARLY_BIT_ADC_CHANGE;
      stable = false;
    }
    if (attempt->gpio_after > attempt->gpio_before) {
      decision->cause_bits |= MUX_DMA_EARLY_BIT_GPIO_INCREASE;
      not_reobservable = true;
      if (not_reobservable_reason == MUX_DMA_PHASE_REJECT_NONE) {
        not_reobservable_reason = MUX_DMA_PHASE_REJECT_GPIO_UNSTABLE;
      }
      stable = false;
    } else if (attempt->gpio_after < attempt->gpio_before) {
      decision->cause_bits |= MUX_DMA_EARLY_BIT_GPIO_CHANGE;
      stable = false;
    }
    if (attempt->cnt_before >= period_n ||
        attempt->cnt_after >= period_n) {
      decision->cause_bits |= MUX_DMA_EARLY_BIT_CNT_OUT_OF_RANGE;
      not_reobservable = true;
      if (not_reobservable_reason == MUX_DMA_PHASE_REJECT_NONE) {
        not_reobservable_reason = MUX_DMA_PHASE_REJECT_CNT_INVALID;
      }
      stable = false;
    } else if (attempt->cnt_after < attempt->cnt_before) {
      decision->cause_bits |= MUX_DMA_EARLY_BIT_CNT_WRAP;
      stable = false;
    }
    if (stable && decision->stable_attempt == UINT32_MAX &&
        t1_elapsed <= one_step_max_cycles) {
      decision->stable_attempt = i;
      decision->cause_bits |= MUX_DMA_EARLY_BIT_STABLE;
    }
  }

  if ((decision->cause_bits & MUX_DMA_EARLY_BIT_ADC_CHANGE) != 0u) {
    decision->primary_cause = MUX_DMA_EARLY_CAUSE_ADC_CHANGE;
  } else if ((decision->cause_bits & MUX_DMA_EARLY_BIT_GPIO_CHANGE) != 0u) {
    decision->primary_cause = MUX_DMA_EARLY_CAUSE_GPIO_CHANGE;
  } else if ((decision->cause_bits & MUX_DMA_EARLY_BIT_CNT_WRAP) != 0u) {
    decision->primary_cause = MUX_DMA_EARLY_CAUSE_CNT_WRAP;
  }

  if (global_reason != MUX_DMA_PHASE_REJECT_NONE) {
    decision->action = MUX_DMA_EARLY_FORBIDDEN_GLOBAL;
    decision->cause_bits |= MUX_DMA_EARLY_BIT_GLOBAL;
    decision->detail_reason = global_reason;
    return;
  }
  if (not_reobservable) {
    decision->action = MUX_DMA_EARLY_NOT_REOBSERVABLE;
    decision->detail_reason = not_reobservable_reason;
    return;
  }
  if (decision->stable_attempt != UINT32_MAX) {
    // A stable value (accepted, stable reject, STEP0 or ONE_STEP
    // candidate alike) is never waited out.
    decision->action = MUX_DMA_EARLY_STOP_STABLE;
    return;
  }
  if (count >= 3u) {
    decision->action = MUX_DMA_EARLY_CAP;
    return;
  }
  if (now_elapsed_cycles > one_step_max_cycles) {
    // Before-start expiry only: the during-read TIME_LIMIT bit is
    // reserved for an attempt that was actually read past t1.
    decision->action = MUX_DMA_EARLY_DEADLINE_BEFORE_START;
    decision->cause_bits |= MUX_DMA_EARLY_BIT_DEADLINE_BEFORE_START;
    decision->detail_reason = MUX_DMA_PHASE_REJECT_TIME_LIMIT;
    return;
  }
  if (decision->primary_cause == MUX_DMA_EARLY_CAUSE_NONE) {
    // No stable attempt and no re-observable cause (e.g. zero
    // attempts): nothing an extra read could resolve.
    decision->action = MUX_DMA_EARLY_NOT_REOBSERVABLE;
    decision->detail_reason = MUX_DMA_PHASE_REJECT_ADDITIONAL_OBSERVATION;
    return;
  }
  decision->action = MUX_DMA_EARLY_REOBSERVE;
}

// Entry global premises in reference priority order.  Route /
// start_serial is deliberately excluded: it can still change
// between decisions and is re-checked per decision (it ranks last,
// so deferring it cannot change the outcome).
static uint32_t mux_dma_early_entry_global_reason(
    bool half_flag, bool full_flag, bool expected_half, bool progressed,
    bool dma1_error, bool dma2_error, bool fault_pending) {
  if (dma1_error) {
    return MUX_DMA_PHASE_REJECT_DMA1_ERROR;
  }
  if (dma2_error) {
    return MUX_DMA_PHASE_REJECT_DMA2_ERROR;
  }
  if (half_flag && full_flag) {
    return MUX_DMA_PHASE_REJECT_HT_TC_BOTH;
  }
  if (!half_flag && !full_flag) {
    return MUX_DMA_PHASE_REJECT_HT_TC_MISSING;
  }
  if (half_flag != expected_half) {
    return MUX_DMA_PHASE_REJECT_HT_TC_ORDER;
  }
  if (fault_pending) {
    return MUX_DMA_PHASE_REJECT_FAULT_PENDING;
  }
  if (!progressed) {
    return MUX_DMA_PHASE_REJECT_NO_HDT;
  }
  return MUX_DMA_PHASE_REJECT_NONE;
}

void mux_dma_early_decide(const mux_dma_early_input_t *input,
                          mux_dma_early_decision_t *decision) {
  if (input == NULL || input->config == NULL || !input->config->valid ||
      input->attempts == NULL || input->flags_after == NULL) {
    decision->action = MUX_DMA_EARLY_FORBIDDEN_GLOBAL;
    decision->primary_cause = MUX_DMA_EARLY_CAUSE_NONE;
    decision->cause_bits = MUX_DMA_EARLY_BIT_GLOBAL;
    decision->detail_reason = MUX_DMA_PHASE_REJECT_CONFIG;
    decision->stable_attempt = UINT32_MAX;
    decision->deadline_exceeded_during = false;
    return;
  }
  mux_dma_early_decide_core(
      input->boundary, input->config->period_n,
      input->config->one_step_max_cycles,
      mux_dma_early_entry_global_reason(
          input->half_flag, input->full_flag, input->expected_half,
          input->progressed, input->dma1_error, input->dma2_error,
          input->fault_pending),
      input->attempts, input->flags_after, input->attempt_count,
      input->route_stopped_or_reconfigured ||
          input->start_serial_changed,
      input->now_cycle - input->first_t0_cycle, decision);
}

void mux_dma_early_state_init(mux_dma_early_state_t *state,
                              const mux_dma_phase_config_t *config,
                              uint32_t boundary, bool half_flag,
                              bool full_flag, bool expected_half,
                              bool progressed, bool dma1_error,
                              bool dma2_error, bool fault_pending) {
  state->boundary = boundary;
  state->valid = config != NULL && config->valid;
  state->period_n = state->valid ? config->period_n : 0u;
  state->one_step_max_cycles =
      state->valid ? config->one_step_max_cycles : 0u;
  state->global_reason = mux_dma_early_entry_global_reason(
      half_flag, full_flag, expected_half, progressed, dma1_error,
      dma2_error, fault_pending);
}

void mux_dma_early_decide_fast(const mux_dma_early_state_t *state,
                               const mux_dma_ext_attempt_t *attempts,
                               const uint32_t *flags_after,
                               uint32_t attempt_count,
                               bool route_stopped_or_serial_changed,
                               uint32_t now_elapsed_cycles,
                               mux_dma_early_decision_t *decision) {
  if (state == NULL || !state->valid || attempts == NULL ||
      flags_after == NULL) {
    decision->action = MUX_DMA_EARLY_FORBIDDEN_GLOBAL;
    decision->primary_cause = MUX_DMA_EARLY_CAUSE_NONE;
    decision->cause_bits = MUX_DMA_EARLY_BIT_GLOBAL;
    decision->detail_reason = MUX_DMA_PHASE_REJECT_CONFIG;
    decision->stable_attempt = UINT32_MAX;
    decision->deadline_exceeded_during = false;
    return;
  }
  mux_dma_early_decide_core(state->boundary, state->period_n,
                            state->one_step_max_cycles,
                            state->global_reason, attempts, flags_after,
                            attempt_count,
                            route_stopped_or_serial_changed,
                            now_elapsed_cycles, decision);
}


static uint32_t mux_dma_phase_retry_category(uint32_t reason) {
  switch (reason) {
  case MUX_DMA_PHASE_REJECT_GPIO_UNSTABLE:
    return 0u;
  case MUX_DMA_PHASE_REJECT_ADC_UNSTABLE:
    return 1u;
  case MUX_DMA_PHASE_REJECT_CNT_INVALID:
    return 2u;
  case MUX_DMA_PHASE_REJECT_TIME_LIMIT:
    return 3u;
  case MUX_DMA_PHASE_REJECT_ADC_RANGE:
  case MUX_DMA_PHASE_REJECT_GPIO_RANGE:
  case MUX_DMA_PHASE_REJECT_ODT_MISMATCH:
  case MUX_DMA_PHASE_REJECT_TIMER_PHASE:
    return 4u; // coherent phase mismatch
  case MUX_DMA_PHASE_REJECT_NEW_COMPLETION:
  case MUX_DMA_PHASE_REJECT_DMA1_ERROR:
  case MUX_DMA_PHASE_REJECT_DMA2_ERROR:
  case MUX_DMA_PHASE_REJECT_HT_TC_BOTH:
  case MUX_DMA_PHASE_REJECT_HT_TC_MISSING:
  case MUX_DMA_PHASE_REJECT_HT_TC_ORDER:
  case MUX_DMA_PHASE_REJECT_FAULT_PENDING:
  case MUX_DMA_PHASE_REJECT_NO_HDT:
  case MUX_DMA_PHASE_REJECT_ROUTE_STOPPED:
    return 5u; // whole-interrupt
  case MUX_DMA_PHASE_REJECT_ADDITIONAL_OBSERVATION:
    return 6u;
  default:
    return 7u; // one-step extra conditions / other
  }
}

static void mux_dma_phase_fill_block(uint32_t block[MUX_DMA_PHASE_BLOCK_FIELDS],
                                     const mux_dma_phase_note_t *note) {
  const mux_dma_phase_context_t *context = note->context;
  const mux_dma_phase_selection_t *selection = note->selection;
  // B1.3: every field assigned below (no memset on the ISR path);
  // unobserved groups keep the same zero the memset produced.
  block[0] = 0u;
  block[1] = 0u;
  block[2] = 0u;
  if (note->legacy_verdict != NULL) {
    block[0] = note->legacy_verdict->fault_reason;
    block[1] = note->legacy_verdict->detail_reason;
    block[2] = note->legacy_verdict->fail_mask;
  }
  block[3] = selection->classification;
  block[4] = selection->reject_reason;
  const uint32_t focus = selection->selected_valid
                             ? selection->selected_attempt
                             : (selection->candidate_valid
                                    ? selection->candidate_attempt
                                    : (selection->observed_valid
                                           ? selection->observed_attempt
                                           : UINT32_MAX));
  block[5] = focus;
  block[6] = context->attempt_count;
  block[7] = context->half_flag ? MUX_DMA_HALF_HALFWORDS
                                : MUX_DMA_FRAME_HALFWORDS;
  block[8] = context->half_flag ? 1u : 0u;
  block[9] = context->start_serial;
  block[10] = note->entry_cycle;
  block[11] = 0u;
  block[12] = 0u;
  block[13] = 0u;
  block[14] = 0u;
  if (context->prev_valid && context->prev_time_valid) {
    block[11] = context->prev_t0_cycle;
    block[12] = context->prev_t1_cycle;
  }
  if (context->prev_valid && context->prev_position_valid) {
    block[13] = context->prev_cnt_after;
    block[14] = (uint32_t)context->prev_position;
  }
  block[15] = 0u;
  block[16] = 0u;
  block[17] = 0u;
  block[22] = 0u;
  block[23] = 0u;
  if (focus != UINT32_MAX && note->attempts != NULL) {
    const mux_dma_phase_attempt_t *attempt = &note->attempts[focus];
    block[15] = attempt->t0_cycle;
    block[16] = attempt->t1_cycle;
    block[17] = attempt->cnt_after;
    block[22] = attempt->flags_before;
    block[23] = attempt->flags_after;
  }
  block[18] = (uint32_t)selection->position;
  block[19] = 0u;
  block[20] = 0u;
  block[21] = 0u;
  if (selection->continuity_values_valid) {
    block[19] = (uint32_t)selection->expected_elapsed_ticks;
    block[20] = (uint32_t)selection->allowed_lo_ticks;
    block[21] = (uint32_t)selection->allowed_hi_ticks;
  } else if (selection->continuity_status ==
             MUX_DMA_PHASE_CONTINUITY_UNKNOWN) {
    block[19] = (uint32_t)selection->expected_elapsed_ticks;
  }
}

// B1.2 retry accounting.  Runs inside the aggregate section of
// mux_dma_phase_note_comparison.  Requested is defined by the
// pre-extra comparison rejection alone (ADC/GPIO unstable or CNT
// invalid), independent of the legacy verdict and of attempt slots;
// recovery requires pre reject + post accept + an extra attempt
// actually selected + no global anomaly.  Identities (checked in C
// at assembly and again in Python):
//   requested = executed + sum(skipped_*)
//   executed = recovered + unresolved
//   executed <= attempts <= 2 * executed
//   recovered = recovered_normal + recovered_step0 + recovered_one_step
//   post_old_only = old_only_accept (normal record)
//   ext additional executed = executed + unexpected_extra
// pre_old_only - post_old_only is deliberately NOT forced to equal
// recovered (the legacy verdict can differ between the two sides).
static void mux_dma_phase_fill_evidence(
    uint32_t block[MUX_DMA_PHASE_RETRY_EVIDENCE_FIELDS],
    const mux_dma_phase_note_t *note, uint32_t main_cause) {
  const mux_dma_phase_context_t *context = note->context;
  const mux_dma_phase_selection_t *pre = note->pre_selection;
  const mux_dma_phase_selection_t *post = note->selection;
  // B1.3: no memset; header fields are assigned below and unused
  // attempt slots are zeroed explicitly (valid_mask keeps them
  // null on readout, exactly as before).
  const uint32_t count =
      context->attempt_count < 3u ? context->attempt_count : 3u;
  block[0] = 1u; // valid
  block[1] = context->half_flag ? 1u : 0u;
  block[2] = context->start_serial;
  block[3] = note->legacy_count;
  block[4] = count;
  block[5] = pre != NULL ? pre->reject_reason
                         : MUX_DMA_PHASE_REJECT_NONE;
  block[6] = post->reject_reason;
  block[7] = post->classification;
  block[8] = main_cause;
  block[9] = note->early_cause_bits;
  block[10] = note->decision_delta_cycles;
  block[11] = note->extra_start_delta_cycles;
  block[12] = UINT32_MAX;
  uint32_t mask = 0u;
  for (uint32_t i = 0u; i < 13u; i++) {
    if (block[i] != UINT32_MAX) {
      mask |= 1u << i;
    }
  }
  if (count > 0u && note->attempts != NULL) {
    const uint32_t first_t0 = note->attempts[0].t0_cycle;
    block[12] = note->attempts[count - 1u].t1_cycle - first_t0;
    mask |= 1u << 12;
    for (uint32_t i = 0u; i < count; i++) {
      const mux_dma_phase_attempt_t *attempt = &note->attempts[i];
      uint32_t *dst = &block[14u + i * MUX_DMA_PHASE_RETRY_EVIDENCE_ATTEMPT_FIELDS];
      dst[0] = attempt->t0_cycle - first_t0;
      dst[1] = attempt->t1_cycle - first_t0;
      dst[2] = attempt->adc_before;
      dst[3] = attempt->adc_after;
      dst[4] = attempt->gpio_before;
      dst[5] = attempt->gpio_after;
      dst[6] = attempt->cnt_before;
      dst[7] = attempt->cnt_after;
      dst[8] = attempt->odt;
      dst[9] = attempt->flags_before;
      dst[10] = attempt->flags_after;
      mask |= 1u << (14u + i);
    }
  }
  for (uint32_t i = note->attempts != NULL ? count : 0u; i < 3u; i++) {
    uint32_t *dst =
        &block[14u + i * MUX_DMA_PHASE_RETRY_EVIDENCE_ATTEMPT_FIELDS];
    for (uint32_t j = 0u;
         j < MUX_DMA_PHASE_RETRY_EVIDENCE_ATTEMPT_FIELDS; j++) {
      dst[j] = 0u;
    }
  }
  block[13] = mask;
}

static void mux_dma_phase_note_retry(mux_dma_state_t *state,
                                     const mux_dma_phase_note_t *note) {
  if (!note->comparison_retry_enabled || !note->legacy_known) {
    return;
  }
  if (note->pre_selection == NULL) {
    // No pre-extra evaluation recorded: an extra attempt here can
    // only be accounted as unexpected, keeping the ext identity.
    if (note->additional_observation_attempts > 0u) {
      state->phase_retry_unexpected_extra++;
    }
    return;
  }
  const mux_dma_phase_selection_t *pre = note->pre_selection;
  const mux_dma_phase_selection_t *post = note->selection;
  const uint32_t extra = note->additional_observation_attempts;

  // Timing maxima (comparison build only; unobtained = UINT32_MAX).
  if (note->entry_to_t0_cycles != UINT32_MAX &&
      note->entry_to_t0_cycles >
          state->phase_retry_entry_to_t0_max_cycles) {
    state->phase_retry_entry_to_t0_max_cycles = note->entry_to_t0_cycles;
  }
  if (note->t0_to_first_gpio_cycles != UINT32_MAX &&
      note->t0_to_first_gpio_cycles >
          state->phase_retry_t0_to_first_gpio_max_cycles) {
    state->phase_retry_t0_to_first_gpio_max_cycles =
        note->t0_to_first_gpio_cycles;
  }
  if (note->first_t1_to_decision_cycles != UINT32_MAX &&
      note->first_t1_to_decision_cycles >
          state->phase_retry_first_t1_to_decision_max_cycles) {
    state->phase_retry_first_t1_to_decision_max_cycles =
        note->first_t1_to_decision_cycles;
  }
  if (note->attempts != NULL && note->context->attempt_count > 0u) {
    const uint32_t count = note->context->attempt_count < 3u
                               ? note->context->attempt_count
                               : 3u;
    const uint32_t span = note->attempts[count - 1u].t1_cycle -
                          note->attempts[0].t0_cycle;
    if (span > state->phase_retry_first_t0_to_final_t1_max_cycles) {
      state->phase_retry_first_t0_to_final_t1_max_cycles = span;
    }
  }

  if (note->legacy_accepted && !pre->accepted) {
    state->phase_pre_old_only++;
    if (pre->reject_reason < MUX_DMA_PHASE_REJECT_COUNT) {
      state->phase_pre_old_only_reject_counts[pre->reject_reason]++;
    }
  }
  if (note->legacy_accepted && !post->accepted) {
    state->phase_post_old_only++;
    if (post->reject_reason < MUX_DMA_PHASE_REJECT_COUNT) {
      state->phase_post_old_only_reject_counts[post->reject_reason]++;
    }
  }

  const bool requested =
      !pre->accepted &&
      (pre->reject_reason == MUX_DMA_PHASE_REJECT_ADC_UNSTABLE ||
       pre->reject_reason == MUX_DMA_PHASE_REJECT_GPIO_UNSTABLE ||
       pre->reject_reason == MUX_DMA_PHASE_REJECT_CNT_INVALID);
  if (!requested) {
    if (extra > 0u) {
      // Early extra ran but the strict pre evaluation did not
      // request it; expected to stay 0.
      state->phase_retry_unexpected_extra++;
    }
    return;
  }
  state->phase_retry_requested++;
  if (extra == 0u) {
    uint32_t main_cause = MUX_DMA_RETRY_MAIN_OTHER;
    switch (note->early_action) {
    case MUX_DMA_EARLY_FORBIDDEN_GLOBAL:
      state->phase_retry_skipped_global++;
      main_cause = MUX_DMA_RETRY_MAIN_GLOBAL;
      break;
    case MUX_DMA_EARLY_NOT_REOBSERVABLE:
      state->phase_retry_skipped_not_reobservable++;
      main_cause = MUX_DMA_RETRY_MAIN_NOT_REOBSERVABLE;
      break;
    case MUX_DMA_EARLY_STOP_STABLE:
      state->phase_retry_skipped_stable++;
      main_cause = MUX_DMA_RETRY_MAIN_STABLE;
      break;
    case MUX_DMA_EARLY_CAP:
      state->phase_retry_skipped_cap++;
      main_cause = MUX_DMA_RETRY_MAIN_CAP;
      break;
    case MUX_DMA_EARLY_DEADLINE_BEFORE_START:
      state->phase_retry_skipped_deadline_before_start++;
      main_cause = MUX_DMA_RETRY_MAIN_DEADLINE_BEFORE_START;
      break;
    default:
      state->phase_retry_skipped_other++;
      if (!state->phase_retry_skipped_other_detail_valid) {
        state->phase_retry_skipped_other_detail =
            note->early_detail_reason;
        state->phase_retry_skipped_other_detail_valid = true;
      }
      break;
    }
    if (!state->phase_first_skipped_valid) {
      mux_dma_phase_fill_evidence(state->phase_first_skipped_block, note,
                                  main_cause);
      state->phase_first_skipped_valid = true;
    }
    return;
  }

  state->phase_retry_executed++;
  state->phase_retry_attempts += extra;
  const bool recovered =
      post->accepted && post->selected_valid &&
      post->selected_attempt >= note->legacy_count &&
      !post->global_reject;
  if (recovered) {
    state->phase_retry_recovered++;
    if (post->classification == MUX_DMA_PHASE_CLASS_STEP0_COMPLETE) {
      state->phase_retry_recovered_step0++;
    } else if (post->classification == MUX_DMA_PHASE_CLASS_ONE_STEP) {
      state->phase_retry_recovered_one_step++;
    } else {
      state->phase_retry_recovered_normal++;
    }
    if (!state->phase_first_recovered_valid) {
      mux_dma_phase_fill_evidence(state->phase_first_recovered_block,
                                  note, MUX_DMA_RETRY_MAIN_NONE);
      state->phase_first_recovered_valid = true;
    }
    return;
  }

  state->phase_retry_unresolved++;
  // Main-cause priority: global, deadline during read, deadline
  // before next start, stable reject, attempt cap, other.
  uint32_t main_cause = MUX_DMA_RETRY_MAIN_OTHER;
  const bool deadline_during =
      (note->early_cause_bits & MUX_DMA_EARLY_BIT_TIME_LIMIT) != 0u ||
      post->reject_reason == MUX_DMA_PHASE_REJECT_TIME_LIMIT;
  if (post->global_reject ||
      note->early_action == MUX_DMA_EARLY_FORBIDDEN_GLOBAL) {
    state->phase_retry_unresolved_global++;
    main_cause = MUX_DMA_RETRY_MAIN_GLOBAL;
  } else if (deadline_during) {
    state->phase_retry_unresolved_deadline_during++;
    main_cause = MUX_DMA_RETRY_MAIN_DEADLINE_DURING;
  } else if (note->early_action == MUX_DMA_EARLY_DEADLINE_BEFORE_START ||
             (note->early_cause_bits &
              MUX_DMA_EARLY_BIT_DEADLINE_BEFORE_START) != 0u) {
    // Fix1 P1: before-start expiry (its own cause bit) is never
    // counted through the during-read TIME_LIMIT bit above.
    state->phase_retry_unresolved_deadline_next_start++;
    main_cause = MUX_DMA_RETRY_MAIN_DEADLINE_NEXT_START;
  } else if (note->early_action == MUX_DMA_EARLY_STOP_STABLE ||
             post->observed_valid) {
    // A coherent (stable) attempt decided the rejection, including
    // candidate continuity rejections; never waited out further.
    state->phase_retry_unresolved_stable_reject++;
    main_cause = MUX_DMA_RETRY_MAIN_STABLE_REJECT;
  } else if (note->early_action == MUX_DMA_EARLY_CAP ||
             note->context->attempt_count >= 3u) {
    state->phase_retry_unresolved_cap++;
    main_cause = MUX_DMA_RETRY_MAIN_CAP;
  } else {
    state->phase_retry_unresolved_other++;
  }
  if (!state->phase_first_unresolved_valid) {
    mux_dma_phase_fill_evidence(state->phase_first_unresolved_block, note,
                                main_cause);
    state->phase_first_unresolved_valid = true;
  }
}

// B1.3 retry-follow association.  Runs inside the aggregate
// section of mux_dma_phase_note_comparison: first classify this
// interrupt as the follow of the previous re-observation ISR (if
// armed and still the same reset_id / start_serial), then stage
// this interrupt itself as a pending retry when it re-observed.
// Timing completion (interval, entry-to-GPIO, previous ISR cycles)
// happens in mux_dma_phase_note_isr_time, the first point where
// those values exist.  Association is correlation evidence only.
static void mux_dma_phase_note_follow(mux_dma_state_t *state,
                                      const mux_dma_phase_note_t *note) {
  if (state->phase_follow_armed) {
    state->phase_follow_armed = false;
    if (note->context->start_serial == state->phase_follow_start_serial &&
        state->reset_id == state->phase_follow_reset_id) {
      state->phase_retry_follow_count++;
      state->phase_follow_classified = true;
      state->phase_follow_classified_prev_isr_cycles =
          state->phase_follow_prev_isr_cycles;
      state->phase_follow_fault = note->outcome_fault;
      if (note->outcome_fault) {
        state->phase_retry_follow_fault_count++;
        const uint32_t detail = note->legacy_verdict != NULL
                                    ? note->legacy_verdict->detail_reason
                                    : MUX_DMA_DETAIL_NONE;
        const uint32_t phase_reject = note->selection->reject_reason;
        if (detail == MUX_DMA_DETAIL_GPIO_RANGE ||
            phase_reject == MUX_DMA_PHASE_REJECT_GPIO_RANGE) {
          state->phase_retry_follow_gpio_range++;
        }
        if (detail == MUX_DMA_DETAIL_ADC_RANGE ||
            phase_reject == MUX_DMA_PHASE_REJECT_ADC_RANGE) {
          state->phase_retry_follow_adc_range++;
        }
        if (detail == MUX_DMA_DETAIL_HT_TC_ORDER ||
            detail == MUX_DMA_DETAIL_HT_TC_BOTH ||
            detail == MUX_DMA_DETAIL_HT_TC_MISSING ||
            phase_reject == MUX_DMA_PHASE_REJECT_HT_TC_ORDER ||
            phase_reject == MUX_DMA_PHASE_REJECT_HT_TC_BOTH ||
            phase_reject == MUX_DMA_PHASE_REJECT_HT_TC_MISSING) {
          state->phase_retry_follow_order++;
        }
        if (!state->phase_first_follow_fault_valid) {
          uint32_t *block = state->phase_first_follow_fault_block;
          for (uint32_t i = 0u;
               i < MUX_DMA_PHASE_B13_FOLLOW_BLOCK_FIELDS; i++) {
            block[i] = 0u;
          }
          block[0] = 1u; // valid
          block[1] = state->phase_follow_start_serial;
          block[2] = state->phase_follow_reset_id;
          block[3] = state->phase_follow_prev_entry_cycle;
          block[4] = state->phase_follow_prev_isr_cycles;
          block[5] = state->phase_follow_prev_half_flag;
          block[6] = state->phase_follow_prev_extra_attempts;
          block[7] = state->phase_follow_prev_early_cause_bits;
          block[8] = state->phase_follow_prev_decision_delta;
          block[9] = state->phase_follow_prev_extra_start_delta;
          block[10] = state->phase_follow_prev_legacy_accepted;
          block[11] = state->phase_follow_prev_post_reject_reason;
          block[12] = note->entry_cycle;
          // block[13] interval / block[14] entry-to-GPIO are
          // completed by note_isr_time of this same interrupt.
          block[15] = note->context->half_flag ? 1u : 0u;
          block[16] = note->legacy_verdict != NULL
                          ? note->legacy_verdict->fault_reason
                          : 0u;
          block[17] = detail;
          block[18] = phase_reject;
          block[19] = note->outcome_fault ? 1u : 0u;
          const uint32_t count = note->context->attempt_count < 3u
                                     ? note->context->attempt_count
                                     : 3u;
          block[20] = count;
          uint32_t mask = 0x1FFFu; // fields 0..12 obtained
          mask |= (1u << 15) | (1u << 18) | (1u << 19) | (1u << 20);
          if (note->legacy_verdict != NULL) {
            mask |= (1u << 16) | (1u << 17);
          }
          if (count > 0u && note->attempts != NULL) {
            const mux_dma_phase_attempt_t *attempt = &note->attempts[0];
            block[21] = attempt->adc_before;
            block[22] = attempt->gpio_before;
            block[23] = attempt->gpio_after;
            block[24] = attempt->odt;
            block[25] = attempt->cnt_after;
            block[26] = attempt->flags_after;
            mask |= 0x3Fu << 21; // fields 21..26
          }
          block[27] = mask;
          state->phase_first_follow_fault_valid = true;
          state->phase_follow_first_pair_open = true;
        }
      }
    }
    // A serial / reset change breaks the association silently:
    // the interrupt is not counted as a follow at all.
  }
  if (note->comparison_retry_enabled && note->legacy_known &&
      note->additional_observation_attempts > 0u) {
    state->phase_follow_pending = true;
    state->phase_follow_start_serial = note->context->start_serial;
    state->phase_follow_reset_id = state->reset_id;
    state->phase_follow_prev_entry_cycle = note->entry_cycle;
    state->phase_follow_prev_isr_cycles = 0u;
    state->phase_follow_prev_half_flag =
        note->context->half_flag ? 1u : 0u;
    state->phase_follow_prev_extra_attempts =
        note->additional_observation_attempts;
    state->phase_follow_prev_early_cause_bits = note->early_cause_bits;
    state->phase_follow_prev_decision_delta = note->decision_delta_cycles;
    state->phase_follow_prev_extra_start_delta =
        note->extra_start_delta_cycles;
    state->phase_follow_prev_legacy_accepted =
        note->legacy_accepted ? 1u : 0u;
    state->phase_follow_prev_post_reject_reason =
        note->selection->reject_reason;
  }
}

bool mux_dma_phase_profile_finalize(
    mux_dma_phase_profile_sample_t *sample,
    uint32_t profile_total_cycles) {
  if (sample == NULL) {
    return false;
  }
  uint64_t accounted = 0u;
  for (uint32_t i = 0u; i < MUX_DMA_PROFILE_T11_OTHER; i++) {
    if ((sample->segment_valid_mask & (1u << i)) != 0u) {
      accounted += sample->segments[i];
    }
  }
  sample->accounted_cycles =
      accounted > UINT32_MAX ? UINT32_MAX : (uint32_t)accounted;
  sample->total_cycles = profile_total_cycles;
  sample->over_accounted = accounted > profile_total_cycles;
  if (sample->over_accounted) {
    // Detectable anomaly, never a clamped residual: T11 stays
    // invalid and note_profile excludes the whole sample.
    sample->segment_valid_mask &= ~(1u << MUX_DMA_PROFILE_T11_OTHER);
    sample->segments[MUX_DMA_PROFILE_T11_OTHER] = 0u;
    return false;
  }
  sample->segments[MUX_DMA_PROFILE_T11_OTHER] =
      profile_total_cycles - (uint32_t)accounted;
  sample->segment_valid_mask |= 1u << MUX_DMA_PROFILE_T11_OTHER;
  return true;
}

uint32_t mux_dma_phase_isr_elapsed_cycles(uint32_t entry_cycle,
                                          uint32_t exit_cycle) {
  return exit_cycle - entry_cycle;
}

bool mux_dma_phase_isr_over_period(uint32_t isr_elapsed_cycles) {
  // One frame period at the proven configuration (8 * 1944).
  return isr_elapsed_cycles >=
         MUX_DMA_STEPS * MUX_DMA_PHASE_PROVEN_PERIOD_N;
}

void mux_dma_phase_note_profile(
    const mux_dma_phase_profile_sample_t *sample) {
  if (sample == NULL) {
    return;
  }
  // Re-derive the accounting here as well so a directly supplied
  // over-accounted sample (host tests, future callers) is caught
  // even without a prior finalize.
  uint64_t accounted = 0u;
  for (uint32_t i = 0u; i < MUX_DMA_PROFILE_T11_OTHER; i++) {
    if ((sample->segment_valid_mask & (1u << i)) != 0u) {
      accounted += sample->segments[i];
    }
  }
  mux_dma_state_t *state = &mux_dma_state;
  mux_dma_phase_agg_begin();
  if (sample->over_accounted || accounted > sample->total_cycles) {
    state->phase_profile_anomaly_count++;
    mux_dma_phase_agg_end();
    return;
  }
  state->phase_profile_isr_count++;
  for (uint32_t i = 0u; i < MUX_DMA_PROFILE_SEGMENT_COUNT; i++) {
    if ((sample->segment_valid_mask & (1u << i)) == 0u) {
      continue;
    }
    const uint32_t cycles = sample->segments[i];
    state->phase_profile_segment_count[i]++;
    if (cycles > state->phase_profile_segment_max[i]) {
      state->phase_profile_segment_max[i] = cycles;
    }
    state->phase_profile_segment_cumulative[i] += cycles;
  }
  if (sample->extra_attempt_count > 0u) {
    state->phase_profile_extra_attempt_total_count +=
        sample->extra_attempt_count;
    if (sample->extra_attempt_max_cycles != UINT32_MAX &&
        sample->extra_attempt_max_cycles >
            state->phase_profile_extra_attempt_max_cycles) {
      state->phase_profile_extra_attempt_max_cycles =
          sample->extra_attempt_max_cycles;
    }
  }
  if (sample->total_cycles > state->phase_profile_max_isr_total_cycles) {
    state->phase_profile_max_isr_total_cycles = sample->total_cycles;
    state->phase_profile_at_max_mask = sample->segment_valid_mask;
    for (uint32_t i = 0u; i < MUX_DMA_PROFILE_SEGMENT_COUNT; i++) {
      state->phase_profile_at_max_isr[i] =
          (sample->segment_valid_mask & (1u << i)) != 0u
              ? sample->segments[i]
              : 0u;
    }
  }
  mux_dma_phase_agg_end();
}

void mux_dma_phase_note_comparison(const mux_dma_phase_note_t *note) {
  if (note == NULL || note->context == NULL || note->selection == NULL) {
    return;
  }
  mux_dma_state_t *state = &mux_dma_state;
  const mux_dma_phase_selection_t *selection = note->selection;
  mux_dma_phase_agg_begin();
  state->phase_total_comparisons++;
  if (note->legacy_known) {
    if (note->legacy_accepted && selection->accepted) {
      state->phase_both_accept++;
    } else if (!note->legacy_accepted && !selection->accepted) {
      state->phase_both_reject++;
    } else if (note->legacy_accepted) {
      state->phase_old_only_accept++;
    } else {
      state->phase_new_only_accept++;
    }
    // A one-step phase candidate the legacy judgement rejected is a
    // mismatch worth keeping even when continuity is still unknown
    // and the new judgement therefore also rejects.
    if ((note->legacy_accepted != selection->accepted ||
         (selection->phase_candidate && !note->legacy_accepted)) &&
        !state->phase_first_mismatch_valid) {
      mux_dma_phase_fill_block(state->phase_first_mismatch_block, note);
      state->phase_first_mismatch_valid = true;
    }
  }
  if (selection->additional_observation_needed) {
    state->phase_additional_observation_needed++;
  }
  if (selection->accepted &&
      (selection->classification == MUX_DMA_PHASE_CLASS_NORMAL_PRE ||
       selection->classification == MUX_DMA_PHASE_CLASS_NORMAL_POST)) {
    state->phase_normal_selected++;
  }
  // Frozen table keeps its one-step-only meaning; B1.1 per-kind
  // counters live in the extension aggregate.
  if (selection->candidate_valid &&
      selection->candidate_classification ==
          MUX_DMA_PHASE_CLASS_ONE_STEP) {
    state->phase_one_step_candidates++;
    state->phase_one_step_continuity_confirmed +=
        selection->continuity_status ==
                MUX_DMA_PHASE_CONTINUITY_CONFIRMED
            ? 1u
            : 0u;
    state->phase_one_step_continuity_unknown +=
        selection->continuity_status == MUX_DMA_PHASE_CONTINUITY_UNKNOWN
            ? 1u
            : 0u;
    state->phase_one_step_continuity_mismatch +=
        selection->continuity_status == MUX_DMA_PHASE_CONTINUITY_MISMATCH
            ? 1u
            : 0u;
  }
  if (selection->candidate_valid &&
      selection->candidate_classification ==
          MUX_DMA_PHASE_CLASS_STEP0_COMPLETE) {
    state->phase_step0_candidates++;
    state->phase_step0_continuity_confirmed +=
        selection->continuity_status ==
                MUX_DMA_PHASE_CONTINUITY_CONFIRMED
            ? 1u
            : 0u;
    state->phase_step0_continuity_unknown +=
        selection->continuity_status == MUX_DMA_PHASE_CONTINUITY_UNKNOWN
            ? 1u
            : 0u;
    state->phase_step0_continuity_mismatch +=
        selection->continuity_status == MUX_DMA_PHASE_CONTINUITY_MISMATCH
            ? 1u
            : 0u;
    if (selection->boundary_crossed) {
      state->phase_step0_boundary_crossed++;
    }
    if (!state->phase_first_step0_valid) {
      mux_dma_phase_fill_block(state->phase_first_step0_block, note);
      state->phase_first_step0_valid = true;
    }
  }
  if (selection->accepted &&
      selection->classification == MUX_DMA_PHASE_CLASS_ONE_STEP) {
    state->phase_one_step_selected++;
  }
  if (selection->accepted &&
      selection->classification == MUX_DMA_PHASE_CLASS_STEP0_COMPLETE) {
    state->phase_step0_selected++;
  }
  if (note->additional_observation_attempts > 0u) {
    state->phase_additional_observation_executed++;
    state->phase_additional_observation_attempts +=
        note->additional_observation_attempts;
    if (note->additional_observation_recovered) {
      state->phase_additional_observation_recovered++;
    } else {
      state->phase_additional_observation_unconfirmed++;
    }
    if (note->additional_observation_cycles >
        state->phase_additional_observation_max_cycles) {
      state->phase_additional_observation_max_cycles =
          note->additional_observation_cycles;
    }
  }
  mux_dma_phase_note_retry(state, note);
  mux_dma_phase_note_follow(state, note);
  // Continuity is counted per candidate kind above only.  The
  // normal record's continuity_* fields mirror the ONE_STEP
  // counters at assembly time; STEP0_COMPLETE continuity must not
  // leak into them (Fix2 P0).
  if (selection->reject_reason ==
      MUX_DMA_PHASE_REJECT_CONSECUTIVE_ONE_STEP) {
    state->phase_consecutive_one_step_rejects++;
  }
  const uint32_t attempts = note->context->attempt_count < 3u
                                ? note->context->attempt_count
                                : 3u;
  for (uint32_t i = 0u; i < attempts; i++) {
    const uint32_t reason = selection->attempt_reject_reasons[i];
    if (reason != MUX_DMA_PHASE_REJECT_NONE &&
        !(selection->selected_valid && i == selection->selected_attempt)) {
      state->phase_retry_counts[mux_dma_phase_retry_category(reason)]++;
    }
  }
  if (!selection->accepted) {
    if (selection->reject_reason < MUX_DMA_PHASE_REJECT_COUNT) {
      state->phase_reject_reason_counts[selection->reject_reason]++;
    }
    mux_dma_phase_fill_block(state->phase_last_reject_block, note);
    state->phase_last_reject_valid = true;
    if (note->outcome_fault && !state->phase_first_fault_valid) {
      mux_dma_phase_fill_block(state->phase_first_fault_block, note);
      state->phase_first_fault_valid = true;
    }
  }
  mux_dma_phase_agg_end();
}

void mux_dma_phase_note_isr_time(uint32_t elapsed_cycles,
                                 uint32_t entry_to_first_gpio_cycles,
                                 uint32_t route, bool comparison_retry) {
  // Extension path counters keep the B1.1 collapse (retry ISRs in
  // COMPARISON_RETRY); the retry record separates route from the
  // re-observation axis.
  const uint32_t path = comparison_retry
                            ? MUX_DMA_PHASE_PATH_COMPARISON_RETRY
                            : route;
  mux_dma_phase_agg_begin();
  if (elapsed_cycles > mux_dma_state.phase_max_isr_cycles) {
    mux_dma_state.phase_max_isr_cycles = elapsed_cycles;
  }
  if (entry_to_first_gpio_cycles >
      mux_dma_state.phase_max_entry_to_first_gpio_cycles) {
    mux_dma_state.phase_max_entry_to_first_gpio_cycles =
        entry_to_first_gpio_cycles;
  }
  mux_dma_state.phase_entry_gpio_count++;
  mux_dma_state
      .phase_entry_gpio_buckets[mux_dma_phase_entry_gpio_bucket(
          entry_to_first_gpio_cycles)]++;
  if (path < MUX_DMA_PHASE_PATH_COUNT) {
    mux_dma_state.phase_path_counts[path]++;
    if (elapsed_cycles > mux_dma_state.phase_path_max_cycles[path]) {
      mux_dma_state.phase_path_max_cycles[path] = elapsed_cycles;
    }
    // Period budget on the ISR exit time (Fix1 F2), never on
    // the profile total alone.
    if (mux_dma_phase_isr_over_period(elapsed_cycles)) {
      mux_dma_state.phase_path_over_period[path]++;
    }
  }
  if (comparison_retry) {
    mux_dma_state.phase_retry_isr_count++;
    if (elapsed_cycles > mux_dma_state.phase_retry_isr_max_cycles) {
      mux_dma_state.phase_retry_isr_max_cycles = elapsed_cycles;
    }
  }
  if (entry_to_first_gpio_cycles > 1200u && route < 4u) {
    mux_dma_state.phase_entry_gpio_over1200_route[route]++;
  }
  // B1.3 retry-follow timing completion for this interrupt (it was
  // classified as a follow in note_comparison), then arm this
  // interrupt as the retry side when it re-observed.  One interrupt
  // can be both: completion uses the stored previous-ISR values
  // before the pending stage overwrites them.
  if (mux_dma_state.phase_follow_classified) {
    mux_dma_state.phase_follow_classified = false;
    if (mux_dma_state.phase_irq_interval_valid &&
        mux_dma_state.phase_irq_interval_last_cycles >
            mux_dma_state.phase_retry_follow_interval_max_cycles) {
      mux_dma_state.phase_retry_follow_interval_max_cycles =
          mux_dma_state.phase_irq_interval_last_cycles;
    }
    if (mux_dma_state.phase_follow_classified_prev_isr_cycles >
        mux_dma_state.phase_retry_follow_prev_isr_max_cycles) {
      mux_dma_state.phase_retry_follow_prev_isr_max_cycles =
          mux_dma_state.phase_follow_classified_prev_isr_cycles;
    }
    if (entry_to_first_gpio_cycles >
        mux_dma_state.phase_retry_follow_entry_to_gpio_max_cycles) {
      mux_dma_state.phase_retry_follow_entry_to_gpio_max_cycles =
          entry_to_first_gpio_cycles;
    }
    if (mux_dma_state.phase_follow_first_pair_open) {
      mux_dma_state.phase_follow_first_pair_open = false;
      uint32_t *block = mux_dma_state.phase_first_follow_fault_block;
      if (mux_dma_state.phase_irq_interval_valid) {
        block[13] = mux_dma_state.phase_irq_interval_last_cycles;
        block[27] |= 1u << 13;
      }
      block[14] = entry_to_first_gpio_cycles;
      block[27] |= 1u << 14;
    }
  }
  if (mux_dma_state.phase_follow_pending) {
    mux_dma_state.phase_follow_pending = false;
    mux_dma_state.phase_follow_prev_isr_cycles = elapsed_cycles;
    mux_dma_state.phase_follow_armed = true;
  }
  if (entry_to_first_gpio_cycles >
      mux_dma_state.phase_entry_gpio_max_example_cycles) {
    // Keep the worst example with its entry interval and the
    // command-execution state at that moment.  This value alone
    // does not identify a pre-entry interrupt wait or its source.
    mux_dma_state.phase_entry_gpio_max_example_cycles =
        entry_to_first_gpio_cycles;
    mux_dma_state.phase_entry_gpio_max_example_route = route;
    mux_dma_state.phase_entry_gpio_max_example_interval_cycles =
        mux_dma_state.phase_irq_interval_valid
            ? mux_dma_state.phase_irq_interval_last_cycles
            : UINT32_MAX;
    mux_dma_command_context_t cmd;
    mux_dma_command_context_snapshot(&cmd);
    mux_dma_state.phase_entry_gpio_max_example_cmd_id = cmd.id;
    mux_dma_state.phase_entry_gpio_max_example_cmd_op = cmd.op;
    mux_dma_state.phase_entry_gpio_max_example_cmd_page =
        cmd.page_valid ? cmd.page : UINT32_MAX;
    mux_dma_state.phase_entry_gpio_max_example_cmd_in_progress =
        cmd.in_progress ? 1u : 0u;
  }
  mux_dma_phase_agg_end();
}

void mux_dma_phase_note_entry_interval(uint32_t interval_cycles,
                                       uint32_t bucket) {
  mux_dma_state_t *state = &mux_dma_state;
  mux_dma_phase_agg_begin();
  if (!state->phase_irq_interval_valid ||
      interval_cycles < state->phase_irq_interval_min_cycles) {
    state->phase_irq_interval_min_cycles = interval_cycles;
  }
  if (!state->phase_irq_interval_valid ||
      interval_cycles > state->phase_irq_interval_max_cycles) {
    state->phase_irq_interval_max_cycles = interval_cycles;
  }
  state->phase_irq_interval_last_cycles = interval_cycles;
  state->phase_irq_interval_valid = true;
  if (bucket < 4u) {
    state->phase_irq_interval_buckets[bucket]++;
  }
  mux_dma_phase_agg_end();
}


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
  // old_* is the legacy judgement; on the B2 fault path the capture
  // fault reason is the phase judgement, so prefer the stored legacy
  // verdict when present.
  MUX_DMA_FE_SET(MUX_DMA_FE_OLD_FAULT_REASON,
                 capture->old_verdict_valid ? capture->old_fault_reason
                                            : capture->fault_reason);
  MUX_DMA_FE_SET(MUX_DMA_FE_OLD_DETAIL_REASON,
                 capture->old_verdict_valid ? capture->old_detail_reason
                                            : capture->detail_reason);
  MUX_DMA_FE_SET(MUX_DMA_FE_OLD_FAIL_MASK,
                 capture->old_verdict_valid ? capture->old_fail_mask
                                            : capture->fail_mask);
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
                      MUX_DMA_FEATURE_RESET | MUX_DMA_FEATURE_AUDIT |
                      MUX_DMA_FEATURE_PHASE_EXT | MUX_DMA_FEATURE_PHASE_RETRY |
                      MUX_DMA_FEATURE_PHASE_B13;
#if HMK_ADC_MUX_TIMER_DMA
  features |= MUX_DMA_FEATURE_MUX_DMA;
#endif
#if HMK_MUX_DMA_USB_DIAG
  features |= MUX_DMA_FEATURE_PHASE_DIAG1;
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

// Test-only injection point between the normal and extension
// assembly inside one op-8 read section.  Weak and undefined in
// firmware (NULL there); the native tests define it to prove an
// update injected mid-assembly retries both records instead of
// mixing generations.
__attribute__((weak)) void mux_dma_phase_snapshot_test_hook(void);

// Assemble the normal 596 B record.  Caller owns the read section
// (sequence check) and the common snapshot id; this function never
// commits a snapshot by itself.
static void mux_dma_phase_assemble_normal(mux_dma_state_t *state,
                                          uint32_t snapshot_id,
                                          uint32_t current_start_serial,
                                          uint32_t current_adc_start_path) {
  uint32_t *fields = state->phase_agg_fields;
  memset(fields, 0, sizeof(state->phase_agg_fields));
  #define MUX_DMA_FP_SET(index, value)                                           \
  do {                                                                       \
    fields[(index)] = (value);                                               \
    fields[MUX_DMA_FP_VALID_MASK_0 + (index) / 32u] |=                       \
        1u << ((index) % 32u);                                               \
  } while (0)
  MUX_DMA_FP_SET(MUX_DMA_FP_VERSION, MUX_DMA_PHASE_AGG_VERSION);
  MUX_DMA_FP_SET(MUX_DMA_FP_BYTE_LENGTH, MUX_DMA_PHASE_AGG_BYTES);
  MUX_DMA_FP_SET(MUX_DMA_FP_SNAPSHOT_ID, snapshot_id);
  MUX_DMA_FP_SET(MUX_DMA_FP_ALLOW_ONE_STEP,
                 HMK_MUX_DMA_ALLOW_ONE_STEP ? 1u : 0u);
  MUX_DMA_FP_SET(MUX_DMA_FP_LEGACY_COMPARISON_ACTIVE,
                 HMK_MUX_DMA_ALLOW_ONE_STEP ? 0u : 1u);
  MUX_DMA_FP_SET(MUX_DMA_FP_MODE, MUX_DMA_MODE);
  MUX_DMA_FP_SET(MUX_DMA_FP_TOTAL_COMPARISONS,
                 state->phase_total_comparisons);
  MUX_DMA_FP_SET(MUX_DMA_FP_BOTH_ACCEPT, state->phase_both_accept);
  MUX_DMA_FP_SET(MUX_DMA_FP_BOTH_REJECT, state->phase_both_reject);
  MUX_DMA_FP_SET(MUX_DMA_FP_OLD_ONLY_ACCEPT, state->phase_old_only_accept);
  MUX_DMA_FP_SET(MUX_DMA_FP_NEW_ONLY_ACCEPT, state->phase_new_only_accept);
  MUX_DMA_FP_SET(MUX_DMA_FP_ADDITIONAL_OBSERVATION_NEEDED,
                 state->phase_additional_observation_needed);
  MUX_DMA_FP_SET(MUX_DMA_FP_NORMAL_SELECTED, state->phase_normal_selected);
  MUX_DMA_FP_SET(MUX_DMA_FP_ONE_STEP_PHASE_CANDIDATES,
                 state->phase_one_step_candidates);
  MUX_DMA_FP_SET(MUX_DMA_FP_ONE_STEP_SELECTED,
                 state->phase_one_step_selected);
  MUX_DMA_FP_SET(MUX_DMA_FP_ONE_STEP_ADOPTED,
                 state->phase_one_step_adopted);
  // ONE_STEP-only, single source: the per-kind counters.
  MUX_DMA_FP_SET(MUX_DMA_FP_CONTINUITY_CONFIRMED,
                 state->phase_one_step_continuity_confirmed);
  MUX_DMA_FP_SET(MUX_DMA_FP_CONTINUITY_UNKNOWN,
                 state->phase_one_step_continuity_unknown);
  MUX_DMA_FP_SET(MUX_DMA_FP_CONTINUITY_MISMATCH,
                 state->phase_one_step_continuity_mismatch);
  MUX_DMA_FP_SET(MUX_DMA_FP_CONSECUTIVE_ONE_STEP_REJECTS,
                 state->phase_consecutive_one_step_rejects);
  MUX_DMA_FP_SET(MUX_DMA_FP_MAX_ISR_CYCLES, state->phase_max_isr_cycles);
  MUX_DMA_FP_SET(MUX_DMA_FP_MAX_ENTRY_TO_FIRST_GPIO_CYCLES,
                 state->phase_max_entry_to_first_gpio_cycles);
  if (state->phase_irq_interval_valid) {
    MUX_DMA_FP_SET(MUX_DMA_FP_IRQ_ENTRY_INTERVAL_MIN_CYCLES,
                   state->phase_irq_interval_min_cycles);
    MUX_DMA_FP_SET(MUX_DMA_FP_IRQ_ENTRY_INTERVAL_MAX_CYCLES,
                   state->phase_irq_interval_max_cycles);
    MUX_DMA_FP_SET(MUX_DMA_FP_IRQ_ENTRY_INTERVAL_LAST_CYCLES,
                   state->phase_irq_interval_last_cycles);
  }
  for (uint32_t i = 0u; i < 4u; i++) {
    MUX_DMA_FP_SET(MUX_DMA_FP_IRQ_ENTRY_INTERVAL_BUCKET0 + i,
                   state->phase_irq_interval_buckets[i]);
  }
  // irq_disable_max_cycles is not measured by this build: its valid
  // bit stays clear so the CLI reports "not measured", not zero.
  if (state->published_since_restart_valid) {
    MUX_DMA_FP_SET(MUX_DMA_FP_PUBLISHED_SINCE_RESTART,
                   state->published_since_restart_count);
  }
  MUX_DMA_FP_SET(MUX_DMA_FP_CURRENT_START_SERIAL, current_start_serial);
  MUX_DMA_FP_SET(MUX_DMA_FP_CURRENT_ADC_START_PATH,
                 current_adc_start_path);
  MUX_DMA_FP_SET(MUX_DMA_FP_FIRST_MISMATCH_VALID,
                 state->phase_first_mismatch_valid ? 1u : 0u);
  if (state->phase_first_mismatch_valid) {
    for (uint32_t i = 0u; i < MUX_DMA_PHASE_BLOCK_FIELDS; i++) {
      MUX_DMA_FP_SET(MUX_DMA_FP_FIRST_MISMATCH_BLOCK + i,
                     state->phase_first_mismatch_block[i]);
    }
  }
  MUX_DMA_FP_SET(MUX_DMA_FP_FIRST_PHASE_FAULT_VALID,
                 state->phase_first_fault_valid ? 1u : 0u);
  if (state->phase_first_fault_valid) {
    for (uint32_t i = 0u; i < MUX_DMA_PHASE_BLOCK_FIELDS; i++) {
      MUX_DMA_FP_SET(MUX_DMA_FP_FIRST_PHASE_FAULT_BLOCK + i,
                     state->phase_first_fault_block[i]);
    }
  }
  MUX_DMA_FP_SET(MUX_DMA_FP_LAST_REJECT_VALID,
                 state->phase_last_reject_valid ? 1u : 0u);
  if (state->phase_last_reject_valid) {
    for (uint32_t i = 0u; i < MUX_DMA_PHASE_BLOCK_FIELDS; i++) {
      MUX_DMA_FP_SET(MUX_DMA_FP_LAST_REJECT_BLOCK + i,
                     state->phase_last_reject_block[i]);
    }
  }
  for (uint32_t i = 0u; i < MUX_DMA_PHASE_RETRY_CATEGORIES; i++) {
    MUX_DMA_FP_SET(MUX_DMA_FP_RETRY_COUNTS + i,
                   state->phase_retry_counts[i]);
  }
  for (uint32_t i = 0u; i < MUX_DMA_PHASE_REJECT_COUNT; i++) {
    MUX_DMA_FP_SET(MUX_DMA_FP_REJECT_REASON_COUNTS + i,
                   state->phase_reject_reason_counts[i]);
  }
    for (uint32_t i = 0u; i < 5u; i++) {
    MUX_DMA_FP_SET(MUX_DMA_FP_VALID_MASK_0 + i,
                   fields[MUX_DMA_FP_VALID_MASK_0 + i]);
  }
  #undef MUX_DMA_FP_SET
  }

  // Assemble the extension 296 B record in the same read section and
  // under the same snapshot id as the normal record.
static void mux_dma_phase_assemble_ext(mux_dma_state_t *state,
                                       uint32_t snapshot_id) {
  uint32_t *fields = state->phase_ext_agg_fields;
  memset(fields, 0, sizeof(state->phase_ext_agg_fields));
#define MUX_DMA_PX_SET(index, value)                                           \
  do {                                                                       \
    fields[(index)] = (value);                                               \
    fields[MUX_DMA_PX_VALID_MASK_0 + (index) / 32u] |=                       \
        1u << ((index) % 32u);                                               \
  } while (0)
  MUX_DMA_PX_SET(MUX_DMA_PX_VERSION, MUX_DMA_PHASE_EXT_AGG_VERSION);
  MUX_DMA_PX_SET(MUX_DMA_PX_BYTE_LENGTH, MUX_DMA_PHASE_EXT_AGG_BYTES);
  MUX_DMA_PX_SET(MUX_DMA_PX_SNAPSHOT_ID, snapshot_id);
  MUX_DMA_PX_SET(MUX_DMA_PX_ALLOW_STEP0_COMPLETE,
                 HMK_MUX_DMA_ALLOW_STEP0_COMPLETE ? 1u : 0u);
  MUX_DMA_PX_SET(MUX_DMA_PX_COMPARISON_RETRY_ENABLED,
                 HMK_MUX_DMA_ALLOW_ONE_STEP ? 0u : 1u);
  MUX_DMA_PX_SET(MUX_DMA_PX_STEP0_CANDIDATES,
                 state->phase_step0_candidates);
  MUX_DMA_PX_SET(MUX_DMA_PX_STEP0_CONTINUITY_CONFIRMED,
                 state->phase_step0_continuity_confirmed);
  MUX_DMA_PX_SET(MUX_DMA_PX_STEP0_CONTINUITY_UNKNOWN,
                 state->phase_step0_continuity_unknown);
  MUX_DMA_PX_SET(MUX_DMA_PX_STEP0_CONTINUITY_MISMATCH,
                 state->phase_step0_continuity_mismatch);
  MUX_DMA_PX_SET(MUX_DMA_PX_STEP0_SELECTED, state->phase_step0_selected);
  MUX_DMA_PX_SET(MUX_DMA_PX_STEP0_ADOPTED, state->phase_step0_adopted);
  MUX_DMA_PX_SET(MUX_DMA_PX_STEP0_BOUNDARY_CROSSED,
                 state->phase_step0_boundary_crossed);
  MUX_DMA_PX_SET(MUX_DMA_PX_ONE_STEP_CANDIDATES,
                 state->phase_one_step_candidates);
  MUX_DMA_PX_SET(MUX_DMA_PX_ONE_STEP_CONTINUITY_CONFIRMED,
                 state->phase_one_step_continuity_confirmed);
  MUX_DMA_PX_SET(MUX_DMA_PX_ONE_STEP_CONTINUITY_UNKNOWN,
                 state->phase_one_step_continuity_unknown);
  MUX_DMA_PX_SET(MUX_DMA_PX_ONE_STEP_CONTINUITY_MISMATCH,
                 state->phase_one_step_continuity_mismatch);
  MUX_DMA_PX_SET(MUX_DMA_PX_ONE_STEP_SELECTED,
                 state->phase_one_step_selected);
  MUX_DMA_PX_SET(MUX_DMA_PX_ONE_STEP_ADOPTED,
                 state->phase_one_step_adopted);
  MUX_DMA_PX_SET(MUX_DMA_PX_ADDITIONAL_OBSERVATION_EXECUTED,
                 state->phase_additional_observation_executed);
  MUX_DMA_PX_SET(MUX_DMA_PX_ADDITIONAL_OBSERVATION_ATTEMPTS,
                 state->phase_additional_observation_attempts);
  MUX_DMA_PX_SET(MUX_DMA_PX_ADDITIONAL_OBSERVATION_RECOVERED,
                 state->phase_additional_observation_recovered);
  MUX_DMA_PX_SET(MUX_DMA_PX_ADDITIONAL_OBSERVATION_UNCONFIRMED,
                 state->phase_additional_observation_unconfirmed);
  MUX_DMA_PX_SET(MUX_DMA_PX_ADDITIONAL_OBSERVATION_MAX_CYCLES,
                 state->phase_additional_observation_max_cycles);
  MUX_DMA_PX_SET(MUX_DMA_PX_ENTRY_GPIO_COUNT,
                 state->phase_entry_gpio_count);
  MUX_DMA_PX_SET(MUX_DMA_PX_ENTRY_GPIO_MAX_CYCLES,
                 state->phase_max_entry_to_first_gpio_cycles);
  for (uint32_t i = 0u; i < MUX_DMA_PHASE_ENTRY_GPIO_BUCKETS; i++) {
    MUX_DMA_PX_SET(MUX_DMA_PX_ENTRY_GPIO_BUCKETS + i,
                   state->phase_entry_gpio_buckets[i]);
  }
  for (uint32_t i = 0u; i < MUX_DMA_PHASE_PATH_COUNT; i++) {
    MUX_DMA_PX_SET(MUX_DMA_PX_PATH_COUNTS + i,
                   state->phase_path_counts[i]);
    MUX_DMA_PX_SET(MUX_DMA_PX_PATH_MAX_CYCLES + i,
                   state->phase_path_max_cycles[i]);
    MUX_DMA_PX_SET(MUX_DMA_PX_PATH_OVER_PERIOD + i,
                   state->phase_path_over_period[i]);
  }
  MUX_DMA_PX_SET(MUX_DMA_PX_FIRST_STEP0_VALID,
                 state->phase_first_step0_valid ? 1u : 0u);
  if (state->phase_first_step0_valid) {
    for (uint32_t i = 0u; i < MUX_DMA_PHASE_BLOCK_FIELDS; i++) {
      MUX_DMA_PX_SET(MUX_DMA_PX_FIRST_STEP0_BLOCK + i,
                     state->phase_first_step0_block[i]);
    }
  }
  for (uint32_t i = 0u; i < 3u; i++) {
    MUX_DMA_PX_SET(MUX_DMA_PX_VALID_MASK_0 + i,
                   fields[MUX_DMA_PX_VALID_MASK_0 + i]);
  }
#undef MUX_DMA_PX_SET
}

// Assemble the B1.2 retry record in the same op-8 read section and
// under the same snapshot id as the normal and extension records.
// Identities are re-checked here from the raw counters (and again
// in Python); a mismatch sets identities_ok=0 instead of hiding.
static void mux_dma_phase_assemble_retry(mux_dma_state_t *state,
                                         uint32_t snapshot_id) {
  uint32_t *fields = state->phase_retry_agg_fields;
  memset(fields, 0, sizeof(state->phase_retry_agg_fields));
#define MUX_DMA_PR_SET(index, value)                                           \
  do {                                                                         \
    fields[(index)] = (value);                                                 \
    fields[MUX_DMA_PR_VALID_MASK_0 + (index) / 32u] |=                         \
        1u << ((index) % 32u);                                                 \
  } while (0)
  MUX_DMA_PR_SET(MUX_DMA_PR_VERSION, MUX_DMA_PHASE_RETRY_AGG_VERSION);
  MUX_DMA_PR_SET(MUX_DMA_PR_BYTE_LENGTH, MUX_DMA_PHASE_RETRY_AGG_BYTES);
  MUX_DMA_PR_SET(MUX_DMA_PR_SNAPSHOT_ID, snapshot_id);
  MUX_DMA_PR_SET(MUX_DMA_PR_ALLOW_ONE_STEP,
                 HMK_MUX_DMA_ALLOW_ONE_STEP ? 1u : 0u);
  MUX_DMA_PR_SET(MUX_DMA_PR_ALLOW_STEP0_COMPLETE,
                 HMK_MUX_DMA_ALLOW_STEP0_COMPLETE ? 1u : 0u);
  MUX_DMA_PR_SET(MUX_DMA_PR_COMPARISON_RETRY_ENABLED,
                 HMK_MUX_DMA_ALLOW_ONE_STEP ? 0u : 1u);
  MUX_DMA_PR_SET(MUX_DMA_PR_PRE_OLD_ONLY, state->phase_pre_old_only);
  MUX_DMA_PR_SET(MUX_DMA_PR_POST_OLD_ONLY, state->phase_post_old_only);
  for (uint32_t i = 0u; i < MUX_DMA_PHASE_REJECT_COUNT; i++) {
    MUX_DMA_PR_SET(MUX_DMA_PR_PRE_OLD_ONLY_REJECT_COUNTS + i,
                   state->phase_pre_old_only_reject_counts[i]);
    MUX_DMA_PR_SET(MUX_DMA_PR_POST_OLD_ONLY_REJECT_COUNTS + i,
                   state->phase_post_old_only_reject_counts[i]);
  }
  MUX_DMA_PR_SET(MUX_DMA_PR_REQUESTED, state->phase_retry_requested);
  MUX_DMA_PR_SET(MUX_DMA_PR_EXECUTED, state->phase_retry_executed);
  MUX_DMA_PR_SET(MUX_DMA_PR_ATTEMPTS, state->phase_retry_attempts);
  MUX_DMA_PR_SET(MUX_DMA_PR_SKIPPED_GLOBAL,
                 state->phase_retry_skipped_global);
  MUX_DMA_PR_SET(MUX_DMA_PR_SKIPPED_NOT_REOBSERVABLE,
                 state->phase_retry_skipped_not_reobservable);
  MUX_DMA_PR_SET(MUX_DMA_PR_SKIPPED_STABLE,
                 state->phase_retry_skipped_stable);
  MUX_DMA_PR_SET(MUX_DMA_PR_SKIPPED_CAP, state->phase_retry_skipped_cap);
  MUX_DMA_PR_SET(MUX_DMA_PR_SKIPPED_DEADLINE_BEFORE_START,
                 state->phase_retry_skipped_deadline_before_start);
  MUX_DMA_PR_SET(MUX_DMA_PR_SKIPPED_OTHER,
                 state->phase_retry_skipped_other);
  if (state->phase_retry_skipped_other_detail_valid) {
    MUX_DMA_PR_SET(MUX_DMA_PR_SKIPPED_OTHER_DETAIL,
                   state->phase_retry_skipped_other_detail);
  }
  MUX_DMA_PR_SET(MUX_DMA_PR_RECOVERED, state->phase_retry_recovered);
  MUX_DMA_PR_SET(MUX_DMA_PR_UNRESOLVED, state->phase_retry_unresolved);
  MUX_DMA_PR_SET(MUX_DMA_PR_UNRESOLVED_GLOBAL,
                 state->phase_retry_unresolved_global);
  MUX_DMA_PR_SET(MUX_DMA_PR_UNRESOLVED_DEADLINE_DURING,
                 state->phase_retry_unresolved_deadline_during);
  MUX_DMA_PR_SET(MUX_DMA_PR_UNRESOLVED_DEADLINE_NEXT_START,
                 state->phase_retry_unresolved_deadline_next_start);
  MUX_DMA_PR_SET(MUX_DMA_PR_UNRESOLVED_STABLE_REJECT,
                 state->phase_retry_unresolved_stable_reject);
  MUX_DMA_PR_SET(MUX_DMA_PR_UNRESOLVED_CAP,
                 state->phase_retry_unresolved_cap);
  MUX_DMA_PR_SET(MUX_DMA_PR_UNRESOLVED_OTHER,
                 state->phase_retry_unresolved_other);
  MUX_DMA_PR_SET(MUX_DMA_PR_UNEXPECTED_EXTRA,
                 state->phase_retry_unexpected_extra);
  MUX_DMA_PR_SET(MUX_DMA_PR_RECOVERED_NORMAL,
                 state->phase_retry_recovered_normal);
  MUX_DMA_PR_SET(MUX_DMA_PR_RECOVERED_STEP0,
                 state->phase_retry_recovered_step0);
  MUX_DMA_PR_SET(MUX_DMA_PR_RECOVERED_ONE_STEP,
                 state->phase_retry_recovered_one_step);
  const uint32_t skipped_sum =
      state->phase_retry_skipped_global +
      state->phase_retry_skipped_not_reobservable +
      state->phase_retry_skipped_stable + state->phase_retry_skipped_cap +
      state->phase_retry_skipped_deadline_before_start +
      state->phase_retry_skipped_other;
  const uint32_t unresolved_sum =
      state->phase_retry_unresolved_global +
      state->phase_retry_unresolved_deadline_during +
      state->phase_retry_unresolved_deadline_next_start +
      state->phase_retry_unresolved_stable_reject +
      state->phase_retry_unresolved_cap +
      state->phase_retry_unresolved_other;
  uint32_t pre_breakdown = 0u;
  uint32_t post_breakdown = 0u;
  for (uint32_t i = 0u; i < MUX_DMA_PHASE_REJECT_COUNT; i++) {
    pre_breakdown += state->phase_pre_old_only_reject_counts[i];
    post_breakdown += state->phase_post_old_only_reject_counts[i];
  }
  const bool identities_ok =
      state->phase_retry_requested ==
          state->phase_retry_executed + skipped_sum &&
      state->phase_retry_executed ==
          state->phase_retry_recovered + state->phase_retry_unresolved &&
      state->phase_retry_unresolved == unresolved_sum &&
      state->phase_retry_attempts >= state->phase_retry_executed &&
      state->phase_retry_attempts <= 2u * state->phase_retry_executed &&
      state->phase_retry_recovered ==
          state->phase_retry_recovered_normal +
              state->phase_retry_recovered_step0 +
              state->phase_retry_recovered_one_step &&
      pre_breakdown == state->phase_pre_old_only &&
      post_breakdown == state->phase_post_old_only &&
      // Cross-record identities hold in the comparison build; in
      // the B2 build the retry counters stay inert by design.
      (HMK_MUX_DMA_ALLOW_ONE_STEP ||
       (state->phase_post_old_only == state->phase_old_only_accept &&
        state->phase_additional_observation_executed ==
            state->phase_retry_executed +
                state->phase_retry_unexpected_extra));
  MUX_DMA_PR_SET(MUX_DMA_PR_IDENTITIES_OK, identities_ok ? 1u : 0u);
  MUX_DMA_PR_SET(MUX_DMA_PR_ENTRY_TO_T0_MAX_CYCLES,
                 state->phase_retry_entry_to_t0_max_cycles);
  MUX_DMA_PR_SET(MUX_DMA_PR_T0_TO_FIRST_GPIO_MAX_CYCLES,
                 state->phase_retry_t0_to_first_gpio_max_cycles);
  MUX_DMA_PR_SET(MUX_DMA_PR_FIRST_T1_TO_DECISION_MAX_CYCLES,
                 state->phase_retry_first_t1_to_decision_max_cycles);
  MUX_DMA_PR_SET(MUX_DMA_PR_FIRST_T0_TO_FINAL_T1_MAX_CYCLES,
                 state->phase_retry_first_t0_to_final_t1_max_cycles);
  MUX_DMA_PR_SET(MUX_DMA_PR_RETRY_ISR_COUNT, state->phase_retry_isr_count);
  MUX_DMA_PR_SET(MUX_DMA_PR_RETRY_ISR_MAX_CYCLES,
                 state->phase_retry_isr_max_cycles);
  for (uint32_t i = 0u; i < 4u; i++) {
    MUX_DMA_PR_SET(MUX_DMA_PR_ENTRY_GPIO_OVER1200_ROUTE + i,
                   state->phase_entry_gpio_over1200_route[i]);
  }
  if (state->phase_entry_gpio_max_example_cycles > 0u) {
    MUX_DMA_PR_SET(MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_CYCLES,
                   state->phase_entry_gpio_max_example_cycles);
    MUX_DMA_PR_SET(MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_ROUTE,
                   state->phase_entry_gpio_max_example_route);
    if (state->phase_entry_gpio_max_example_interval_cycles !=
        UINT32_MAX) {
      MUX_DMA_PR_SET(MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_INTERVAL_CYCLES,
                     state->phase_entry_gpio_max_example_interval_cycles);
    }
    MUX_DMA_PR_SET(MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_CMD_ID,
                   state->phase_entry_gpio_max_example_cmd_id);
    MUX_DMA_PR_SET(MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_CMD_OP,
                   state->phase_entry_gpio_max_example_cmd_op);
    if (state->phase_entry_gpio_max_example_cmd_page != UINT32_MAX) {
      MUX_DMA_PR_SET(MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_CMD_PAGE,
                     state->phase_entry_gpio_max_example_cmd_page);
    }
    MUX_DMA_PR_SET(MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_CMD_IN_PROGRESS,
                   state->phase_entry_gpio_max_example_cmd_in_progress);
  }
  if (state->phase_first_skipped_valid) {
    for (uint32_t i = 0u; i < MUX_DMA_PHASE_RETRY_EVIDENCE_FIELDS; i++) {
      MUX_DMA_PR_SET(MUX_DMA_PR_FIRST_SKIPPED_BLOCK + i,
                     state->phase_first_skipped_block[i]);
    }
  }
  if (state->phase_first_unresolved_valid) {
    for (uint32_t i = 0u; i < MUX_DMA_PHASE_RETRY_EVIDENCE_FIELDS; i++) {
      MUX_DMA_PR_SET(MUX_DMA_PR_FIRST_UNRESOLVED_BLOCK + i,
                     state->phase_first_unresolved_block[i]);
    }
  }
  if (state->phase_first_recovered_valid) {
    for (uint32_t i = 0u; i < MUX_DMA_PHASE_RETRY_EVIDENCE_FIELDS; i++) {
      MUX_DMA_PR_SET(MUX_DMA_PR_FIRST_RECOVERED_BLOCK + i,
                     state->phase_first_recovered_block[i]);
    }
  }
  for (uint32_t i = 0u; i < 9u; i++) {
    MUX_DMA_PR_SET(MUX_DMA_PR_VALID_MASK_0 + i,
                   fields[MUX_DMA_PR_VALID_MASK_0 + i]);
  }
#undef MUX_DMA_PR_SET
}

static void mux_dma_phase_assemble_b13(mux_dma_state_t *state,
                                       uint32_t snapshot_id) {
  uint32_t *fields = state->phase_b13_agg_fields;
  memset(fields, 0, sizeof(state->phase_b13_agg_fields));
#define MUX_DMA_PB_SET(index, value)                                           \
  do {                                                                         \
    fields[(index)] = (value);                                                 \
    fields[MUX_DMA_PB_VALID_MASK_0 + (index) / 32u] |=                         \
        1u << ((index) % 32u);                                                 \
  } while (0)
  MUX_DMA_PB_SET(MUX_DMA_PB_VERSION, MUX_DMA_PHASE_B13_AGG_VERSION);
  MUX_DMA_PB_SET(MUX_DMA_PB_BYTE_LENGTH, MUX_DMA_PHASE_B13_AGG_BYTES);
  MUX_DMA_PB_SET(MUX_DMA_PB_SNAPSHOT_ID, snapshot_id);
  MUX_DMA_PB_SET(MUX_DMA_PB_PROFILE_ENABLED,
                 MUX_DMA_PHASE_PROFILE_ENABLED ? 1u : 0u);
  MUX_DMA_PB_SET(MUX_DMA_PB_ALLOW_ONE_STEP,
                 HMK_MUX_DMA_ALLOW_ONE_STEP ? 1u : 0u);
  MUX_DMA_PB_SET(MUX_DMA_PB_ALLOW_STEP0_COMPLETE,
                 HMK_MUX_DMA_ALLOW_STEP0_COMPLETE ? 1u : 0u);
  MUX_DMA_PB_SET(MUX_DMA_PB_COMPARISON_RETRY_ENABLED,
                 HMK_MUX_DMA_ALLOW_ONE_STEP ? 0u : 1u);
  // Segment fields only when the profile was compiled in and at
  // least one valid ISR was profiled; otherwise they stay
  // unmeasured (valid-mask clear), never zero-filled
  // measurements.  A segment that never executed keeps its
  // fields unmeasured too.  profile_isr_count itself is a
  // measured counter in the profile build even when it is 0
  // (e.g. every sample so far was an accounting anomaly).
  if (MUX_DMA_PHASE_PROFILE_ENABLED) {
    MUX_DMA_PB_SET(MUX_DMA_PB_PROFILE_ISR_COUNT,
                   state->phase_profile_isr_count);
  }
  if (MUX_DMA_PHASE_PROFILE_ENABLED &&
      state->phase_profile_isr_count > 0u) {
    for (uint32_t i = 0u; i < MUX_DMA_PROFILE_SEGMENT_COUNT; i++) {
      if (state->phase_profile_segment_count[i] == 0u) {
        continue;
      }
      const uint32_t base = MUX_DMA_PB_SEGMENTS + i * 5u;
      MUX_DMA_PB_SET(base + 0u, state->phase_profile_segment_count[i]);
      MUX_DMA_PB_SET(base + 1u, state->phase_profile_segment_max[i]);
      MUX_DMA_PB_SET(base + 2u,
                     (uint32_t)state->phase_profile_segment_cumulative[i]);
      MUX_DMA_PB_SET(
          base + 3u,
          (uint32_t)(state->phase_profile_segment_cumulative[i] >> 32u));
      if ((state->phase_profile_at_max_mask & (1u << i)) != 0u) {
        MUX_DMA_PB_SET(base + 4u, state->phase_profile_at_max_isr[i]);
      }
    }
    MUX_DMA_PB_SET(MUX_DMA_PB_PROFILE_MAX_ISR_TOTAL_CYCLES,
                   state->phase_profile_max_isr_total_cycles);
    if (state->phase_profile_extra_attempt_total_count > 0u) {
      MUX_DMA_PB_SET(MUX_DMA_PB_EXTRA_ATTEMPT_MAX_CYCLES,
                     state->phase_profile_extra_attempt_max_cycles);
      MUX_DMA_PB_SET(MUX_DMA_PB_EXTRA_ATTEMPT_TOTAL_COUNT,
                     state->phase_profile_extra_attempt_total_count);
    }
  }
  MUX_DMA_PB_SET(MUX_DMA_PB_RETRY_FOLLOW_COUNT,
                 state->phase_retry_follow_count);
  MUX_DMA_PB_SET(MUX_DMA_PB_RETRY_FOLLOW_FAULT_COUNT,
                 state->phase_retry_follow_fault_count);
  MUX_DMA_PB_SET(MUX_DMA_PB_RETRY_FOLLOW_GPIO_RANGE,
                 state->phase_retry_follow_gpio_range);
  MUX_DMA_PB_SET(MUX_DMA_PB_RETRY_FOLLOW_ADC_RANGE,
                 state->phase_retry_follow_adc_range);
  MUX_DMA_PB_SET(MUX_DMA_PB_RETRY_FOLLOW_ORDER,
                 state->phase_retry_follow_order);
  if (state->phase_retry_follow_count > 0u) {
    MUX_DMA_PB_SET(MUX_DMA_PB_RETRY_FOLLOW_INTERVAL_MAX_CYCLES,
                   state->phase_retry_follow_interval_max_cycles);
    MUX_DMA_PB_SET(MUX_DMA_PB_RETRY_FOLLOW_PREV_ISR_MAX_CYCLES,
                   state->phase_retry_follow_prev_isr_max_cycles);
    MUX_DMA_PB_SET(MUX_DMA_PB_RETRY_FOLLOW_ENTRY_TO_GPIO_MAX_CYCLES,
                   state->phase_retry_follow_entry_to_gpio_max_cycles);
  }
  if (state->phase_first_follow_fault_valid) {
    for (uint32_t i = 0u; i < MUX_DMA_PHASE_B13_FOLLOW_BLOCK_FIELDS; i++) {
      MUX_DMA_PB_SET(MUX_DMA_PB_FIRST_FOLLOW_FAULT_BLOCK + i,
                     state->phase_first_follow_fault_block[i]);
    }
  }
  for (uint32_t i = 0u; i < 4u; i++) {
    MUX_DMA_PB_SET(MUX_DMA_PB_VALID_MASK_0 + i,
                   fields[MUX_DMA_PB_VALID_MASK_0 + i]);
  }
  if (MUX_DMA_PHASE_PROFILE_ENABLED) {
    // Fix1 F1 anomaly count in the spare valid_mask_3 bits
    // (layout unchanged; see mux_dma.h).  Saturating encoding.
    const uint32_t anomaly =
        state->phase_profile_anomaly_count >
                MUX_DMA_PB_PROFILE_ANOMALY_COUNT_MAX
            ? MUX_DMA_PB_PROFILE_ANOMALY_COUNT_MAX
            : state->phase_profile_anomaly_count;
    fields[MUX_DMA_PB_VALID_MASK_3] |=
        MUX_DMA_PB_PROFILE_ANOMALY_PRESENT_BIT |
        (anomaly << MUX_DMA_PB_PROFILE_ANOMALY_COUNT_SHIFT);
  }
#undef MUX_DMA_PB_SET
}

bool mux_dma_command_phase_snapshot(uint32_t current_start_serial,
                                    uint32_t current_adc_start_path,
                                    uint8_t *payload) {
  if (payload == NULL) {
    return false;
  }
  mux_dma_state_t *state = &mux_dma_state;
  // Invalidate both records first: a failed op 8 (and any op 9-11
  // racing it) must never serve the previous generation.  The
  // numbering counter is separate from the published id, so the
  // failed attempt's id is consumed and never reused; id 0 is
  // reserved and skipped on wrap.
  state->phase_snapshot_valid = false;
  state->phase_snapshot_id = 0u;
  state->phase_ext_snapshot_id = 0u;
  state->phase_retry_snapshot_id = 0u;
  state->phase_b13_snapshot_id = 0u;
#if HMK_MUX_DMA_USB_DIAG
  mux_diag1_invalidate_snapshot();
#endif
  uint32_t snapshot_id = ++state->phase_snapshot_counter;
  if (snapshot_id == 0u) {
    snapshot_id = ++state->phase_snapshot_counter;
  }
  // One read section for both records: the same even aggregate
  // sequence before and after assembling normal + extension, at
  // most 16 tries shared across both.  Common snapshot_id,
  // reset_id, mode and settings come from this section only.
  uint32_t reset_id = 0u;
  bool consistent = false;
  for (uint32_t attempt = 0u; attempt < 16u && !consistent; attempt++) {
    const uint32_t seq_before = __atomic_load_n(
        (uint32_t *)&state->phase_agg_seq, __ATOMIC_ACQUIRE);
    if ((seq_before & 1u) != 0u) {
      continue;
    }
#if HMK_MUX_DMA_USB_DIAG
    // Diag1 has more writers (USB handlers, ADC capture,
    // main-loop deferred correlation) with their own sequence
    // counters; the same generation freeze requires the ADC
    // and USB sequences even and unchanged and the deferred
    // sequence even (deferred and OP8 share the main loop, so
    // it cannot advance during assembly).  No writer ever
    // touches another writer's counter, and USB never waits
    // for this reader.
    uint32_t diag_adc_seq_before = 0u;
    uint32_t diag_usb_seq_before = 0u;
    if (!mux_diag1_snapshot_seqs(&diag_adc_seq_before,
                                 &diag_usb_seq_before)) {
      continue;
    }
#endif
    reset_id = state->reset_id;
    mux_dma_phase_assemble_normal(state, snapshot_id,
                                  current_start_serial,
                                  current_adc_start_path);
    if (mux_dma_phase_snapshot_test_hook != NULL) {
      mux_dma_phase_snapshot_test_hook();
    }
    mux_dma_phase_assemble_ext(state, snapshot_id);
    mux_dma_phase_assemble_retry(state, snapshot_id);
    mux_dma_phase_assemble_b13(state, snapshot_id);
#if HMK_MUX_DMA_USB_DIAG
    {
      const mux_diag1_config_t diag_config = {
          .hclk_hz = state->audit.hclk_hz,
          .pclk1_hz = state->audit.pclk1_hz,
          .pclk2_hz = state->audit.pclk2_hz,
          .tmr2_hz = state->audit.tmr2_hz,
          .adc_hz = state->audit.adc_hz,
          .period_n = state->audit.tmr_period_n,
          .compare_k = state->audit.tmr_compare_k,
          .requested_delay_us = state->audit.requested_delay_us,
          .clock_valid = state->audit.clock_valid,
      };
      mux_diag1_assemble(snapshot_id, reset_id, current_start_serial,
                         &diag_config);
    }
#endif
    const uint32_t seq_after = __atomic_load_n(
        (uint32_t *)&state->phase_agg_seq, __ATOMIC_ACQUIRE);
    consistent = seq_after == seq_before;
#if HMK_MUX_DMA_USB_DIAG
    if (consistent) {
      uint32_t diag_adc_seq_after = 0u;
      uint32_t diag_usb_seq_after = 0u;
      consistent = mux_diag1_snapshot_seqs(&diag_adc_seq_after,
                                           &diag_usb_seq_after) &&
                   diag_adc_seq_after == diag_adc_seq_before &&
                   diag_usb_seq_after == diag_usb_seq_before;
    }
#endif
  }
  if (!consistent) {
    // Explicit failure; both records stay invalid and ops 9-11
    // return no partial data for this or any older id.
    return false;
  }
  // Publish the common id and both valid states only on success.
  state->phase_snapshot_id = snapshot_id;
  state->phase_ext_snapshot_id = snapshot_id;
  state->phase_retry_snapshot_id = snapshot_id;
  state->phase_b13_snapshot_id = snapshot_id;
#if HMK_MUX_DMA_USB_DIAG
  mux_diag1_publish_snapshot(snapshot_id);
#endif
  state->phase_snapshot_reset_id = reset_id;
  state->phase_snapshot_valid = true;
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = (uint8_t)MUX_DMA_OP_PHASE_SNAPSHOT;
  mux_dma_put_u16(payload + 2, 0u);
  mux_dma_put_u16(payload + 4, (uint16_t)MUX_DMA_PHASE_AGG_PAGES);
  mux_dma_put_u16(payload + 6, (uint16_t)MUX_DMA_PHASE_INFO_BYTES);
  mux_dma_put_u32(payload + 8, snapshot_id);
  mux_dma_put_u32(payload + 12, reset_id);
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  mux_dma_put_u32(data + 0, MUX_DMA_PHASE_AGG_VERSION);
  mux_dma_put_u32(data + 4, MUX_DMA_PHASE_AGG_BYTES);
  mux_dma_put_u32(data + 8, MUX_DMA_PHASE_AGG_PAGES);
  mux_dma_put_u32(data + 12, snapshot_id);
  mux_dma_put_u32(data + 16, HMK_MUX_DMA_ALLOW_ONE_STEP ? 1u : 0u);
  mux_dma_put_u32(data + 20, MUX_DMA_MODE);
  return true;
}

bool mux_dma_command_phase_page(uint16_t page_index,
                                uint32_t expected_snapshot_id,
                                uint8_t *payload) {
  if (payload == NULL || !mux_dma_state.phase_snapshot_valid ||
      expected_snapshot_id != mux_dma_state.phase_snapshot_id ||
      mux_dma_state.phase_snapshot_id == 0u ||
      page_index >= MUX_DMA_PHASE_AGG_PAGES) {
    return false;
  }
  const uint32_t offset = (uint32_t)page_index * MUX_DMA_PAGE_DATA_BYTES;
  uint32_t data_bytes = MUX_DMA_PHASE_AGG_BYTES - offset;
  if (data_bytes > MUX_DMA_PAGE_DATA_BYTES) {
    data_bytes = MUX_DMA_PAGE_DATA_BYTES;
  }
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = (uint8_t)MUX_DMA_OP_PHASE_PAGE;
  mux_dma_put_u16(payload + 2, page_index);
  mux_dma_put_u16(payload + 4, (uint16_t)MUX_DMA_PHASE_AGG_PAGES);
  mux_dma_put_u16(payload + 6, (uint16_t)data_bytes);
  mux_dma_put_u32(payload + 8, mux_dma_state.phase_snapshot_id);
  mux_dma_put_u32(payload + 12, mux_dma_state.phase_snapshot_reset_id);
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  for (uint32_t i = 0u; i < data_bytes; i++) {
    const uint32_t byte_index = offset + i;
    const uint32_t field =
        mux_dma_state.phase_agg_fields[byte_index / 4u];
    data[i] = (uint8_t)(field >> ((byte_index % 4u) * 8u));
  }
  return true;
}

bool mux_dma_command_phase_ext_snapshot(uint8_t *payload) {
  // Header of the extension record committed by op 8 only: no
  // live re-aggregation, no re-numbering, no current reset_id
  // substitution.  Without a committed snapshot this fails.
  if (payload == NULL || !mux_dma_state.phase_snapshot_valid ||
      mux_dma_state.phase_ext_snapshot_id == 0u ||
      mux_dma_state.phase_ext_snapshot_id !=
          mux_dma_state.phase_snapshot_id) {
    return false;
  }
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = (uint8_t)MUX_DMA_OP_PHASE_EXT_SNAPSHOT;
  mux_dma_put_u16(payload + 2, 0u);
  mux_dma_put_u16(payload + 4, (uint16_t)MUX_DMA_PHASE_EXT_AGG_PAGES);
  mux_dma_put_u16(payload + 6, (uint16_t)MUX_DMA_PHASE_INFO_BYTES);
  mux_dma_put_u32(payload + 8, mux_dma_state.phase_ext_snapshot_id);
  mux_dma_put_u32(payload + 12, mux_dma_state.phase_snapshot_reset_id);
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  mux_dma_put_u32(data + 0, MUX_DMA_PHASE_EXT_AGG_VERSION);
  mux_dma_put_u32(data + 4, MUX_DMA_PHASE_EXT_AGG_BYTES);
  mux_dma_put_u32(data + 8, MUX_DMA_PHASE_EXT_AGG_PAGES);
  mux_dma_put_u32(data + 12, mux_dma_state.phase_ext_snapshot_id);
  mux_dma_put_u32(data + 16, HMK_MUX_DMA_ALLOW_STEP0_COMPLETE ? 1u : 0u);
  mux_dma_put_u32(data + 20, MUX_DMA_MODE);
  return true;
}

bool mux_dma_command_phase_ext_page(uint16_t page_index,
                                    uint32_t expected_snapshot_id,
                                    uint8_t *payload) {
  if (payload == NULL || !mux_dma_state.phase_snapshot_valid ||
      expected_snapshot_id != mux_dma_state.phase_ext_snapshot_id ||
      mux_dma_state.phase_ext_snapshot_id == 0u ||
      page_index >= MUX_DMA_PHASE_EXT_AGG_PAGES) {
    return false;
  }
  const uint32_t offset = (uint32_t)page_index * MUX_DMA_PAGE_DATA_BYTES;
  uint32_t data_bytes = MUX_DMA_PHASE_EXT_AGG_BYTES - offset;
  if (data_bytes > MUX_DMA_PAGE_DATA_BYTES) {
    data_bytes = MUX_DMA_PAGE_DATA_BYTES;
  }
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = (uint8_t)MUX_DMA_OP_PHASE_EXT_PAGE;
  mux_dma_put_u16(payload + 2, page_index);
  mux_dma_put_u16(payload + 4, (uint16_t)MUX_DMA_PHASE_EXT_AGG_PAGES);
  mux_dma_put_u16(payload + 6, (uint16_t)data_bytes);
  mux_dma_put_u32(payload + 8, mux_dma_state.phase_ext_snapshot_id);
  mux_dma_put_u32(payload + 12, mux_dma_state.phase_snapshot_reset_id);
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  for (uint32_t i = 0u; i < data_bytes; i++) {
    const uint32_t byte_index = offset + i;
    const uint32_t field =
        mux_dma_state.phase_ext_agg_fields[byte_index / 4u];
    data[i] = (uint8_t)(field >> ((byte_index % 4u) * 8u));
  }
  return true;
}



bool mux_dma_command_phase_retry_snapshot(uint8_t *payload) {
  // Header of the retry record committed by op 8 only: no live
  // re-aggregation, no re-numbering.  Without a committed snapshot
  // this fails and no partial data is answered.
  if (payload == NULL || !mux_dma_state.phase_snapshot_valid ||
      mux_dma_state.phase_retry_snapshot_id == 0u ||
      mux_dma_state.phase_retry_snapshot_id !=
          mux_dma_state.phase_snapshot_id) {
    return false;
  }
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = (uint8_t)MUX_DMA_OP_PHASE_RETRY_SNAPSHOT;
  mux_dma_put_u16(payload + 2, 0u);
  mux_dma_put_u16(payload + 4, (uint16_t)MUX_DMA_PHASE_RETRY_AGG_PAGES);
  mux_dma_put_u16(payload + 6, (uint16_t)MUX_DMA_PHASE_INFO_BYTES);
  mux_dma_put_u32(payload + 8, mux_dma_state.phase_retry_snapshot_id);
  mux_dma_put_u32(payload + 12, mux_dma_state.phase_snapshot_reset_id);
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  mux_dma_put_u32(data + 0, MUX_DMA_PHASE_RETRY_AGG_VERSION);
  mux_dma_put_u32(data + 4, MUX_DMA_PHASE_RETRY_AGG_BYTES);
  mux_dma_put_u32(data + 8, MUX_DMA_PHASE_RETRY_AGG_PAGES);
  mux_dma_put_u32(data + 12, mux_dma_state.phase_retry_snapshot_id);
  mux_dma_put_u32(data + 16, HMK_MUX_DMA_ALLOW_ONE_STEP ? 0u : 1u);
  mux_dma_put_u32(data + 20, MUX_DMA_MODE);
  return true;
}

bool mux_dma_command_phase_retry_page(uint16_t page_index,
                                      uint32_t expected_snapshot_id,
                                      uint8_t *payload) {
  if (payload == NULL || !mux_dma_state.phase_snapshot_valid ||
      expected_snapshot_id != mux_dma_state.phase_retry_snapshot_id ||
      mux_dma_state.phase_retry_snapshot_id == 0u ||
      page_index >= MUX_DMA_PHASE_RETRY_AGG_PAGES) {
    return false;
  }
  const uint32_t offset = (uint32_t)page_index * MUX_DMA_PAGE_DATA_BYTES;
  uint32_t data_bytes = MUX_DMA_PHASE_RETRY_AGG_BYTES - offset;
  if (data_bytes > MUX_DMA_PAGE_DATA_BYTES) {
    data_bytes = MUX_DMA_PAGE_DATA_BYTES;
  }
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = (uint8_t)MUX_DMA_OP_PHASE_RETRY_PAGE;
  mux_dma_put_u16(payload + 2, page_index);
  mux_dma_put_u16(payload + 4, (uint16_t)MUX_DMA_PHASE_RETRY_AGG_PAGES);
  mux_dma_put_u16(payload + 6, (uint16_t)data_bytes);
  mux_dma_put_u32(payload + 8, mux_dma_state.phase_retry_snapshot_id);
  mux_dma_put_u32(payload + 12, mux_dma_state.phase_snapshot_reset_id);
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  for (uint32_t i = 0u; i < data_bytes; i++) {
    const uint32_t byte_index = offset + i;
    const uint32_t field =
        mux_dma_state.phase_retry_agg_fields[byte_index / 4u];
    data[i] = (uint8_t)(field >> ((byte_index % 4u) * 8u));
  }
  return true;
}

bool mux_dma_command_phase_b13_snapshot(uint8_t *payload) {
  // Header of the B1.3 record committed by op 8 only: no live
  // re-aggregation, no re-numbering.  Without a committed snapshot
  // this fails and no partial data is answered.
  if (payload == NULL || !mux_dma_state.phase_snapshot_valid ||
      mux_dma_state.phase_b13_snapshot_id == 0u ||
      mux_dma_state.phase_b13_snapshot_id !=
          mux_dma_state.phase_snapshot_id) {
    return false;
  }
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = (uint8_t)MUX_DMA_OP_PHASE_B13_SNAPSHOT;
  mux_dma_put_u16(payload + 2, 0u);
  mux_dma_put_u16(payload + 4, (uint16_t)MUX_DMA_PHASE_B13_AGG_PAGES);
  mux_dma_put_u16(payload + 6, (uint16_t)MUX_DMA_PHASE_INFO_BYTES);
  mux_dma_put_u32(payload + 8, mux_dma_state.phase_b13_snapshot_id);
  mux_dma_put_u32(payload + 12, mux_dma_state.phase_snapshot_reset_id);
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  mux_dma_put_u32(data + 0, MUX_DMA_PHASE_B13_AGG_VERSION);
  mux_dma_put_u32(data + 4, MUX_DMA_PHASE_B13_AGG_BYTES);
  mux_dma_put_u32(data + 8, MUX_DMA_PHASE_B13_AGG_PAGES);
  mux_dma_put_u32(data + 12, mux_dma_state.phase_b13_snapshot_id);
  mux_dma_put_u32(data + 16, MUX_DMA_PHASE_PROFILE_ENABLED ? 1u : 0u);
  mux_dma_put_u32(data + 20, MUX_DMA_MODE);
  return true;
}

bool mux_dma_command_phase_b13_page(uint16_t page_index,
                                    uint32_t expected_snapshot_id,
                                    uint8_t *payload) {
  if (payload == NULL || !mux_dma_state.phase_snapshot_valid ||
      expected_snapshot_id != mux_dma_state.phase_b13_snapshot_id ||
      mux_dma_state.phase_b13_snapshot_id == 0u ||
      page_index >= MUX_DMA_PHASE_B13_AGG_PAGES) {
    return false;
  }
  const uint32_t offset = (uint32_t)page_index * MUX_DMA_PAGE_DATA_BYTES;
  uint32_t data_bytes = MUX_DMA_PHASE_B13_AGG_BYTES - offset;
  if (data_bytes > MUX_DMA_PAGE_DATA_BYTES) {
    data_bytes = MUX_DMA_PAGE_DATA_BYTES;
  }
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = (uint8_t)MUX_DMA_OP_PHASE_B13_PAGE;
  mux_dma_put_u16(payload + 2, page_index);
  mux_dma_put_u16(payload + 4, (uint16_t)MUX_DMA_PHASE_B13_AGG_PAGES);
  mux_dma_put_u16(payload + 6, (uint16_t)data_bytes);
  mux_dma_put_u32(payload + 8, mux_dma_state.phase_b13_snapshot_id);
  mux_dma_put_u32(payload + 12, mux_dma_state.phase_snapshot_reset_id);
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  for (uint32_t i = 0u; i < data_bytes; i++) {
    const uint32_t byte_index = offset + i;
    const uint32_t field =
        mux_dma_state.phase_b13_agg_fields[byte_index / 4u];
    data[i] = (uint8_t)(field >> ((byte_index % 4u) * 8u));
  }
  return true;
}

#endif // HMK_MUX_DMA_ENABLED
