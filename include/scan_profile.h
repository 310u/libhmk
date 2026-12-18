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

#ifndef HMK_SCAN_PROFILE
#define HMK_SCAN_PROFILE 0
#endif

#if HMK_SCAN_PROFILE

#include <stdbool.h>
#include <stdint.h>

// Full scan-profile measurement is a diagnostic-only build option.  Keep all
// counters, ISR work and Raw HID command support compiled out when disabled.
#define SCAN_PROFILE_FORMAT_VERSION 1u
#define SCAN_PROFILE_REPORT_BYTES 64u
#define SCAN_PROFILE_PAYLOAD_BYTES 63u
#define SCAN_PROFILE_PAGE_HEADER_BYTES 16u
#define SCAN_PROFILE_PAGE_DATA_BYTES                                              \
  (SCAN_PROFILE_PAYLOAD_BYTES - SCAN_PROFILE_PAGE_HEADER_BYTES)
#define SCAN_PROFILE_MAX_PAGES 24u
#define SCAN_PROFILE_SNAPSHOT_DATA_SIZE                                           \
  (SCAN_PROFILE_MAX_PAGES * SCAN_PROFILE_PAGE_DATA_BYTES)

#define SCAN_PROFILE_OP_QUERY 0u
#define SCAN_PROFILE_OP_RESET 1u
#define SCAN_PROFILE_OP_COMMIT 2u
#define SCAN_PROFILE_OP_PAGE 3u

#define SCAN_PROFILE_FEATURE_SUPPORTED (1u << 0)
#define SCAN_PROFILE_FEATURE_SNAPSHOT (1u << 1)
#define SCAN_PROFILE_FEATURE_RESET (1u << 2)
#define SCAN_PROFILE_FEATURE_TASKS (1u << 3)

#define SCAN_PROFILE_FLAG_SNAPSHOT_VALID (1u << 0)
#define SCAN_PROFILE_FLAG_CLOCK_VALID (1u << 1)
#define SCAN_PROFILE_FLAG_CLOCK_READ_FAILED (1u << 2)
#define SCAN_PROFILE_FLAG_IRQ_GT_WALL (1u << 3)
#define SCAN_PROFILE_FLAG_UNCLASSIFIED_NEGATIVE (1u << 4)
#define SCAN_PROFILE_FLAG_DMA_ERROR (1u << 5)
#define SCAN_PROFILE_FLAG_DMA_OTHER (1u << 6)
#define SCAN_PROFILE_FLAG_HW_FALLBACK (1u << 7)
#define SCAN_PROFILE_FLAG_GENERATION_RESYNC (1u << 8)
#define SCAN_PROFILE_FLAG_FAST_TIMING_ANOMALY (1u << 9)
#define SCAN_PROFILE_FLAG_DIAGNOSTIC_MODE (1u << 10)

#define SCAN_PROFILE_ANOMALY_SEGMENT_IRQ_GT_WALL (1u << 0)
#define SCAN_PROFILE_ANOMALY_IRQ_GT_TOTAL (1u << 1)
#define SCAN_PROFILE_ANOMALY_UNCLASSIFIED_NEGATIVE (1u << 2)
#define SCAN_PROFILE_ANOMALY_TOTAL_ZERO (1u << 3)

#define SCAN_PROFILE_TASK_COUNT 15u
#define SCAN_PROFILE_TASK_RECORD_SIZE 56u
#define SCAN_PROFILE_TASK_RECORDS_OFFSET 272u
#define SCAN_PROFILE_SNAPSHOT_RESERVED_OFFSET                                    \
  (SCAN_PROFILE_TASK_RECORDS_OFFSET +                                             \
   SCAN_PROFILE_TASK_COUNT * SCAN_PROFILE_TASK_RECORD_SIZE)
// Serialized snapshot size actually used (272 + 15 * 56 = 1112 bytes,
// 24 pages); SCAN_PROFILE_SNAPSHOT_DATA_SIZE is the page capacity.
#define SCAN_PROFILE_SNAPSHOT_USED_BYTES SCAN_PROFILE_SNAPSHOT_RESERVED_OFFSET

_Static_assert(SCAN_PROFILE_SNAPSHOT_RESERVED_OFFSET <=                         \
                   SCAN_PROFILE_SNAPSHOT_DATA_SIZE,                              \
               "scan profile snapshot layout exceeds data area");

