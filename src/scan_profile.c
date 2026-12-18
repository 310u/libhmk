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

#include "scan_profile.h"

#if HMK_SCAN_PROFILE

#include <stddef.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Internal state.  Everything in this translation unit is compiled out when
// HMK_SCAN_PROFILE=0, so a normal build carries no counters or RAM for it.
// ---------------------------------------------------------------------------

#define SCAN_PROFILE_PARENT_STACK_DEPTH 8u
#define SCAN_PROFILE_PAIR_READ_ATTEMPTS 16u
#define SCAN_PROFILE_CONTROL_BYTES 20u
#define SCAN_PROFILE_AMBIGUOUS_DELTA 0x80000000u

scan_profile_isr_state_t scan_profile_isr_state;

typedef struct {
  uint32_t calls;
  uint32_t budget_breaks;
  uint64_t wall_cycles;
  uint64_t irq_cycles;
  uint32_t max_wall_cycles;
  uint32_t max_net_cycles;
  uint64_t delay_total_us;
  uint32_t delay_max_us;
  uint32_t delay_ge_period_count;
  uint32_t deadline_crossed_count;
  uint32_t overdue_at_start_count;
} scan_profile_task_record_t;

typedef struct {
  // Elapsed-time continuity: short 32-bit deltas are accumulated into a
  // 64-bit total by foreground polling, so the ~19.88 s wrap at 216 MHz is
  // never lost even while the host is stopped.
  uint64_t elapsed_cycles;
  uint32_t last_cycle;
  bool last_cycle_valid;
  uint32_t ambiguous_wrap_count;

  uint32_t reset_id;
  uint32_t snapshot_id;
  uint32_t snapshot_reset_id;
  bool snapshot_valid;
  uint8_t snapshot_data[SCAN_PROFILE_SNAPSHOT_DATA_SIZE];

  uint32_t read_fail_count;
  uint32_t irq_gt_wall_count;
  uint32_t pair_mismatch_count;

  uint32_t matrix_calls;
  uint32_t matrix_executed;
  uint32_t matrix_pre_schedule_returns;
  uint32_t matrix_other_returns;
  uint32_t matrix_resyncs;
  uint32_t lag_bins[4];

  uint32_t fast_count;
  uint64_t fast_wall_cycles;
  uint64_t fast_irq_cycles;
  uint32_t fast_max_wall_cycles;
  uint32_t fast_max_net_cycles;
  // Active Fast scan (between fast_begin and fast_end).
  bool fast_active;
  bool fast_pair_valid;
  uint32_t fast_reset_id;
  uint32_t fast_start_cycle;
  uint64_t fast_start_irq_cycles;
  // Previous completed Fast scan, for gap/period pairing.  Invalidated on
  // reset so pairs never span a reset boundary.
  bool fast_prev_valid;
  uint32_t fast_prev_start_cycle;
  uint32_t fast_prev_end_cycle;
  uint64_t fast_prev_end_irq_cycles;
  uint32_t fast_prev_duration_cycles;

  uint32_t gap_count;
  uint64_t gap_cycles;
  uint64_t gap_irq_cycles;
  uint32_t gap_max_cycles;
  uint32_t gap_gt_62p5_count;
  uint32_t gap_gt_125_count;
  uint32_t gap_gt_250_count;

  uint32_t period_count;
  uint64_t period_cycles;
  uint32_t period_max_cycles;
  uint32_t period_gt_62p5_count;
  uint32_t period_gt_125_count;
  uint32_t period_gt_250_count;

  uint32_t budget_breaks_total;
  bool diagnostic_mode_active;
  uint64_t main_loop_count;

  // Last source values seen at commit, for QUERY state flags.
  uint32_t last_adc_start_path;
  uint32_t last_hw_fallback_count;

  scan_profile_task_record_t tasks[SCAN_PROFILE_TASK_COUNT];
  scan_profile_parent_t *parent_stack[SCAN_PROFILE_PARENT_STACK_DEPTH];
  uint32_t parent_depth;
} scan_profile_state_t;

static scan_profile_state_t scan_profile_state;

static uint32_t scan_profile_clock_hz(void) {
#if defined(F_CPU) && F_CPU > 0
  return (uint32_t)F_CPU;
#else
  return 216000000u;
#endif
}

// ---------------------------------------------------------------------------
// Pure calculation helpers
// ---------------------------------------------------------------------------

uint64_t scan_profile_cycle_delta(uint32_t current_cycle,
                                  uint32_t previous_cycle) {
  return (uint64_t)(current_cycle - previous_cycle);
}

uint64_t scan_profile_observe_cycles(uint64_t *elapsed_cycles,
                                     uint32_t *last_cycle,
                                     uint32_t now_cycle,
                                     uint32_t *ambiguous_wrap_count) {
  if (elapsed_cycles == NULL || last_cycle == NULL) {
    return 0u;
  }
  const uint32_t delta = now_cycle - *last_cycle;
  // A single observation gap of half the counter range or more cannot be
  // distinguished from additional whole wraps; record it instead of silently
  // trusting the modulo delta.  Foreground polling keeps gaps far below
  // this in normal operation.
  if (delta >= SCAN_PROFILE_AMBIGUOUS_DELTA &&
      ambiguous_wrap_count != NULL) {
    *ambiguous_wrap_count = *ambiguous_wrap_count + 1u;
  }
  *elapsed_cycles = *elapsed_cycles + (uint64_t)delta;
  *last_cycle = now_cycle;
  return (uint64_t)delta;
}

uint32_t scan_profile_threshold_cycles(uint32_t clock_hz,
                                       uint32_t tenths_of_us) {
  // tenths_of_us: 625 = 62.5 us, 1250 = 125 us, 2500 = 250 us.
  // cycles = clock_hz * tenths_of_us / 10,000,000, rounded to nearest.
  const uint64_t numerator =
      (uint64_t)clock_hz * (uint64_t)tenths_of_us + 5000000u;
  const uint64_t cycles = numerator / 10000000u;
  return cycles > UINT32_MAX ? UINT32_MAX : (uint32_t)cycles;
}

uint32_t scan_profile_task_delay_us(uint32_t elapsed_us, uint32_t interval_us,
                                    bool *delay_ge_period) {
  uint32_t delay_us = 0u;
  if (interval_us != 0u && elapsed_us > interval_us) {
    delay_us = elapsed_us - interval_us;
  }
  if (delay_ge_period != NULL) {
    *delay_ge_period = interval_us != 0u && delay_us >= interval_us;
  }
  return delay_us;
}

