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

#pragma once

// Phase 3-A2 lightweight scan diagnostics.  Two independent compile-time
// switches reuse the existing thinned histogram sampling points instead of
// the Phase 3-A full counters:
//   HMK_SCAN_LITE_IRQ - DMA ISR samples at the existing 1/63 thinning point
//   HMK_SCAN_LITE_FG  - Fast / foreground task samples at the existing 1/16
//                       thinning points (plus main-loop direct USB)
// Both default to 0; with both off this header declares nothing and no code
// or RAM is added.  Full (HMK_SCAN_PROFILE) and Lite must never be combined:
// the point of Lite is to measure how much the Full instrumentation itself
// costs, so a mixed build would invalidate the comparison.

#ifndef HMK_SCAN_LITE_IRQ
#define HMK_SCAN_LITE_IRQ 0
#endif
#ifndef HMK_SCAN_LITE_FG
#define HMK_SCAN_LITE_FG 0
#endif
#ifndef HMK_SCAN_PROFILE
#define HMK_SCAN_PROFILE 0
#endif

#if HMK_SCAN_PROFILE && (HMK_SCAN_LITE_IRQ || HMK_SCAN_LITE_FG)
#error "HMK_SCAN_PROFILE (Full) and HMK_SCAN_LITE_* must not be enabled together"
#endif

#define HMK_SCAN_LITE_ENABLED (HMK_SCAN_LITE_IRQ || HMK_SCAN_LITE_FG)

#if HMK_SCAN_LITE_ENABLED

#if defined(MATRIX_16K_TIMING_HISTOGRAM) && !MATRIX_16K_TIMING_HISTOGRAM
#error "HMK_SCAN_LITE_* reuses the MATRIX_16K_TIMING_HISTOGRAM thinning points"
#endif

#include <stdbool.h>
#include <stdint.h>

// Build mode reported to the host: 1 = I (irq only), 2 = F (fg only),
// 3 = L (both).
#define SCAN_LITE_BUILD_MODE_IRQ 1u
#define SCAN_LITE_BUILD_MODE_FG 2u
#define SCAN_LITE_BUILD_MODE_BOTH 3u
#if HMK_SCAN_LITE_IRQ && HMK_SCAN_LITE_FG
#define SCAN_LITE_BUILD_MODE SCAN_LITE_BUILD_MODE_BOTH
#elif HMK_SCAN_LITE_IRQ
#define SCAN_LITE_BUILD_MODE SCAN_LITE_BUILD_MODE_IRQ
#else
#define SCAN_LITE_BUILD_MODE SCAN_LITE_BUILD_MODE_FG
#endif

#define SCAN_LITE_DMA_STRIDE 63u
#define SCAN_LITE_FG_STRIDE 16u
#define SCAN_LITE_MUX_STEPS 8u

#define SCAN_LITE_FORMAT_VERSION 1u
#define SCAN_LITE_REPORT_BYTES 64u
#define SCAN_LITE_PAYLOAD_BYTES 63u
#define SCAN_LITE_PAGE_HEADER_BYTES 16u
#define SCAN_LITE_PAGE_DATA_BYTES                                              \
  (SCAN_LITE_PAYLOAD_BYTES - SCAN_LITE_PAGE_HEADER_BYTES)

#define SCAN_LITE_OP_QUERY 0u
#define SCAN_LITE_OP_RESET 1u
#define SCAN_LITE_OP_COMMIT 2u
#define SCAN_LITE_OP_PAGE 3u

#define SCAN_LITE_FEATURE_SUPPORTED (1u << 0)
#define SCAN_LITE_FEATURE_SNAPSHOT (1u << 1)
#define SCAN_LITE_FEATURE_RESET (1u << 2)
#define SCAN_LITE_FEATURE_TASKS (1u << 3)
#define SCAN_LITE_FEATURE_IRQ (1u << 4)
#define SCAN_LITE_FEATURE_FG (1u << 5)