// Compact page header layout (all little-endian) in the 63-byte Raw HID
// payload that follows command id 170.
#define SCAN_PROFILE_PAGE_VERSION_OFFSET 0u
#define SCAN_PROFILE_PAGE_OPERATION_OFFSET 1u
#define SCAN_PROFILE_PAGE_INDEX_OFFSET 2u
#define SCAN_PROFILE_PAGE_COUNT_OFFSET 4u
#define SCAN_PROFILE_PAGE_DATA_BYTES_OFFSET 6u
#define SCAN_PROFILE_PAGE_SNAPSHOT_ID_OFFSET 8u
#define SCAN_PROFILE_PAGE_RESET_ID_OFFSET 12u
#define SCAN_PROFILE_PAGE_DATA_OFFSET SCAN_PROFILE_PAGE_HEADER_BYTES

// Control body used by QUERY, RESET and COMMIT responses (little-endian).
#define SCAN_PROFILE_CONTROL_FEATURES_OFFSET 0u
#define SCAN_PROFILE_CONTROL_CLOCK_HZ_OFFSET 4u
#define SCAN_PROFILE_CONTROL_STATE_FLAGS_OFFSET 8u
#define SCAN_PROFILE_CONTROL_SNAPSHOT_BYTES_OFFSET 12u
#define SCAN_PROFILE_CONTROL_MAX_PAGES_OFFSET 16u
#define SCAN_PROFILE_CONTROL_TASK_COUNT_OFFSET 18u
#define SCAN_PROFILE_CONTROL_TASK_RECORD_SIZE_OFFSET 19u

#define SCAN_PROFILE_BREAKDOWN_MAX_SEGMENTS 15u

typedef enum {
  SCAN_PROFILE_TASK_MAIN_USB_DIRECT = 0,
  SCAN_PROFILE_TASK_MAIN_ANALOG_TASK,
  SCAN_PROFILE_TASK_MATRIX_OUTSIDE_FAST,
  SCAN_PROFILE_TASK_MATRIX_FAST,
  SCAN_PROFILE_TASK_MAIN_HOUSEKEEPING,
  SCAN_PROFILE_TASK_MAIN_DIAGNOSTIC_MODE_TASK,
  SCAN_PROFILE_TASK_MAIN_COMMAND_DIRECT,
  SCAN_PROFILE_TASK_SCHEDULER_MANAGEMENT,
  SCAN_PROFILE_TASK_SCHEDULER_USB,
  SCAN_PROFILE_TASK_SCHEDULER_LAYOUT,
  SCAN_PROFILE_TASK_SCHEDULER_XINPUT,
  SCAN_PROFILE_TASK_SCHEDULER_JOYSTICK,
  SCAN_PROFILE_TASK_SCHEDULER_RGB,
  SCAN_PROFILE_TASK_SCHEDULER_COMMAND,
  SCAN_PROFILE_TASK_SCHEDULER_OTHER,
} scan_profile_task_id_t;

typedef enum {
  SCAN_PROFILE_DMA_IRQ_NORMAL = 0,
  SCAN_PROFILE_DMA_IRQ_ERROR,
  SCAN_PROFILE_DMA_IRQ_OTHER,
} scan_profile_dma_irq_outcome_t;

// The target is little-endian, but ISR counters are read as explicit 32-bit
// halves inside a sequence-lock read so a foreground reader can reject a torn
// 64-bit snapshot on a 32-bit MCU.
typedef struct {
  volatile uint32_t lo;
  volatile uint32_t hi;
} scan_profile_u64_state_t;

// This state is updated only by instrumented ISRs.  Individual ISR time can
// include a higher-priority interrupt that preempted it; only the outermost
// measured ISR elapsed time is accumulated in irq_outer_cycles and subtracted
// from foreground time.
typedef struct {
  volatile uint32_t irq_seq;
  volatile uint32_t irq_depth;
  volatile uint32_t irq_outer_start_cycle;
  scan_profile_u64_state_t irq_outer_cycles;
  volatile uint32_t dma_irq_total_count;
  volatile uint32_t dma_normal_count;
  volatile uint32_t dma_error_count;
  volatile uint32_t dma_other_count;
  scan_profile_u64_state_t dma_cycles;
  volatile uint32_t dma_max_cycles;
  volatile uint32_t timer_irq_count;
  scan_profile_u64_state_t timer_cycles;
  volatile uint32_t timer_max_cycles;
} scan_profile_isr_state_t;

extern scan_profile_isr_state_t scan_profile_isr_state;

uint32_t board_cycle_count(void);

static inline void scan_profile_compiler_barrier(void) {
#if defined(__GNUC__) || defined(__clang__)
  __asm__ volatile("" ::: "memory");
#endif
}

static inline void
scan_profile_state_u64_add(scan_profile_u64_state_t *state, uint32_t delta) {
  const uint32_t old_lo = state->lo;
  const uint32_t new_lo = old_lo + delta;
  if (new_lo < old_lo) {
    state->hi = state->hi + 1u;
  }
  state->lo = new_lo;
}