void scan_profile_classify_generation_lag(uint32_t generation,
                                          uint32_t planned_generation,
                                          uint32_t last_seen_generation,
                                          uint32_t divider,
                                          uint32_t *lag_bin,
                                          bool *generation_resync) {
  const uint32_t effective_divider = divider == 0u ? 1u : divider;
  bool resync = false;
  uint32_t bin = 0u;

  // Signed differences keep genuine 32-bit generation wrap working while a
  // generation counter that moved backwards (analog resync/restart) is
  // reported separately instead of as a huge lag.
  if ((int32_t)(generation - last_seen_generation) < 0) {
    resync = true;
  } else if ((int32_t)(generation - planned_generation) < 0) {
    // The planned generation is still in the future at Fast start: the
    // schedule is stale relative to the generation counter (resync), not a
    // negative lag.
    resync = true;
  } else {
    const uint32_t lag =
        (generation - planned_generation) / effective_divider;
    bin = lag > 3u ? 3u : lag;
  }

  if (lag_bin != NULL) {
    *lag_bin = bin;
  }
  if (generation_resync != NULL) {
    *generation_resync = resync;
  }
}

void scan_profile_matrix_deadline_capture(
    scan_profile_matrix_deadline_t *out, uint32_t generation,
    uint32_t planned_generation, uint32_t divider) {
  if (out == NULL) {
    return;
  }
  const uint32_t effective_divider = divider == 0u ? 1u : divider;
  out->generation = generation;
  out->planned_generation = planned_generation;
  out->valid = true;
  if ((int32_t)(generation - planned_generation) >= 0) {
    // The planned generation is already due at task start.  It is counted
    // once as overdue_at_start; the first deadline that can still be
    // crossed during the task is the next scheduled generation after the
    // current one, so the two counts never overlap.
    out->overdue = true;
    const uint32_t steps =
        (generation - planned_generation) / effective_divider + 1u;
    out->first_deadline_generation =
        planned_generation + steps * effective_divider;
  } else {
    out->overdue = false;
    out->first_deadline_generation = planned_generation;
  }
}

uint32_t scan_profile_matrix_deadline_crossed_count(
    const scan_profile_matrix_deadline_t *start, uint32_t end_generation,
    uint32_t divider) {
  if (start == NULL || !start->valid) {
    return 0u;
  }
  const uint32_t effective_divider = divider == 0u ? 1u : divider;
  const int32_t delta =
      (int32_t)(end_generation - start->first_deadline_generation);
  if (delta < 0) {
    return 0u;
  }
  return (uint32_t)delta / effective_divider + 1u;
}

static int64_t scan_profile_clamp_i64(uint64_t value) {
  return value > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)value;
}

static uint32_t scan_profile_permille(uint64_t part, uint64_t total) {
  if (total == 0u) {
    return 0u;
  }
  const uint64_t scaled = part > UINT64_MAX / 1000u
                              ? UINT64_MAX
                              : (part * 1000u + total / 2u) / total;
  return scaled > UINT32_MAX ? UINT32_MAX : (uint32_t)scaled;
}

void scan_profile_compute_breakdown(
    const scan_profile_breakdown_input_t *input,
    scan_profile_breakdown_t *output) {
  if (output == NULL) {
    return;
  }
  memset(output, 0, sizeof(*output));
  if (input == NULL) {
    output->anomaly_flags = SCAN_PROFILE_ANOMALY_TOTAL_ZERO;
    return;
  }

  uint32_t segment_count = input->segment_count;
  if (segment_count > SCAN_PROFILE_BREAKDOWN_MAX_SEGMENTS) {
    segment_count = SCAN_PROFILE_BREAKDOWN_MAX_SEGMENTS;
  }

  output->irq_cycles = input->irq_cycles;
  if (input->total_cycles == 0u) {
    output->anomaly_flags |= SCAN_PROFILE_ANOMALY_TOTAL_ZERO;
  }
  if (input->irq_cycles > input->total_cycles) {
    output->anomaly_flags |= SCAN_PROFILE_ANOMALY_IRQ_GT_TOTAL;
  }

  // Unclassified net time is computed algebraically (not clamped):
  //   unclassified = T - I - sum(segment_wall - segment_irq)
  // so a segment whose IRQ exceeds its wall, or segments that over-cover
  // the window, surface as anomalies instead of being rounded to zero.
  int64_t unclassified = scan_profile_clamp_i64(input->total_cycles) -
                         scan_profile_clamp_i64(input->irq_cycles);
  uint64_t foreground_net = 0u;
  for (uint32_t i = 0u; i < segment_count; i++) {
    const uint64_t wall = input->segments[i].wall_cycles;
    const uint64_t irq = input->segments[i].irq_cycles;
    if (irq > wall) {
      output->anomaly_flags |= SCAN_PROFILE_ANOMALY_SEGMENT_IRQ_GT_WALL;
      output->segment_net_cycles[i] = 0u;
    } else {
      output->segment_net_cycles[i] = wall - irq;
      foreground_net += wall - irq;
    }
    unclassified -= scan_profile_clamp_i64(wall) -
                    scan_profile_clamp_i64(irq);
  }
  output->foreground_net_cycles = foreground_net;
  output->unclassified_cycles = unclassified;
  output->unclassified_negative = unclassified < 0;
  if (output->unclassified_negative) {
    output->anomaly_flags |= SCAN_PROFILE_ANOMALY_UNCLASSIFIED_NEGATIVE;
  }

  output->irq_permille =
      scan_profile_permille(input->irq_cycles, input->total_cycles);
  for (uint32_t i = 0u; i < segment_count; i++) {
    output->segment_net_permille[i] = scan_profile_permille(
        output->segment_net_cycles[i], input->total_cycles);
  }
  if (input->total_cycles != 0u) {
    int64_t permille = 0;
    if (unclassified >= 0) {
      permille =
          (int64_t)scan_profile_permille((uint64_t)unclassified,
                                         input->total_cycles);
    } else {
      const uint64_t magnitude = (uint64_t)(-(unclassified + 1)) + 1u;
      permille = -(int64_t)scan_profile_permille(magnitude,
                                                 input->total_cycles);
    }
    output->unclassified_permille =
        permille > INT32_MAX ? INT32_MAX
        : permille < INT32_MIN ? INT32_MIN
                               : (int32_t)permille;
  }
}

// ---------------------------------------------------------------------------
// Consistent foreground reads of ISR state
// ---------------------------------------------------------------------------

