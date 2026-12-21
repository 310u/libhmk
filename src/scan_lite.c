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

#include "scan_lite.h"

#if HMK_SCAN_LITE_ENABLED

#include <stddef.h>
#include <string.h>

scan_lite_state_t scan_lite_state;

// Committed snapshot bytes, frozen at COMMIT and served page by page so a
// multi-page read can never mix values from different instants.
static uint8_t scan_lite_snapshot_data[SCAN_LITE_SNAPSHOT_BYTES];

static uint32_t scan_lite_clock_hz(void) {
#if defined(F_CPU) && F_CPU > 0
  return (uint32_t)F_CPU;
#else
  return 216000000u;
#endif
}

static void scan_lite_compiler_barrier(void) {
#if defined(__GNUC__) || defined(__clang__)
  __asm__ volatile("" ::: "memory");
#endif
}

// Only the DMA prefix is shared with the ISR. Clear it last, under a
// short lock, so dma_seq starts even and no sample can straddle the clear.
static void scan_lite_clear_state(void) {
  const size_t dma_bytes = offsetof(scan_lite_state_t, fast_sample_count);
  memset((unsigned char *)&scan_lite_state + dma_bytes, 0,
         sizeof(scan_lite_state) - dma_bytes);
  memset(scan_lite_snapshot_data, 0, sizeof(scan_lite_snapshot_data));

#if defined(__arm__) || defined(__ARM_ARCH)
  uint32_t primask;
  __asm__ volatile("mrs %0, primask\n\tcpsid i" : "=r"(primask) :: "memory");
#endif
  memset(&scan_lite_state, 0, dma_bytes);
#if defined(__arm__) || defined(__ARM_ARCH)
  __asm__ volatile("msr primask, %0" : : "r"(primask) : "memory");
#endif
}

void scan_lite_init(void) { scan_lite_clear_state(); }

void scan_lite_reset_all(void) {
  // Keep IDs monotonic and discard in-flight foreground samples.
  const uint32_t reset_id = scan_lite_state.reset_id + 1u;
  const uint32_t snapshot_id = scan_lite_state.snapshot_id;
  const uint32_t epoch = scan_lite_state.epoch + 1u;
  scan_lite_clear_state();
  scan_lite_state.reset_id = reset_id;
  scan_lite_state.snapshot_id = snapshot_id;
  scan_lite_state.epoch = epoch;
}

uint32_t scan_lite_epoch(void) { return scan_lite_state.epoch; }

void scan_lite_dma_sample(uint32_t step, uint32_t elapsed_cycles) {
  scan_lite_state_t *state = &scan_lite_state;
  state->dma_seq++;
  scan_lite_compiler_barrier();
  state->dma_sample_count++;
  state->dma_sample_cycles_sum += elapsed_cycles;
  if (elapsed_cycles > state->dma_sample_max_cycles) {
    state->dma_sample_max_cycles = elapsed_cycles;
  }
  const uint32_t index = step & (SCAN_LITE_MUX_STEPS - 1u);
  state->dma_step_sample_counts[index]++;
  state->dma_step_sample_cycles_sums[index] += elapsed_cycles;
  scan_lite_compiler_barrier();
  state->dma_seq++;
}

void scan_lite_dma_anomaly(void) {
  scan_lite_state_t *state = &scan_lite_state;
  state->dma_seq++;
  scan_lite_compiler_barrier();
  state->dma_anomaly_count++;
  scan_lite_compiler_barrier();
  state->dma_seq++;
}