static inline uint64_t
scan_profile_state_u64_read(const scan_profile_u64_state_t *state) {
  uint32_t hi;
  uint32_t lo;
  uint32_t hi_again;
  uint32_t attempt = 0u;
  do {
    hi = state->hi;
    lo = state->lo;
    hi_again = state->hi;
    attempt++;
  } while (hi != hi_again && attempt < 16u);
  return ((uint64_t)hi_again << 32) | (uint64_t)lo;
}

static inline uint32_t scan_profile_isr_enter(void) {
  const uint32_t start_cycle = board_cycle_count();
  const uint32_t depth = scan_profile_isr_state.irq_depth;
  if (depth == 0u) {
    scan_profile_isr_state.irq_outer_start_cycle = start_cycle;
    scan_profile_compiler_barrier();
    scan_profile_isr_state.irq_seq++;
    scan_profile_compiler_barrier();
  }
  scan_profile_isr_state.irq_depth = depth + 1u;
  return start_cycle;
}

static inline uint32_t
scan_profile_isr_leave_prepare(uint32_t start_cycle, bool *outer_exit) {
  const uint32_t end_cycle = board_cycle_count();
  const uint32_t elapsed = end_cycle - start_cycle;
  const uint32_t depth = scan_profile_isr_state.irq_depth;
  *outer_exit = false;
  if (depth != 0u) {
    const uint32_t new_depth = depth - 1u;
    scan_profile_isr_state.irq_depth = new_depth;
    if (new_depth == 0u) {
      const uint32_t outer_elapsed =
          end_cycle - scan_profile_isr_state.irq_outer_start_cycle;
      scan_profile_state_u64_add(&scan_profile_isr_state.irq_outer_cycles,
                                 outer_elapsed);
      *outer_exit = true;
    }
  }
  return elapsed;
}

static inline void scan_profile_dma_isr_exit(
    uint32_t start_cycle, scan_profile_dma_irq_outcome_t outcome) {
  bool outer_exit = false;
  const uint32_t elapsed =
      scan_profile_isr_leave_prepare(start_cycle, &outer_exit);

  scan_profile_isr_state.dma_irq_total_count++;
  if (outcome == SCAN_PROFILE_DMA_IRQ_NORMAL) {
    scan_profile_isr_state.dma_normal_count++;
  } else if (outcome == SCAN_PROFILE_DMA_IRQ_ERROR) {
    scan_profile_isr_state.dma_error_count++;
  } else {
    scan_profile_isr_state.dma_other_count++;
  }
  scan_profile_state_u64_add(&scan_profile_isr_state.dma_cycles, elapsed);
  if (elapsed > scan_profile_isr_state.dma_max_cycles) {
    scan_profile_isr_state.dma_max_cycles = elapsed;
  }
  if (outer_exit) {
    scan_profile_compiler_barrier();
    scan_profile_isr_state.irq_seq++;
    scan_profile_compiler_barrier();
  }
}

static inline void scan_profile_timer_isr_exit(uint32_t start_cycle) {
  bool outer_exit = false;
  const uint32_t elapsed =
      scan_profile_isr_leave_prepare(start_cycle, &outer_exit);

  scan_profile_isr_state.timer_irq_count++;
  scan_profile_state_u64_add(&scan_profile_isr_state.timer_cycles, elapsed);
  if (elapsed > scan_profile_isr_state.timer_max_cycles) {
    scan_profile_isr_state.timer_max_cycles = elapsed;
  }
  if (outer_exit) {
    scan_profile_compiler_barrier();
    scan_profile_isr_state.irq_seq++;
    scan_profile_compiler_barrier();
  }
}

typedef struct {
  uint8_t task_id;
  uint32_t reset_id;
  uint32_t start_cycle;
  uint64_t start_irq_cycles;
  bool pair_valid;
  bool timing_valid;
  uint32_t end_cycle;
  uint64_t end_irq_cycles;
  bool ended;
} scan_profile_scope_t;

typedef struct {
  scan_profile_scope_t scope;
  uint32_t delay_us;
  bool delay_ge_period;
  bool overdue_at_start;
  uint32_t deadline_crossed;
  uint32_t budget_break;
} scan_profile_task_scope_t;

typedef struct {
  uint32_t reset_id;
  uint32_t start_cycle;
  uint64_t start_irq_cycles;
  uint64_t child_wall_cycles;
  uint64_t child_irq_cycles;
  bool pair_valid;
  bool child_invalid;
  bool closed;
} scan_profile_parent_t;

typedef struct {
  uint32_t generation;
  uint32_t planned_generation;
  uint32_t first_deadline_generation;
  bool overdue;
  bool valid;
} scan_profile_matrix_deadline_t;

typedef struct {
  uint64_t wall_cycles;
  uint64_t irq_cycles;
} scan_profile_segment_t;