// Read (cycle, outermost-IRQ cycles) as a consistent pair.  The ISR sequence
// counter is odd while a measured ISR is active and changes on every outer
// enter/leave, so a foreground read preempted by an ISR is detected and
// retried a bounded number of times; failure is recorded, never spun on.
static bool scan_profile_read_pair(uint32_t *cycle, uint64_t *irq_cycles) {
  for (uint32_t attempt = 0u; attempt < SCAN_PROFILE_PAIR_READ_ATTEMPTS;
       attempt++) {
    const uint32_t seq_before = scan_profile_isr_state.irq_seq;
    scan_profile_compiler_barrier();
    const uint32_t now = board_cycle_count();
    const uint64_t irq =
        scan_profile_state_u64_read(&scan_profile_isr_state.irq_outer_cycles);
    scan_profile_compiler_barrier();
    const uint32_t seq_after = scan_profile_isr_state.irq_seq;
    if (seq_before == seq_after && (seq_before & 1u) == 0u) {
      *cycle = now;
      *irq_cycles = irq;
      return true;
    }
  }
  scan_profile_state.read_fail_count++;
  return false;
}

typedef struct {
  uint64_t irq_outer_cycles;
  uint32_t dma_total_count;
  uint32_t dma_normal_count;
  uint32_t dma_error_count;
  uint32_t dma_other_count;
  uint64_t dma_cycles;
  uint32_t dma_max_cycles;
  uint32_t timer_count;
  uint64_t timer_cycles;
  uint32_t timer_max_cycles;
} scan_profile_isr_snapshot_t;

static bool
scan_profile_read_isr_snapshot(scan_profile_isr_snapshot_t *out) {
  for (uint32_t attempt = 0u; attempt < SCAN_PROFILE_PAIR_READ_ATTEMPTS;
       attempt++) {
    const uint32_t seq_before = scan_profile_isr_state.irq_seq;
    scan_profile_compiler_barrier();
    out->irq_outer_cycles =
        scan_profile_state_u64_read(&scan_profile_isr_state.irq_outer_cycles);
    out->dma_total_count = scan_profile_isr_state.dma_irq_total_count;
    out->dma_normal_count = scan_profile_isr_state.dma_normal_count;
    out->dma_error_count = scan_profile_isr_state.dma_error_count;
    out->dma_other_count = scan_profile_isr_state.dma_other_count;
    out->dma_cycles =
        scan_profile_state_u64_read(&scan_profile_isr_state.dma_cycles);
    out->dma_max_cycles = scan_profile_isr_state.dma_max_cycles;
    out->timer_count = scan_profile_isr_state.timer_irq_count;
    out->timer_cycles =
        scan_profile_state_u64_read(&scan_profile_isr_state.timer_cycles);
    out->timer_max_cycles = scan_profile_isr_state.timer_max_cycles;
    scan_profile_compiler_barrier();
    const uint32_t seq_after = scan_profile_isr_state.irq_seq;
    if (seq_before == seq_after && (seq_before & 1u) == 0u) {
      return true;
    }
  }
  scan_profile_state.read_fail_count++;
  return false;
}

// Short interrupt lock used only to clear the ISR counters during reset.
// The large foreground state is cleared outside this section.
static uint32_t scan_profile_irq_lock(void) {
#if defined(__arm__) || defined(__ARM_ARCH)
  uint32_t primask;
  __asm__ volatile("mrs %0, primask\n\tcpsid i" : "=r"(primask) :: "memory");
  return primask;
#else
  return 0u;
#endif
}