#define SCAN_LITE_FLAG_SNAPSHOT_VALID (1u << 0)
#define SCAN_LITE_FLAG_CLOCK_VALID (1u << 1)
#define SCAN_LITE_FLAG_READ_FAILED (1u << 2)
#define SCAN_LITE_FLAG_DMA_ERROR (1u << 3)
#define SCAN_LITE_FLAG_HW_FALLBACK (1u << 4)
#define SCAN_LITE_FLAG_DIAGNOSTIC_MODE (1u << 5)
#define SCAN_LITE_FLAG_DMA_ANOMALY (1u << 6)

// Foreground task records.  Scheduler tasks keep their own identity; tasks
// without a timing id (trackball/encoder/slider) are not sampled and are
// reported through the "other" record with the measured flag clear, so the
// host can tell "not measured" apart from "never ran".
#define SCAN_LITE_TASK_COUNT 8u
#define SCAN_LITE_TASK_RECORD_SIZE 24u
#define SCAN_LITE_TASK_MAIN_USB_DIRECT 0u
#define SCAN_LITE_TASK_SCHEDULER_USB 1u
#define SCAN_LITE_TASK_SCHEDULER_LAYOUT 2u
#define SCAN_LITE_TASK_SCHEDULER_XINPUT 3u
#define SCAN_LITE_TASK_SCHEDULER_JOYSTICK 4u
#define SCAN_LITE_TASK_SCHEDULER_RGB 5u
#define SCAN_LITE_TASK_SCHEDULER_COMMAND 6u
#define SCAN_LITE_TASK_SCHEDULER_OTHER 7u
#define SCAN_LITE_TASK_FLAG_MEASURED (1u << 0)

// Serialized snapshot layout (all little-endian u32).  Offsets are part of
// the Raw HID protocol shared with scripts/scan_rate_diag.py; do not reorder.
#define SCAN_LITE_SNAPSHOT_CYCLE_OFFSET 0u
#define SCAN_LITE_SNAPSHOT_GENERATION_OFFSET 4u
#define SCAN_LITE_SNAPSHOT_MATRIX_COUNT_OFFSET 8u
#define SCAN_LITE_SNAPSHOT_MISSED_OFFSET 12u
#define SCAN_LITE_SNAPSHOT_DIVIDER_OFFSET 16u
#define SCAN_LITE_SNAPSHOT_CLOCK_HZ_OFFSET 20u
#define SCAN_LITE_SNAPSHOT_STATE_FLAGS_OFFSET 24u
#define SCAN_LITE_SNAPSHOT_RESET_ID_OFFSET 28u
#define SCAN_LITE_SNAPSHOT_SNAPSHOT_ID_OFFSET 32u
#define SCAN_LITE_SNAPSHOT_ADC_START_PATH_OFFSET 36u
#define SCAN_LITE_SNAPSHOT_HW_FALLBACK_OFFSET 40u
#define SCAN_LITE_SNAPSHOT_DMA_ERROR_COUNT_OFFSET 44u
#define SCAN_LITE_SNAPSHOT_READ_WIDTH_OFFSET 48u
#define SCAN_LITE_SNAPSHOT_DIAGNOSTIC_OFFSET 52u
#define SCAN_LITE_SNAPSHOT_DMA_SAMPLE_COUNT_OFFSET 56u
#define SCAN_LITE_SNAPSHOT_DMA_SAMPLE_SUM_OFFSET 60u
#define SCAN_LITE_SNAPSHOT_DMA_SAMPLE_MAX_OFFSET 64u
#define SCAN_LITE_SNAPSHOT_DMA_STEP_COUNTS_OFFSET 68u
#define SCAN_LITE_SNAPSHOT_DMA_STEP_SUMS_OFFSET 100u
#define SCAN_LITE_SNAPSHOT_DMA_ANOMALY_OFFSET 132u
#define SCAN_LITE_SNAPSHOT_FAST_SAMPLE_COUNT_OFFSET 136u
#define SCAN_LITE_SNAPSHOT_FAST_DURATION_SUM_OFFSET 140u
#define SCAN_LITE_SNAPSHOT_FAST_DURATION_MAX_OFFSET 144u
#define SCAN_LITE_SNAPSHOT_FAST_PAIR_COUNT_OFFSET 148u
#define SCAN_LITE_SNAPSHOT_FAST_PERIOD_SUM_OFFSET 152u
#define SCAN_LITE_SNAPSHOT_FAST_PERIOD_MAX_OFFSET 156u
#define SCAN_LITE_SNAPSHOT_FAST_GAP_SUM_OFFSET 160u
#define SCAN_LITE_SNAPSHOT_FAST_GAP_MAX_OFFSET 164u
#define SCAN_LITE_SNAPSHOT_FAST_PERIOD_GT_OFFSET 168u
#define SCAN_LITE_SNAPSHOT_TASKS_OFFSET 172u
#define SCAN_LITE_SNAPSHOT_BYTES                                               \
  (SCAN_LITE_SNAPSHOT_TASKS_OFFSET +                                           \
   SCAN_LITE_TASK_COUNT * SCAN_LITE_TASK_RECORD_SIZE)