typedef struct {
  uint64_t total_cycles;
  uint64_t irq_cycles;
  uint32_t segment_count;
  scan_profile_segment_t segments[SCAN_PROFILE_BREAKDOWN_MAX_SEGMENTS];
} scan_profile_breakdown_input_t;

typedef struct {
  uint64_t irq_cycles;
  uint64_t foreground_net_cycles;
  uint64_t segment_net_cycles[SCAN_PROFILE_BREAKDOWN_MAX_SEGMENTS];
  int64_t unclassified_cycles;
  int32_t unclassified_permille;
  uint32_t irq_permille;
  uint32_t segment_net_permille[SCAN_PROFILE_BREAKDOWN_MAX_SEGMENTS];
  uint32_t anomaly_flags;
  bool unclassified_negative;
} scan_profile_breakdown_t;

typedef struct {
  uint32_t full_scan_generation;
  uint32_t matrix_scan_count;
  uint32_t missed_generation_count;
  uint32_t matrix_processing_divider;
  uint32_t adc_start_path;
  uint32_t hw_fallback_count;
  uint32_t analog_dma_error_count;
  bool diagnostic_mode_active;
} scan_profile_snapshot_source_t;

// Pure calculation helpers (also covered by native tests).
uint64_t scan_profile_cycle_delta(uint32_t current_cycle,
                                  uint32_t previous_cycle);
// Accumulate one short 32-bit delta into *elapsed_cycles and return the
// delta added.  A gap >= 2^31 cycles is ambiguous (whole wraps cannot be
// distinguished) and increments *ambiguous_wrap_count when non-NULL.
uint64_t scan_profile_observe_cycles(uint64_t *elapsed_cycles,
                                     uint32_t *last_cycle,
                                     uint32_t now_cycle,
                                     uint32_t *ambiguous_wrap_count);
uint32_t scan_profile_threshold_cycles(uint32_t clock_hz,
                                       uint32_t tenths_of_us);
uint32_t scan_profile_task_delay_us(uint32_t elapsed_us, uint32_t interval_us,
                                    bool *delay_ge_period);
void scan_profile_classify_generation_lag(
    uint32_t generation, uint32_t planned_generation,
    uint32_t last_seen_generation, uint32_t divider,
    uint32_t *lag_bin, bool *generation_resync);
void scan_profile_matrix_deadline_capture(
    scan_profile_matrix_deadline_t *out, uint32_t generation,
    uint32_t planned_generation, uint32_t divider);
uint32_t scan_profile_matrix_deadline_crossed_count(
    const scan_profile_matrix_deadline_t *start, uint32_t end_generation,
    uint32_t divider);
void scan_profile_compute_breakdown(const scan_profile_breakdown_input_t *input,
                                    scan_profile_breakdown_t *output);

// Live measurement hooks.
void scan_profile_init(void);
void scan_profile_poll(void);
void scan_profile_main_loop(bool diagnostic_mode_active);
void scan_profile_reset_all(void);

void scan_profile_scope_begin(scan_profile_scope_t *scope, uint8_t task_id);
void scan_profile_scope_end(scan_profile_scope_t *scope);

void scan_profile_task_begin(scan_profile_task_scope_t *scope, uint8_t task_id);
void scan_profile_task_mark_end(scan_profile_task_scope_t *scope);
void scan_profile_task_commit(scan_profile_task_scope_t *scope,
                              uint32_t delay_us, bool delay_ge_period,
                              uint32_t overdue_at_start,
                              uint32_t deadline_crossed,
                              uint32_t budget_break);

void scan_profile_parent_begin(scan_profile_parent_t *parent);
void scan_profile_parent_end(scan_profile_parent_t *parent,
                             uint8_t remainder_task_id);

void scan_profile_matrix_task_call(void);
void scan_profile_matrix_task_executed(void);
void scan_profile_matrix_task_pre_schedule_return(void);
void scan_profile_matrix_task_other_return(void);
void scan_profile_matrix_generation_resync(void);
void scan_profile_fast_begin(uint32_t generation, uint32_t planned_generation,
                             uint32_t last_seen_generation, uint32_t divider);
void scan_profile_fast_end(void);

// Raw HID command 170 (HMK_SCAN_PROFILE=1 only).  Responses are explicit
// little-endian fixed-width pages of SCAN_PROFILE_PAYLOAD_BYTES bytes.
bool scan_profile_command_query(uint8_t *payload);
// Fills the control response after the caller ran scan_profile_reset_all().
bool scan_profile_command_reset_response(uint8_t *payload);
bool scan_profile_command_commit(const scan_profile_snapshot_source_t *source,
                                 uint8_t *payload);
bool scan_profile_command_read_page(uint16_t page_index,
                                    uint32_t expected_snapshot_id,
                                    uint8_t *payload);

#endif