static void scan_profile_irq_unlock(uint32_t primask) {
#if defined(__arm__) || defined(__ARM_ARCH)
  if ((primask & 1u) == 0u) {
    __asm__ volatile("cpsie i" ::: "memory");
  }
#else
  (void)primask;
#endif
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

void scan_profile_poll(void) {
  const uint32_t now = board_cycle_count();
  if (!scan_profile_state.last_cycle_valid) {
    scan_profile_state.last_cycle = now;
    scan_profile_state.last_cycle_valid = true;
    return;
  }
  (void)scan_profile_observe_cycles(&scan_profile_state.elapsed_cycles,
                                    &scan_profile_state.last_cycle, now,
                                    &scan_profile_state.ambiguous_wrap_count);
}

void scan_profile_main_loop(bool diagnostic_mode_active) {
  scan_profile_state.main_loop_count++;
  scan_profile_state.diagnostic_mode_active = diagnostic_mode_active;
  scan_profile_poll();
}

void scan_profile_init(void) {
  memset(&scan_profile_state, 0, sizeof(scan_profile_state));
  const uint32_t primask = scan_profile_irq_lock();
  memset(&scan_profile_isr_state, 0, sizeof(scan_profile_isr_state));
  scan_profile_irq_unlock(primask);
  scan_profile_state.last_cycle = board_cycle_count();
  scan_profile_state.last_cycle_valid = true;
}

void scan_profile_reset_all(void) {
  scan_profile_state_t *state = &scan_profile_state;
  // Bump the generation first: any scope/parent/Fast interval that began
  // before the reset (including the command task issuing it) is discarded
  // when it ends, instead of writing old values into the new epoch.
  state->reset_id++;
  state->snapshot_valid = false;
  // snapshot_id is intentionally kept monotonic so stale pages from before
  // the reset can never match a later snapshot.

  const bool diagnostic_mode_active = state->diagnostic_mode_active;
  const uint32_t reset_id = state->reset_id;
  const uint32_t snapshot_id = state->snapshot_id;
  const uint32_t last_adc_start_path = state->last_adc_start_path;
  const uint32_t last_hw_fallback_count = state->last_hw_fallback_count;
  // Clear all foreground statistics (including the snapshot buffer) with
  // interrupts enabled; this is the large memset that must not sit inside
  // an interrupt-disabled section.
  memset(state, 0, sizeof(*state));
  state->reset_id = reset_id;
  state->snapshot_id = snapshot_id;
  state->diagnostic_mode_active = diagnostic_mode_active;
  state->last_adc_start_path = last_adc_start_path;
  state->last_hw_fallback_count = last_hw_fallback_count;

  // Short consistent clear of the ISR counters only.  Foreground code runs
  // with no measured ISR active on this single-core target, so depth and
  // the sequence counter return to their idle values here.
  const uint32_t primask = scan_profile_irq_lock();
  scan_profile_isr_state.irq_seq = 0u;
  scan_profile_isr_state.irq_depth = 0u;
  scan_profile_isr_state.irq_outer_start_cycle = 0u;
  scan_profile_isr_state.irq_outer_cycles.lo = 0u;
  scan_profile_isr_state.irq_outer_cycles.hi = 0u;
  scan_profile_isr_state.dma_irq_total_count = 0u;
  scan_profile_isr_state.dma_normal_count = 0u;
  scan_profile_isr_state.dma_error_count = 0u;
  scan_profile_isr_state.dma_other_count = 0u;
  scan_profile_isr_state.dma_cycles.lo = 0u;
  scan_profile_isr_state.dma_cycles.hi = 0u;
  scan_profile_isr_state.dma_max_cycles = 0u;
  scan_profile_isr_state.timer_irq_count = 0u;
  scan_profile_isr_state.timer_cycles.lo = 0u;
  scan_profile_isr_state.timer_cycles.hi = 0u;
  scan_profile_isr_state.timer_max_cycles = 0u;
  scan_profile_irq_unlock(primask);

  state->last_cycle = board_cycle_count();
  state->last_cycle_valid = true;
}

// ---------------------------------------------------------------------------
// Task accounting shared by scopes, task scopes, parents and Fast
// ---------------------------------------------------------------------------

static void scan_profile_notify_parent(uint64_t wall_cycles,
                                       uint64_t irq_cycles,
                                       uint32_t reset_id) {
  scan_profile_state_t *state = &scan_profile_state;
  if (state->parent_depth == 0u) {
    return;
  }
  scan_profile_parent_t *parent =
      state->parent_stack[state->parent_depth - 1u];
  if (parent == NULL || parent->closed || parent->reset_id != reset_id) {
    return;
  }
  parent->child_wall_cycles += wall_cycles;
  parent->child_irq_cycles += irq_cycles;
  if (irq_cycles > wall_cycles) {
    parent->child_invalid = true;
  }
}

// Record one measured interval into a task record.  IRQ greater than wall
// is kept as measured (wall/irq totals are not clamped) and counted as an
// anomaly; only the net maximum skips the impossible negative net.
static void scan_profile_record_task(uint8_t task_id, uint64_t wall_cycles,
                                     uint64_t irq_cycles) {
  if (task_id >= SCAN_PROFILE_TASK_COUNT) {
    return;
  }
  scan_profile_task_record_t *record = &scan_profile_state.tasks[task_id];
  record->calls++;
  record->wall_cycles += wall_cycles;
  record->irq_cycles += irq_cycles;
  const uint32_t wall32 =
      wall_cycles > UINT32_MAX ? UINT32_MAX : (uint32_t)wall_cycles;
  if (wall32 > record->max_wall_cycles) {
    record->max_wall_cycles = wall32;
  }
  if (irq_cycles > wall_cycles) {
    scan_profile_state.irq_gt_wall_count++;
  } else {
    const uint64_t net = wall_cycles - irq_cycles;
    const uint32_t net32 = net > UINT32_MAX ? UINT32_MAX : (uint32_t)net;
    if (net32 > record->max_net_cycles) {
      record->max_net_cycles = net32;
    }
  }
}

void scan_profile_scope_begin(scan_profile_scope_t *scope, uint8_t task_id) {
  if (scope == NULL) {
    return;
  }
  memset(scope, 0, sizeof(*scope));
  scope->task_id = task_id;
  scope->reset_id = scan_profile_state.reset_id;
  if (task_id >= SCAN_PROFILE_TASK_COUNT) {
    scope->pair_valid = false;
    scope->timing_valid = false;
    return;
  }
  scope->pair_valid =
      scan_profile_read_pair(&scope->start_cycle, &scope->start_irq_cycles);
  scope->timing_valid = scope->pair_valid;
}

// Capture the end pair once.  Returns false when the interval must be
// discarded (invalid begin, reset crossed, or inconsistent IRQ total).
static bool scan_profile_scope_capture_end(scan_profile_scope_t *scope,
                                           uint64_t *wall_cycles,
                                           uint64_t *irq_cycles) {
  if (scope->ended) {
    // End pair was already captured by scan_profile_task_mark_end.
    if (!scope->timing_valid ||
        scope->reset_id != scan_profile_state.reset_id) {
      return false;
    }
  } else {
    scope->ended = true;
    if (!scope->pair_valid ||
        scope->reset_id != scan_profile_state.reset_id) {
      scope->timing_valid = false;
      return false;
    }
    if (!scan_profile_read_pair(&scope->end_cycle,
                                &scope->end_irq_cycles)) {
      scope->timing_valid = false;
      return false;
    }
  }
  if (scope->end_irq_cycles < scope->start_irq_cycles) {
    // IRQ total went backwards inside one reset epoch: inconsistent pair.
    scan_profile_state.pair_mismatch_count++;
    scope->timing_valid = false;
    return false;
  }
  *wall_cycles =
      scan_profile_cycle_delta(scope->end_cycle, scope->start_cycle);
  *irq_cycles = scope->end_irq_cycles - scope->start_irq_cycles;
  return true;
}

void scan_profile_scope_end(scan_profile_scope_t *scope) {
  if (scope == NULL) {
    return;
  }
  uint64_t wall_cycles = 0u;
  uint64_t irq_cycles = 0u;
  if (!scan_profile_scope_capture_end(scope, &wall_cycles, &irq_cycles)) {
    return;
  }
  scan_profile_record_task(scope->task_id, wall_cycles, irq_cycles);
  scan_profile_notify_parent(wall_cycles, irq_cycles, scope->reset_id);
}

void scan_profile_task_begin(scan_profile_task_scope_t *scope,
                             uint8_t task_id) {
  if (scope == NULL) {
    return;
  }
  memset(scope, 0, sizeof(*scope));
  scan_profile_scope_begin(&scope->scope, task_id);
}

void scan_profile_task_mark_end(scan_profile_task_scope_t *scope) {
  if (scope == NULL || scope->scope.ended) {
    return;
  }
  scope->scope.ended = true;
  if (!scope->scope.pair_valid ||
      scope->scope.reset_id != scan_profile_state.reset_id) {
    scope->scope.timing_valid = false;
    return;
  }
  if (!scan_profile_read_pair(&scope->scope.end_cycle,
                              &scope->scope.end_irq_cycles)) {
    scope->scope.timing_valid = false;
  }
}

void scan_profile_task_commit(scan_profile_task_scope_t *scope,
                              uint32_t delay_us, bool delay_ge_period,
                              uint32_t overdue_at_start,
                              uint32_t deadline_crossed,
                              uint32_t budget_break) {
  if (scope == NULL) {
    return;
  }
  scope->delay_us = delay_us;
  scope->delay_ge_period = delay_ge_period;
  scope->overdue_at_start = overdue_at_start != 0u;
  scope->deadline_crossed = deadline_crossed;
  scope->budget_break = budget_break;

  uint64_t wall_cycles = 0u;
  uint64_t irq_cycles = 0u;
  if (!scan_profile_scope_capture_end(&scope->scope, &wall_cycles,
                                      &irq_cycles)) {
    return;
  }
  const uint8_t task_id = scope->scope.task_id;
  scan_profile_record_task(task_id, wall_cycles, irq_cycles);
  if (task_id < SCAN_PROFILE_TASK_COUNT) {
    scan_profile_task_record_t *record = &scan_profile_state.tasks[task_id];
    record->delay_total_us += (uint64_t)delay_us;
    if (delay_us > record->delay_max_us) {
      record->delay_max_us = delay_us;
    }
    if (delay_ge_period) {
      record->delay_ge_period_count++;
    }
    record->deadline_crossed_count += deadline_crossed;
    record->overdue_at_start_count += overdue_at_start;
    record->budget_breaks += budget_break;
  }
  scan_profile_state.budget_breaks_total += budget_break;
  scan_profile_notify_parent(wall_cycles, irq_cycles, scope->scope.reset_id);
}

void scan_profile_parent_begin(scan_profile_parent_t *parent) {
  if (parent == NULL) {
    return;
  }
  memset(parent, 0, sizeof(*parent));
  parent->reset_id = scan_profile_state.reset_id;
  parent->pair_valid =
      scan_profile_read_pair(&parent->start_cycle,
                             &parent->start_irq_cycles);
  scan_profile_state_t *state = &scan_profile_state;
  if (state->parent_depth < SCAN_PROFILE_PARENT_STACK_DEPTH) {
    state->parent_stack[state->parent_depth] = parent;
    state->parent_depth++;
  } else {
    parent->child_invalid = true;
    state->pair_mismatch_count++;
  }
}

void scan_profile_parent_end(scan_profile_parent_t *parent,
                             uint8_t remainder_task_id) {
  if (parent == NULL || parent->closed) {
    return;
  }
  parent->closed = true;

  // Remove this parent from the stack wherever it sits (a reset may have
  // cleared the stack while this parent was still open).
  scan_profile_state_t *state = &scan_profile_state;
  for (uint32_t i = 0u; i < state->parent_depth; i++) {
    if (state->parent_stack[i] == parent) {
      for (uint32_t j = i + 1u; j < state->parent_depth; j++) {
        state->parent_stack[j - 1u] = state->parent_stack[j];
      }
      state->parent_depth--;
      break;
    }
  }

  if (!parent->pair_valid || parent->reset_id != state->reset_id) {
    return;
  }
  uint32_t end_cycle = 0u;
  uint64_t end_irq_cycles = 0u;
  if (!scan_profile_read_pair(&end_cycle, &end_irq_cycles)) {
    return;
  }
  if (end_irq_cycles < parent->start_irq_cycles) {
    state->pair_mismatch_count++;
    return;
  }
  const uint64_t wall_cycles =
      scan_profile_cycle_delta(end_cycle, parent->start_cycle);
  const uint64_t irq_cycles = end_irq_cycles - parent->start_irq_cycles;

  // The remainder is what the parent spent outside its measured children;
  // children were already recorded under their own task ids, so recording
  // only the remainder avoids parent/child double counting.
  if (parent->child_invalid || parent->child_wall_cycles > wall_cycles ||
      parent->child_irq_cycles > irq_cycles ||
      (irq_cycles - parent->child_irq_cycles) >
          (wall_cycles - parent->child_wall_cycles)) {
    state->pair_mismatch_count++;
    if (parent->child_wall_cycles <= wall_cycles &&
        parent->child_irq_cycles <= irq_cycles &&
        (irq_cycles - parent->child_irq_cycles) >
            (wall_cycles - parent->child_wall_cycles)) {
      state->irq_gt_wall_count++;
    }
  } else {
    scan_profile_record_task(remainder_task_id,
                             wall_cycles - parent->child_wall_cycles,
                             irq_cycles - parent->child_irq_cycles);
  }

  // A grandparent, if any, sees the whole parent interval as one child.
  scan_profile_notify_parent(wall_cycles, irq_cycles, parent->reset_id);
}

// ---------------------------------------------------------------------------
// Matrix / Fast hooks
// ---------------------------------------------------------------------------

void scan_profile_matrix_task_call(void) {
  scan_profile_state.matrix_calls++;
}

void scan_profile_matrix_task_executed(void) {
  scan_profile_state.matrix_executed++;
}

void scan_profile_matrix_task_pre_schedule_return(void) {
  scan_profile_state.matrix_pre_schedule_returns++;
}

void scan_profile_matrix_task_other_return(void) {
  scan_profile_state.matrix_other_returns++;
}

void scan_profile_matrix_generation_resync(void) {
  scan_profile_state.matrix_resyncs++;
  // A resync also breaks Fast gap/period pairing.
  scan_profile_state.fast_prev_valid = false;
}

static void scan_profile_count_thresholds(uint32_t cycles,
                                          uint32_t *gt_62p5,
                                          uint32_t *gt_125,
                                          uint32_t *gt_250) {
  const uint32_t clock_hz = scan_profile_clock_hz();
  if (cycles > scan_profile_threshold_cycles(clock_hz, 625u)) {
    *gt_62p5 = *gt_62p5 + 1u;
  }
  if (cycles > scan_profile_threshold_cycles(clock_hz, 1250u)) {
    *gt_125 = *gt_125 + 1u;
  }
  if (cycles > scan_profile_threshold_cycles(clock_hz, 2500u)) {
    *gt_250 = *gt_250 + 1u;
  }
}

void scan_profile_fast_begin(uint32_t generation, uint32_t planned_generation,
                             uint32_t last_seen_generation, uint32_t divider) {
  scan_profile_state_t *state = &scan_profile_state;

  uint32_t lag_bin = 0u;
  bool resync = false;
  scan_profile_classify_generation_lag(generation, planned_generation,
                                       last_seen_generation, divider,
                                       &lag_bin, &resync);
  if (resync) {
    // Counted here so a resync that reaches Fast is never also binned as
    // lag.  Callers that detect resync before Fast (and return early) use
    // scan_profile_matrix_generation_resync instead; do not call both for
    // the same event.
    state->matrix_resyncs++;
    state->fast_prev_valid = false;
  } else {
    state->lag_bins[lag_bin & 3u]++;
  }

  uint32_t start_cycle = 0u;
  uint64_t start_irq_cycles = 0u;
  const bool pair_valid =
      scan_profile_read_pair(&start_cycle, &start_irq_cycles);

  if (pair_valid && state->fast_prev_valid) {
    if (start_irq_cycles < state->fast_prev_end_irq_cycles) {
      state->pair_mismatch_count++;
    } else {
      const uint32_t gap_cycles =
          start_cycle - state->fast_prev_end_cycle;
      const uint64_t gap_irq_cycles =
          start_irq_cycles - state->fast_prev_end_irq_cycles;
      const uint32_t period_cycles =
          start_cycle - state->fast_prev_start_cycle;
      // Same-pair identity: period must equal previous duration + gap.
      if ((uint64_t)period_cycles !=
          (uint64_t)state->fast_prev_duration_cycles +
              (uint64_t)gap_cycles) {
        state->pair_mismatch_count++;
      }
      state->gap_count++;
      state->gap_cycles += (uint64_t)gap_cycles;
      state->gap_irq_cycles += gap_irq_cycles;
      if (gap_cycles > state->gap_max_cycles) {
        state->gap_max_cycles = gap_cycles;
      }
      scan_profile_count_thresholds(gap_cycles, &state->gap_gt_62p5_count,
                                    &state->gap_gt_125_count,
                                    &state->gap_gt_250_count);
      state->period_count++;
      state->period_cycles += (uint64_t)period_cycles;
      if (period_cycles > state->period_max_cycles) {
        state->period_max_cycles = period_cycles;
      }
      scan_profile_count_thresholds(period_cycles,
                                    &state->period_gt_62p5_count,
                                    &state->period_gt_125_count,
                                    &state->period_gt_250_count);
    }
  }

  state->fast_active = true;
  state->fast_pair_valid = pair_valid;
  state->fast_reset_id = state->reset_id;
  state->fast_start_cycle = start_cycle;
  state->fast_start_irq_cycles = start_irq_cycles;
}

void scan_profile_fast_end(void) {
  scan_profile_state_t *state = &scan_profile_state;
  if (!state->fast_active) {
    return;
  }
  state->fast_active = false;
  if (!state->fast_pair_valid || state->fast_reset_id != state->reset_id) {
    state->fast_prev_valid = false;
    return;
  }
  uint32_t end_cycle = 0u;
  uint64_t end_irq_cycles = 0u;
  if (!scan_profile_read_pair(&end_cycle, &end_irq_cycles) ||
      end_irq_cycles < state->fast_start_irq_cycles) {
    if (end_irq_cycles < state->fast_start_irq_cycles) {
      state->pair_mismatch_count++;
    }
    state->fast_prev_valid = false;
    return;
  }
  const uint32_t wall_cycles = end_cycle - state->fast_start_cycle;
  const uint64_t irq_cycles = end_irq_cycles - state->fast_start_irq_cycles;

  state->fast_count++;
  state->fast_wall_cycles += (uint64_t)wall_cycles;
  state->fast_irq_cycles += irq_cycles;
  if (wall_cycles > state->fast_max_wall_cycles) {
    state->fast_max_wall_cycles = wall_cycles;
  }
  if (irq_cycles <= (uint64_t)wall_cycles) {
    const uint32_t net_cycles =
        wall_cycles - (uint32_t)irq_cycles;
    if (net_cycles > state->fast_max_net_cycles) {
      state->fast_max_net_cycles = net_cycles;
    }
  }
  // Fast is also a task record; record_task counts irq>wall anomalies.
  scan_profile_record_task((uint8_t)SCAN_PROFILE_TASK_MATRIX_FAST,
                           (uint64_t)wall_cycles, irq_cycles);
  scan_profile_notify_parent((uint64_t)wall_cycles, irq_cycles,
                             state->fast_reset_id);

  state->fast_prev_valid = true;
  state->fast_prev_start_cycle = state->fast_start_cycle;
  state->fast_prev_end_cycle = end_cycle;
  state->fast_prev_end_irq_cycles = end_irq_cycles;
  state->fast_prev_duration_cycles = wall_cycles;
}

// ---------------------------------------------------------------------------
// Raw HID command 170 serialization
// ---------------------------------------------------------------------------

static void scan_profile_put_u16(uint8_t *dst, uint16_t value) {
  dst[0] = (uint8_t)(value & 0xFFu);
  dst[1] = (uint8_t)((value >> 8u) & 0xFFu);
}

static void scan_profile_put_u32(uint8_t *dst, uint32_t value) {
  dst[0] = (uint8_t)(value & 0xFFu);
  dst[1] = (uint8_t)((value >> 8u) & 0xFFu);
  dst[2] = (uint8_t)((value >> 16u) & 0xFFu);
  dst[3] = (uint8_t)((value >> 24u) & 0xFFu);
}

static void scan_profile_put_u64(uint8_t *dst, uint64_t value) {
  scan_profile_put_u32(dst, (uint32_t)(value & 0xFFFFFFFFu));
  scan_profile_put_u32(dst + 4, (uint32_t)(value >> 32u));
}

static uint32_t scan_profile_state_flags(
    const scan_profile_isr_snapshot_t *isr, bool unclassified_negative,
    uint32_t adc_start_path, uint32_t hw_fallback_count,
    bool diagnostic_mode_active) {
  const scan_profile_state_t *state = &scan_profile_state;
  uint32_t flags = 0u;
  if (state->snapshot_valid) {
    flags |= SCAN_PROFILE_FLAG_SNAPSHOT_VALID;
  }
  if (scan_profile_clock_hz() != 0u) {
    flags |= SCAN_PROFILE_FLAG_CLOCK_VALID;
  }
  if (state->read_fail_count != 0u) {
    flags |= SCAN_PROFILE_FLAG_CLOCK_READ_FAILED;
  }
  if (state->irq_gt_wall_count != 0u) {
    flags |= SCAN_PROFILE_FLAG_IRQ_GT_WALL;
  }
  if (unclassified_negative) {
    flags |= SCAN_PROFILE_FLAG_UNCLASSIFIED_NEGATIVE;
  }
  if (isr != NULL && isr->dma_error_count != 0u) {
    flags |= SCAN_PROFILE_FLAG_DMA_ERROR;
  }
  if (isr != NULL && isr->dma_other_count != 0u) {
    flags |= SCAN_PROFILE_FLAG_DMA_OTHER;
  }
  if (hw_fallback_count != 0u || adc_start_path == 2u) {
    flags |= SCAN_PROFILE_FLAG_HW_FALLBACK;
  }
  if (state->matrix_resyncs != 0u) {
    flags |= SCAN_PROFILE_FLAG_GENERATION_RESYNC;
  }
  if (state->pair_mismatch_count != 0u) {
    flags |= SCAN_PROFILE_FLAG_FAST_TIMING_ANOMALY;
  }
  if (diagnostic_mode_active) {
    flags |= SCAN_PROFILE_FLAG_DIAGNOSTIC_MODE;
  }
  return flags;
}

static void scan_profile_fill_header(uint8_t *payload, uint8_t operation,
                                     uint16_t page_index,
                                     uint16_t page_count,
                                     uint16_t data_bytes,
                                     uint32_t snapshot_id,
                                     uint32_t reset_id) {
  memset(payload, 0, SCAN_PROFILE_PAYLOAD_BYTES);
  payload[SCAN_PROFILE_PAGE_VERSION_OFFSET] =
      (uint8_t)SCAN_PROFILE_FORMAT_VERSION;
  payload[SCAN_PROFILE_PAGE_OPERATION_OFFSET] = operation;
  scan_profile_put_u16(payload + SCAN_PROFILE_PAGE_INDEX_OFFSET, page_index);
  scan_profile_put_u16(payload + SCAN_PROFILE_PAGE_COUNT_OFFSET, page_count);
  scan_profile_put_u16(payload + SCAN_PROFILE_PAGE_DATA_BYTES_OFFSET,
                       data_bytes);
  scan_profile_put_u32(payload + SCAN_PROFILE_PAGE_SNAPSHOT_ID_OFFSET,
                       snapshot_id);
  scan_profile_put_u32(payload + SCAN_PROFILE_PAGE_RESET_ID_OFFSET, reset_id);
}

static void scan_profile_fill_control(uint8_t *payload, uint8_t operation,
                                      uint16_t page_count,
                                      uint32_t state_flags) {
  scan_profile_state_t *state = &scan_profile_state;
  scan_profile_fill_header(payload, operation, 0u, page_count,
                           (uint16_t)SCAN_PROFILE_CONTROL_BYTES,
                           state->snapshot_id, state->reset_id);
  uint8_t *data = payload + SCAN_PROFILE_PAGE_DATA_OFFSET;
  scan_profile_put_u32(data + SCAN_PROFILE_CONTROL_FEATURES_OFFSET,
                       SCAN_PROFILE_FEATURE_SUPPORTED |
                           SCAN_PROFILE_FEATURE_SNAPSHOT |
                           SCAN_PROFILE_FEATURE_RESET |
                           SCAN_PROFILE_FEATURE_TASKS);
  scan_profile_put_u32(data + SCAN_PROFILE_CONTROL_CLOCK_HZ_OFFSET,
                       scan_profile_clock_hz());
  scan_profile_put_u32(data + SCAN_PROFILE_CONTROL_STATE_FLAGS_OFFSET,
                       state_flags);
  scan_profile_put_u32(data + SCAN_PROFILE_CONTROL_SNAPSHOT_BYTES_OFFSET,
                       SCAN_PROFILE_SNAPSHOT_USED_BYTES);
  scan_profile_put_u16(data + SCAN_PROFILE_CONTROL_MAX_PAGES_OFFSET,
                       (uint16_t)SCAN_PROFILE_MAX_PAGES);
  data[SCAN_PROFILE_CONTROL_TASK_COUNT_OFFSET] =
      (uint8_t)SCAN_PROFILE_TASK_COUNT;
  data[SCAN_PROFILE_CONTROL_TASK_RECORD_SIZE_OFFSET] =
      (uint8_t)SCAN_PROFILE_TASK_RECORD_SIZE;
}

bool scan_profile_command_query(uint8_t *payload) {
  if (payload == NULL) {
    return false;
  }
  scan_profile_isr_snapshot_t isr;
  memset(&isr, 0, sizeof(isr));
  (void)scan_profile_read_isr_snapshot(&isr);
  const uint32_t flags = scan_profile_state_flags(
      &isr, false, scan_profile_state.last_adc_start_path,
      scan_profile_state.last_hw_fallback_count,
      scan_profile_state.diagnostic_mode_active);
  scan_profile_fill_control(payload, (uint8_t)SCAN_PROFILE_OP_QUERY, 1u,
                            flags);
  return true;
}

bool scan_profile_command_reset_response(uint8_t *payload) {
  if (payload == NULL) {
    return false;
  }
  // The caller performs the bulk reset (scan_profile_reset_all plus the
  // existing matrix/analog/scheduler diagnostic resets); this only fills
  // the control response for the new epoch, so reset_id advances once.
  scan_profile_isr_snapshot_t isr;
  memset(&isr, 0, sizeof(isr));
  (void)scan_profile_read_isr_snapshot(&isr);
  const uint32_t flags = scan_profile_state_flags(
      &isr, false, scan_profile_state.last_adc_start_path,
      scan_profile_state.last_hw_fallback_count,
      scan_profile_state.diagnostic_mode_active);
  scan_profile_fill_control(payload, (uint8_t)SCAN_PROFILE_OP_RESET, 1u,
                            flags);
  return true;
}

bool scan_profile_command_commit(const scan_profile_snapshot_source_t *source,
                                 uint8_t *payload) {
  if (source == NULL || payload == NULL) {
    return false;
  }
  scan_profile_state_t *state = &scan_profile_state;

  // Fix ISR counters first, then poll elapsed time, so the elapsed window
  // covers the IRQ snapshot.  Foreground statistics cannot change during
  // serialization (single foreground thread), and no interrupt-disabled
  // section is held while writing the snapshot buffer.
  scan_profile_isr_snapshot_t isr;
  memset(&isr, 0, sizeof(isr));
  (void)scan_profile_read_isr_snapshot(&isr);
  scan_profile_poll();

  state->last_adc_start_path = source->adc_start_path;
  state->last_hw_fallback_count = source->hw_fallback_count;
  state->diagnostic_mode_active = source->diagnostic_mode_active;
  state->snapshot_id++;
  state->snapshot_reset_id = state->reset_id;
  state->snapshot_valid = true;

  // Unclassified time over the mutually exclusive task records decides the
  // unclassified-negative flag for this snapshot.  Computed inline instead
  // of via scan_profile_breakdown_t to keep this frame within the stack
  // budget; the pure helper remains the tested reference calculation.
  int64_t foreground_net = 0;
  for (uint32_t i = 0u; i < SCAN_PROFILE_TASK_COUNT; i++) {
    foreground_net += (int64_t)state->tasks[i].wall_cycles -
                      (int64_t)state->tasks[i].irq_cycles;
  }
  const bool unclassified_negative =
      (int64_t)state->elapsed_cycles -
              (int64_t)isr.irq_outer_cycles - foreground_net <
          0;

  const uint32_t flags = scan_profile_state_flags(
      &isr, unclassified_negative, source->adc_start_path,
      source->hw_fallback_count, source->diagnostic_mode_active);

  uint8_t *data = state->snapshot_data;
  memset(data, 0, SCAN_PROFILE_SNAPSHOT_DATA_SIZE);
  scan_profile_put_u64(data + 0, state->elapsed_cycles);
  scan_profile_put_u32(data + 8, source->full_scan_generation);
  scan_profile_put_u32(data + 12, source->matrix_scan_count);
  scan_profile_put_u32(data + 16, source->missed_generation_count);
  scan_profile_put_u32(data + 20, source->matrix_processing_divider);
  scan_profile_put_u32(data + 24, scan_profile_clock_hz());
  scan_profile_put_u32(data + 28, flags);
  scan_profile_put_u32(data + 32, state->reset_id);
  scan_profile_put_u32(data + 36, state->snapshot_id);
  scan_profile_put_u64(data + 40, isr.irq_outer_cycles);
  scan_profile_put_u32(data + 48, isr.dma_total_count);
  scan_profile_put_u32(data + 52, isr.dma_normal_count);
  scan_profile_put_u32(data + 56, isr.dma_error_count);
  scan_profile_put_u32(data + 60, isr.dma_other_count);
  scan_profile_put_u64(data + 64, isr.dma_cycles);
  scan_profile_put_u32(data + 72, isr.dma_max_cycles);
  scan_profile_put_u32(data + 76, isr.timer_count);
  scan_profile_put_u64(data + 80, isr.timer_cycles);
  scan_profile_put_u32(data + 88, isr.timer_max_cycles);
  scan_profile_put_u32(data + 92, state->read_fail_count);
  scan_profile_put_u32(data + 96, state->irq_gt_wall_count);
  scan_profile_put_u32(data + 100, state->pair_mismatch_count);
  scan_profile_put_u32(data + 104, state->matrix_calls);
  scan_profile_put_u32(data + 108, state->matrix_executed);
  scan_profile_put_u32(data + 112, state->matrix_pre_schedule_returns);
  scan_profile_put_u32(data + 116, state->matrix_other_returns);
  scan_profile_put_u32(data + 120, state->matrix_resyncs);
  scan_profile_put_u32(data + 124, state->lag_bins[0]);
  scan_profile_put_u32(data + 128, state->lag_bins[1]);
  scan_profile_put_u32(data + 132, state->lag_bins[2]);
  scan_profile_put_u32(data + 136, state->lag_bins[3]);
  scan_profile_put_u32(data + 140, state->fast_count);
  scan_profile_put_u64(data + 144, state->fast_wall_cycles);
  scan_profile_put_u64(data + 152, state->fast_irq_cycles);
  scan_profile_put_u32(data + 160, state->fast_max_wall_cycles);
  scan_profile_put_u32(data + 164, state->fast_max_net_cycles);
  scan_profile_put_u32(data + 168, state->gap_count);
  scan_profile_put_u64(data + 172, state->gap_cycles);
  scan_profile_put_u64(data + 180, state->gap_irq_cycles);
  scan_profile_put_u32(data + 188, state->gap_max_cycles);
  scan_profile_put_u32(data + 192, state->period_count);
  scan_profile_put_u64(data + 196, state->period_cycles);
  scan_profile_put_u32(data + 204, state->period_max_cycles);
  scan_profile_put_u32(data + 208, state->period_gt_62p5_count);
  scan_profile_put_u32(data + 212, state->period_gt_125_count);
  scan_profile_put_u32(data + 216, state->period_gt_250_count);
  scan_profile_put_u32(data + 220, state->gap_gt_62p5_count);
  scan_profile_put_u32(data + 224, state->gap_gt_125_count);
  scan_profile_put_u32(data + 228, state->gap_gt_250_count);
  scan_profile_put_u32(data + 232, state->budget_breaks_total);
  scan_profile_put_u32(data + 236,
                       source->diagnostic_mode_active ? 1u : 0u);
  scan_profile_put_u64(data + 240, state->main_loop_count);
  scan_profile_put_u32(data + 248, source->adc_start_path);
  scan_profile_put_u32(data + 252, source->hw_fallback_count);
  scan_profile_put_u32(data + 256, source->analog_dma_error_count);
  scan_profile_put_u32(
      data + 260,
      scan_profile_threshold_cycles(scan_profile_clock_hz(), 625u));
  scan_profile_put_u32(data + 264, state->ambiguous_wrap_count);
  scan_profile_put_u32(data + 268, 0u); // reserved0

  for (uint32_t i = 0u; i < SCAN_PROFILE_TASK_COUNT; i++) {
    uint8_t *record =
        data + SCAN_PROFILE_TASK_RECORDS_OFFSET +
        i * SCAN_PROFILE_TASK_RECORD_SIZE;
    const scan_profile_task_record_t *task = &state->tasks[i];
    scan_profile_put_u32(record + 0, task->calls);
    scan_profile_put_u32(record + 4, task->budget_breaks);
    scan_profile_put_u64(record + 8, task->wall_cycles);
    scan_profile_put_u64(record + 16, task->irq_cycles);
    scan_profile_put_u32(record + 24, task->max_wall_cycles);
    scan_profile_put_u32(record + 28, task->max_net_cycles);
    scan_profile_put_u64(record + 32, task->delay_total_us);
    scan_profile_put_u32(record + 40, task->delay_max_us);
    scan_profile_put_u32(record + 44, task->delay_ge_period_count);
    scan_profile_put_u32(record + 48, task->deadline_crossed_count);
    scan_profile_put_u32(record + 52, task->overdue_at_start_count);
  }

  scan_profile_fill_control(payload, (uint8_t)SCAN_PROFILE_OP_COMMIT,
                            (uint16_t)SCAN_PROFILE_MAX_PAGES, flags);
  return true;
}

bool scan_profile_command_read_page(uint16_t page_index,
                                    uint32_t expected_snapshot_id,
                                    uint8_t *payload) {
  if (payload == NULL) {
    return false;
  }
  scan_profile_state_t *state = &scan_profile_state;
  if (!state->snapshot_valid ||
      expected_snapshot_id != state->snapshot_id ||
      page_index >= SCAN_PROFILE_MAX_PAGES) {
    memset(payload, 0, SCAN_PROFILE_PAYLOAD_BYTES);
    return false;
  }
  const uint32_t offset =
      (uint32_t)page_index * SCAN_PROFILE_PAGE_DATA_BYTES;
  uint32_t data_bytes = SCAN_PROFILE_PAGE_DATA_BYTES;
  if (offset + data_bytes > SCAN_PROFILE_SNAPSHOT_USED_BYTES) {
    data_bytes = SCAN_PROFILE_SNAPSHOT_USED_BYTES - offset;
  }
  scan_profile_fill_header(payload, (uint8_t)SCAN_PROFILE_OP_PAGE, page_index,
                           (uint16_t)SCAN_PROFILE_MAX_PAGES,
                           (uint16_t)data_bytes, state->snapshot_id,
                           state->snapshot_reset_id);
  memcpy(payload + SCAN_PROFILE_PAGE_DATA_OFFSET,
         state->snapshot_data + offset, data_bytes);
  return true;
}

#endif // HMK_SCAN_PROFILE