#define SCAN_LITE_MAX_PAGES                                                    \
  ((SCAN_LITE_SNAPSHOT_BYTES + SCAN_LITE_PAGE_DATA_BYTES - 1u) /               \
   SCAN_LITE_PAGE_DATA_BYTES)

_Static_assert(SCAN_LITE_SNAPSHOT_BYTES == 364u, "lite snapshot layout drift");
_Static_assert(SCAN_LITE_MAX_PAGES == 8u, "lite snapshot page count drift");

// Page header layout inside the 63-byte payload after command id 171; same
// shape as the Phase 3-A profile header.
#define SCAN_LITE_PAGE_VERSION_OFFSET 0u
#define SCAN_LITE_PAGE_OPERATION_OFFSET 1u
#define SCAN_LITE_PAGE_INDEX_OFFSET 2u
#define SCAN_LITE_PAGE_COUNT_OFFSET 4u
#define SCAN_LITE_PAGE_DATA_BYTES_OFFSET 6u
#define SCAN_LITE_PAGE_SNAPSHOT_ID_OFFSET 8u
#define SCAN_LITE_PAGE_RESET_ID_OFFSET 12u
#define SCAN_LITE_PAGE_DATA_OFFSET SCAN_LITE_PAGE_HEADER_BYTES

// Control body for QUERY / RESET / COMMIT responses.
#define SCAN_LITE_CONTROL_FEATURES_OFFSET 0u
#define SCAN_LITE_CONTROL_CLOCK_HZ_OFFSET 4u
#define SCAN_LITE_CONTROL_STATE_FLAGS_OFFSET 8u
#define SCAN_LITE_CONTROL_SNAPSHOT_BYTES_OFFSET 12u
#define SCAN_LITE_CONTROL_MAX_PAGES_OFFSET 16u
#define SCAN_LITE_CONTROL_TASK_COUNT_OFFSET 18u
#define SCAN_LITE_CONTROL_TASK_RECORD_SIZE_OFFSET 19u
#define SCAN_LITE_CONTROL_BUILD_MODE_OFFSET 20u
#define SCAN_LITE_CONTROL_DMA_STRIDE_OFFSET 21u
#define SCAN_LITE_CONTROL_FG_STRIDE_OFFSET 22u

uint32_t board_cycle_count(void);

// Thinning decisions.  The DMA counter advances on every normal completion;
// 63 is coprime with the 8 mux steps, so consecutive samples rotate through
// all steps (504 completions = 8 samples, one per step).  The foreground
// counter advances on every execution of the measured item.
static inline bool scan_lite_dma_sample_due(uint32_t *thin_counter) {
  return ((++(*thin_counter) % SCAN_LITE_DMA_STRIDE) == 0u);
}
static inline bool scan_lite_fg_sample_due(uint32_t *thin_counter) {
  return ((++(*thin_counter) & (SCAN_LITE_FG_STRIDE - 1u)) == 0u);
}

// Unsigned 32-bit cycle difference; correct across one wrap for intervals
// shorter than the ~19.88 s wrap period at 216 MHz.
static inline uint32_t scan_lite_cycle_delta(uint32_t current,
                                             uint32_t previous) {
  return current - previous;
}

// 62.5 us in cycles at the given clock (clock_hz / 16000).
static inline uint32_t scan_lite_period_threshold_cycles(uint32_t clock_hz) {
  return clock_hz / 16000u;
}