void scan_lite_fast_sample(uint32_t duration_cycles, bool pair_valid,
                           uint32_t period_cycles, uint32_t gap_cycles) {
  scan_lite_state_t *state = &scan_lite_state;
  state->fast_sample_count++;
  state->fast_duration_cycles_sum += duration_cycles;
  if (duration_cycles > state->fast_duration_max_cycles) {
    state->fast_duration_max_cycles = duration_cycles;
  }
  if (!pair_valid) {
    return;
  }
  state->fast_pair_count++;
  state->fast_period_cycles_sum += period_cycles;
  if (period_cycles > state->fast_period_max_cycles) {
    state->fast_period_max_cycles = period_cycles;
  }
  state->fast_gap_cycles_sum += gap_cycles;
  if (gap_cycles > state->fast_gap_max_cycles) {
    state->fast_gap_max_cycles = gap_cycles;
  }
  if (period_cycles >
      scan_lite_period_threshold_cycles(scan_lite_clock_hz())) {
    state->fast_period_gt_count++;
  }
}

void scan_lite_task_call(uint32_t task_id) {
  if (task_id < SCAN_LITE_TASK_COUNT) {
    scan_lite_state.tasks[task_id].calls++;
  }
}

void scan_lite_task_sample(uint32_t task_id, uint32_t elapsed_cycles,
                           uint32_t epoch) {
  if (task_id >= SCAN_LITE_TASK_COUNT || epoch != scan_lite_state.epoch) {
    // A reset landed while the task was running; discard the sample so it
    // cannot resurrect pre-reset values.
    return;
  }
  scan_lite_state.tasks[task_id].sample_count++;
  scan_lite_state.tasks[task_id].sample_cycles_sum += elapsed_cycles;
  if (elapsed_cycles > scan_lite_state.tasks[task_id].sample_max_cycles) {
    scan_lite_state.tasks[task_id].sample_max_cycles = elapsed_cycles;
  }
}

void scan_lite_task_budget_break(uint32_t task_id) {
  if (task_id < SCAN_LITE_TASK_COUNT) {
    scan_lite_state.tasks[task_id].budget_breaks++;
  }
}

bool scan_lite_read_dma_counters(uint32_t *sample_count, uint32_t *sample_sum,
                                 uint32_t *sample_max,
                                 uint32_t step_counts[SCAN_LITE_MUX_STEPS],
                                 uint32_t step_sums[SCAN_LITE_MUX_STEPS],
                                 uint32_t *anomaly_count) {
  const scan_lite_state_t *state = &scan_lite_state;
  for (uint32_t attempt = 0u; attempt < 8u; attempt++) {
    const uint32_t seq_before = state->dma_seq;
    if ((seq_before & 1u) != 0u) {
      continue;
    }
    scan_lite_compiler_barrier();
    *sample_count = state->dma_sample_count;
    *sample_sum = state->dma_sample_cycles_sum;
    *sample_max = state->dma_sample_max_cycles;
    for (uint32_t i = 0u; i < SCAN_LITE_MUX_STEPS; i++) {
      step_counts[i] = state->dma_step_sample_counts[i];
      step_sums[i] = state->dma_step_sample_cycles_sums[i];
    }
    *anomaly_count = state->dma_anomaly_count;
    scan_lite_compiler_barrier();
    if (state->dma_seq == seq_before) {
      return true;
    }
  }
  return false;
}

// ---------------------------------------------------------------------------
// Raw HID command 171 serialization
// ---------------------------------------------------------------------------

static void scan_lite_put_u16(uint8_t *dst, uint16_t value) {
  dst[0] = (uint8_t)(value & 0xFFu);
  dst[1] = (uint8_t)((value >> 8u) & 0xFFu);
}

static void scan_lite_put_u32(uint8_t *dst, uint32_t value) {
  dst[0] = (uint8_t)(value & 0xFFu);
  dst[1] = (uint8_t)((value >> 8u) & 0xFFu);
  dst[2] = (uint8_t)((value >> 16u) & 0xFFu);
  dst[3] = (uint8_t)((value >> 24u) & 0xFFu);
}

static uint32_t scan_lite_features(void) {
  uint32_t features = SCAN_LITE_FEATURE_SUPPORTED |
                      SCAN_LITE_FEATURE_SNAPSHOT | SCAN_LITE_FEATURE_RESET |
                      SCAN_LITE_FEATURE_TASKS;
#if HMK_SCAN_LITE_IRQ
  features |= SCAN_LITE_FEATURE_IRQ;
#endif
#if HMK_SCAN_LITE_FG
  features |= SCAN_LITE_FEATURE_FG;
#endif
  return features;
}