typedef struct {
  uint32_t generation;
  uint32_t matrix_scan_count;
  uint32_t missed_generation_count;
  uint32_t matrix_processing_divider;
  uint32_t adc_start_path;
  uint32_t hw_fallback_count;
  uint32_t analog_dma_error_count;
  bool diagnostic_mode_active;
} scan_lite_snapshot_source_t;

// Live state.  The DMA fields are written only from the DMA ISR at sampled
// completions, bracketed by dma_seq (odd = update in progress) so the
// foreground snapshot reader can take a consistent copy with bounded
// retries.  Foreground fields are written only from foreground context.
typedef struct {
  volatile uint32_t dma_seq;
  volatile uint32_t dma_sample_count;
  volatile uint32_t dma_sample_cycles_sum;
  volatile uint32_t dma_sample_max_cycles;
  volatile uint32_t dma_step_sample_counts[SCAN_LITE_MUX_STEPS];
  volatile uint32_t dma_step_sample_cycles_sums[SCAN_LITE_MUX_STEPS];
  volatile uint32_t dma_anomaly_count;
  uint32_t fast_sample_count;
  uint32_t fast_duration_cycles_sum;
  uint32_t fast_duration_max_cycles;
  uint32_t fast_pair_count;
  uint32_t fast_period_cycles_sum;
  uint32_t fast_period_max_cycles;
  uint32_t fast_gap_cycles_sum;
  uint32_t fast_gap_max_cycles;
  uint32_t fast_period_gt_count;
  struct {
    uint32_t calls;
    uint32_t sample_count;
    uint32_t sample_cycles_sum;
    uint32_t sample_max_cycles;
    uint32_t budget_breaks;
  } tasks[SCAN_LITE_TASK_COUNT];
  uint32_t reset_id;
  uint32_t snapshot_id;
  uint32_t epoch;
  bool snapshot_valid;
  bool read_failed;
} scan_lite_state_t;

extern scan_lite_state_t scan_lite_state;

void scan_lite_init(void);
// Clears samples, maxima and the foreground epoch (in-progress foreground
// measurements from before the reset are discarded by epoch mismatch).
// Generation/schedule/ADC-path/failure history live outside this module and
// are preserved by the caller.
void scan_lite_reset_all(void);
uint32_t scan_lite_epoch(void);

// DMA ISR hooks (sampled completions and abnormal IRQs only; the
// non-sampled path must not call these).
void scan_lite_dma_sample(uint32_t step, uint32_t elapsed_cycles);
void scan_lite_dma_anomaly(void);

// Fast hook, called at the existing 1/16 extraction point.  period/gap are
// the adjacent-pair values (this start minus previous start / previous
// end); pair_valid is false for the first Fast after boot or reset, in
// which case only the duration is recorded.
void scan_lite_fast_sample(uint32_t duration_cycles, bool pair_valid,
                           uint32_t period_cycles, uint32_t gap_cycles);

// Foreground task hooks.  scan_lite_task_call runs on every execution
// (single 32-bit increment); scan_lite_task_sample only at the existing
// 1/16 extraction point, with the epoch captured before the task ran.
void scan_lite_task_call(uint32_t task_id);
void scan_lite_task_sample(uint32_t task_id, uint32_t elapsed_cycles,
                           uint32_t epoch);
void scan_lite_task_budget_break(uint32_t task_id);

// Consistent copy of the DMA counters; returns false after bounded retries
// if the ISR kept updating (caller marks the snapshot read-failed).
bool scan_lite_read_dma_counters(uint32_t *sample_count, uint32_t *sample_sum,
                                 uint32_t *sample_max,
                                 uint32_t step_counts[SCAN_LITE_MUX_STEPS],
                                 uint32_t step_sums[SCAN_LITE_MUX_STEPS],
                                 uint32_t *anomaly_count);

// Raw HID command 171 (Lite builds only).
bool scan_lite_command_query(uint8_t *payload);
bool scan_lite_command_reset_response(uint8_t *payload);
bool scan_lite_command_commit(const scan_lite_snapshot_source_t *source,
                              uint8_t *payload);
bool scan_lite_command_read_page(uint16_t page_index,
                                 uint32_t expected_snapshot_id,
                                 uint8_t *payload);

#endif // HMK_SCAN_LITE_ENABLED