static uint32_t scan_lite_state_flags(const scan_lite_snapshot_source_t *source,
                                      uint32_t anomaly_count) {
  uint32_t flags = 0u;
  if (scan_lite_state.snapshot_valid) {
    flags |= SCAN_LITE_FLAG_SNAPSHOT_VALID;
  }
  if (scan_lite_clock_hz() != 0u) {
    flags |= SCAN_LITE_FLAG_CLOCK_VALID;
  }
  if (scan_lite_state.read_failed) {
    flags |= SCAN_LITE_FLAG_READ_FAILED;
  }
  if (anomaly_count != 0u) {
    flags |= SCAN_LITE_FLAG_DMA_ANOMALY;
  }
  if (source != NULL) {
    if (source->analog_dma_error_count != 0u) {
      flags |= SCAN_LITE_FLAG_DMA_ERROR;
    }
    if (source->hw_fallback_count != 0u || source->adc_start_path == 2u) {
      flags |= SCAN_LITE_FLAG_HW_FALLBACK;
    }
    if (source->diagnostic_mode_active) {
      flags |= SCAN_LITE_FLAG_DIAGNOSTIC_MODE;
    }
  }
  return flags;
}

#define SCAN_LITE_CONTROL_BYTES 24u

static void scan_lite_fill_header(uint8_t *payload, uint8_t operation,
                                  uint16_t page_index, uint16_t page_count,
                                  uint16_t data_bytes, uint32_t snapshot_id,
                                  uint32_t reset_id) {
  memset(payload, 0, SCAN_LITE_PAYLOAD_BYTES);
  payload[SCAN_LITE_PAGE_VERSION_OFFSET] = (uint8_t)SCAN_LITE_FORMAT_VERSION;
  payload[SCAN_LITE_PAGE_OPERATION_OFFSET] = operation;
  scan_lite_put_u16(payload + SCAN_LITE_PAGE_INDEX_OFFSET, page_index);
  scan_lite_put_u16(payload + SCAN_LITE_PAGE_COUNT_OFFSET, page_count);
  scan_lite_put_u16(payload + SCAN_LITE_PAGE_DATA_BYTES_OFFSET, data_bytes);
  scan_lite_put_u32(payload + SCAN_LITE_PAGE_SNAPSHOT_ID_OFFSET, snapshot_id);
  scan_lite_put_u32(payload + SCAN_LITE_PAGE_RESET_ID_OFFSET, reset_id);
}

static void scan_lite_fill_control(uint8_t *payload, uint8_t operation,
                                   uint16_t page_count, uint32_t state_flags) {
  scan_lite_fill_header(payload, operation, 0u, page_count,
                        (uint16_t)SCAN_LITE_CONTROL_BYTES,
                        scan_lite_state.snapshot_id, scan_lite_state.reset_id);
  uint8_t *data = payload + SCAN_LITE_PAGE_DATA_OFFSET;
  scan_lite_put_u32(data + SCAN_LITE_CONTROL_FEATURES_OFFSET,
                    scan_lite_features());
  scan_lite_put_u32(data + SCAN_LITE_CONTROL_CLOCK_HZ_OFFSET,
                    scan_lite_clock_hz());
  scan_lite_put_u32(data + SCAN_LITE_CONTROL_STATE_FLAGS_OFFSET, state_flags);
  scan_lite_put_u32(data + SCAN_LITE_CONTROL_SNAPSHOT_BYTES_OFFSET,
                    SCAN_LITE_SNAPSHOT_BYTES);
  scan_lite_put_u16(data + SCAN_LITE_CONTROL_MAX_PAGES_OFFSET,
                    (uint16_t)SCAN_LITE_MAX_PAGES);
  data[SCAN_LITE_CONTROL_TASK_COUNT_OFFSET] = (uint8_t)SCAN_LITE_TASK_COUNT;
  data[SCAN_LITE_CONTROL_TASK_RECORD_SIZE_OFFSET] =
      (uint8_t)SCAN_LITE_TASK_RECORD_SIZE;
  data[SCAN_LITE_CONTROL_BUILD_MODE_OFFSET] = (uint8_t)SCAN_LITE_BUILD_MODE;
  data[SCAN_LITE_CONTROL_DMA_STRIDE_OFFSET] = (uint8_t)SCAN_LITE_DMA_STRIDE;
  data[SCAN_LITE_CONTROL_FG_STRIDE_OFFSET] = (uint8_t)SCAN_LITE_FG_STRIDE;
}

bool scan_lite_command_query(uint8_t *payload) {
  if (payload == NULL) {
    return false;
  }
  scan_lite_fill_control(payload, (uint8_t)SCAN_LITE_OP_QUERY, 1u,
                         scan_lite_state_flags(NULL,
                                               scan_lite_state
                                                   .dma_anomaly_count));
  return true;
}

bool scan_lite_command_reset_response(uint8_t *payload) {
  if (payload == NULL) {
    return false;
  }
  // The caller performs the bulk reset; this only reports the new epoch.
  scan_lite_fill_control(payload, (uint8_t)SCAN_LITE_OP_RESET, 1u,
                         scan_lite_state_flags(NULL, 0u));
  return true;
}

bool scan_lite_command_commit(const scan_lite_snapshot_source_t *source,
                              uint8_t *payload) {
  if (payload == NULL || source == NULL) {
    return false;
  }
  scan_lite_state_t *state = &scan_lite_state;
  const uint32_t read_start = board_cycle_count();

  uint32_t dma_sample_count = 0u;
  uint32_t dma_sample_sum = 0u;
  uint32_t dma_sample_max = 0u;
  uint32_t step_counts[SCAN_LITE_MUX_STEPS] = {0};
  uint32_t step_sums[SCAN_LITE_MUX_STEPS] = {0};
  uint32_t anomaly_count = 0u;
  const bool dma_read_ok = scan_lite_read_dma_counters(
      &dma_sample_count, &dma_sample_sum, &dma_sample_max, step_counts,
      step_sums, &anomaly_count);
  state->read_failed = !dma_read_ok;

  state->snapshot_id++;
  uint8_t *data = scan_lite_snapshot_data;
  memset(data, 0, SCAN_LITE_SNAPSHOT_BYTES);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_CYCLE_OFFSET, read_start);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_GENERATION_OFFSET,
                    source->generation);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_MATRIX_COUNT_OFFSET,
                    source->matrix_scan_count);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_MISSED_OFFSET,
                    source->missed_generation_count);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_DIVIDER_OFFSET,
                    source->matrix_processing_divider);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_CLOCK_HZ_OFFSET,
                    scan_lite_clock_hz());
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_RESET_ID_OFFSET,
                    state->reset_id);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_SNAPSHOT_ID_OFFSET,
                    state->snapshot_id);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_ADC_START_PATH_OFFSET,
                    source->adc_start_path);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_HW_FALLBACK_OFFSET,
                    source->hw_fallback_count);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_DMA_ERROR_COUNT_OFFSET,
                    source->analog_dma_error_count);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_DIAGNOSTIC_OFFSET,
                    source->diagnostic_mode_active ? 1u : 0u);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_DMA_SAMPLE_COUNT_OFFSET,
                    dma_sample_count);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_DMA_SAMPLE_SUM_OFFSET,
                    dma_sample_sum);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_DMA_SAMPLE_MAX_OFFSET,
                    dma_sample_max);
  for (uint32_t i = 0u; i < SCAN_LITE_MUX_STEPS; i++) {
    scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_DMA_STEP_COUNTS_OFFSET +
                          i * 4u,
                      step_counts[i]);
    scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_DMA_STEP_SUMS_OFFSET + i * 4u,
                      step_sums[i]);
  }
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_DMA_ANOMALY_OFFSET,
                    anomaly_count);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_FAST_SAMPLE_COUNT_OFFSET,
                    state->fast_sample_count);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_FAST_DURATION_SUM_OFFSET,
                    state->fast_duration_cycles_sum);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_FAST_DURATION_MAX_OFFSET,
                    state->fast_duration_max_cycles);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_FAST_PAIR_COUNT_OFFSET,
                    state->fast_pair_count);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_FAST_PERIOD_SUM_OFFSET,
                    state->fast_period_cycles_sum);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_FAST_PERIOD_MAX_OFFSET,
                    state->fast_period_max_cycles);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_FAST_GAP_SUM_OFFSET,
                    state->fast_gap_cycles_sum);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_FAST_GAP_MAX_OFFSET,
                    state->fast_gap_max_cycles);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_FAST_PERIOD_GT_OFFSET,
                    state->fast_period_gt_count);
  for (uint32_t i = 0u; i < SCAN_LITE_TASK_COUNT; i++) {
    uint8_t *record =
        data + SCAN_LITE_SNAPSHOT_TASKS_OFFSET + i * SCAN_LITE_TASK_RECORD_SIZE;
    scan_lite_put_u32(record + 0u, state->tasks[i].calls);
    scan_lite_put_u32(record + 4u, state->tasks[i].sample_count);
    scan_lite_put_u32(record + 8u, state->tasks[i].sample_cycles_sum);
    scan_lite_put_u32(record + 12u, state->tasks[i].sample_max_cycles);
    scan_lite_put_u32(record + 16u, state->tasks[i].budget_breaks);
    uint32_t flags = 0u;
#if HMK_SCAN_LITE_FG
    if (i != SCAN_LITE_TASK_SCHEDULER_OTHER) {
      flags |= SCAN_LITE_TASK_FLAG_MEASURED;
    }
#endif
    scan_lite_put_u32(record + 20u, flags);
  }

  const uint32_t read_width =
      scan_lite_cycle_delta(board_cycle_count(), read_start);
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_READ_WIDTH_OFFSET, read_width);
  state->snapshot_valid = true;
  scan_lite_put_u32(data + SCAN_LITE_SNAPSHOT_STATE_FLAGS_OFFSET,
                    scan_lite_state_flags(source, anomaly_count));

  scan_lite_fill_control(payload, (uint8_t)SCAN_LITE_OP_COMMIT,
                         (uint16_t)SCAN_LITE_MAX_PAGES,
                         scan_lite_state_flags(source, anomaly_count));
  return true;
}

bool scan_lite_command_read_page(uint16_t page_index,
                                 uint32_t expected_snapshot_id,
                                 uint8_t *payload) {
  if (payload == NULL || !scan_lite_state.snapshot_valid ||
      expected_snapshot_id != scan_lite_state.snapshot_id ||
      page_index >= SCAN_LITE_MAX_PAGES) {
    return false;
  }
  const uint32_t offset = (uint32_t)page_index * SCAN_LITE_PAGE_DATA_BYTES;
  uint32_t data_bytes = SCAN_LITE_SNAPSHOT_BYTES - offset;
  if (data_bytes > SCAN_LITE_PAGE_DATA_BYTES) {
    data_bytes = SCAN_LITE_PAGE_DATA_BYTES;
  }
  scan_lite_fill_header(payload, (uint8_t)SCAN_LITE_OP_PAGE, page_index,
                        (uint16_t)SCAN_LITE_MAX_PAGES, (uint16_t)data_bytes,
                        scan_lite_state.snapshot_id, scan_lite_state.reset_id);
  memcpy(payload + SCAN_LITE_PAGE_DATA_OFFSET,
         scan_lite_snapshot_data + offset, data_bytes);
  return true;
}

#endif // HMK_SCAN_LITE_ENABLED
