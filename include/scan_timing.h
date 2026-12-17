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

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Experimental flags for the mochiko40he 16 kHz scan timing work.
#ifndef MATRIX_16K_DIAG_LOW_FREQ
#define MATRIX_16K_DIAG_LOW_FREQ 0
#endif

#ifndef MATRIX_16K_WINDOW_DIAGNOSTICS
#define MATRIX_16K_WINDOW_DIAGNOSTICS 0
#endif

#ifndef MATRIX_16K_TIMING_HISTOGRAM
#define MATRIX_16K_TIMING_HISTOGRAM 0
#endif

#ifndef ANALOG_MUX_GPIO_SCR
#define ANALOG_MUX_GPIO_SCR 0
#endif

#ifndef ANALOG_MUX_OVERLAP_STORE
#define ANALOG_MUX_OVERLAP_STORE 0
#endif

#define SCAN_TIMING_HISTOGRAM_FAST_DURATION 0u
#define SCAN_TIMING_HISTOGRAM_FAST_PERIOD 1u
#define SCAN_TIMING_HISTOGRAM_DMA_ISR 2u
#define SCAN_TIMING_HISTOGRAM_TIMER_ISR 3u
#define SCAN_TIMING_HISTOGRAM_USB_TASK 4u
#define SCAN_TIMING_HISTOGRAM_LAYOUT_TASK 5u
#define SCAN_TIMING_HISTOGRAM_XINPUT_TASK 6u
#define SCAN_TIMING_HISTOGRAM_JOYSTICK_TASK 7u
#define SCAN_TIMING_HISTOGRAM_RGB_TASK 8u
#define SCAN_TIMING_HISTOGRAM_COMMAND_TASK 9u
#define SCAN_TIMING_HISTOGRAM_COUNT 10u

#define SCAN_TIMING_HISTOGRAM_BUCKETS 24u

typedef struct {
  uint32_t start_cycle;
  uint32_t start_generation;
  uint32_t start_matrix_count;
  uint32_t start_missed;
  uint32_t raw_hz;
  uint32_t matrix_hz;
  uint32_t missed_rate_ppm;
  bool started;
  bool valid;
  bool missed_valid;
} scan_timing_window_t;

static inline uint32_t scan_timing_counter_delta(uint32_t current,
                                                 uint32_t previous) {
  return current - previous;
}

static inline void scan_timing_window_reset(scan_timing_window_t *w) {
  memset(w, 0, sizeof(*w));
}

// The caller must update at least once per cycle-counter wrap period
// (about 19.9 s at 216 MHz). Before the first complete 1 s window, valid
// remains false (undetermined).
static inline bool scan_timing_window_update(scan_timing_window_t *w,
                                             uint32_t now_cycle,
                                             uint32_t cpu_hz,
                                             uint32_t generation,
                                             uint32_t matrix_count,
                                             uint32_t missed) {
  if (cpu_hz == 0u) {
    return false;
  }

  if (!w->started) {
    w->start_cycle = now_cycle;
    w->start_generation = generation;
    w->start_matrix_count = matrix_count;
    w->start_missed = missed;
    w->started = true;
    w->valid = false;
    return false;
  }

  const uint32_t elapsed = now_cycle - w->start_cycle;
  if (elapsed < cpu_hz) {
    return false;
  }

  const uint32_t delta_generation =
      scan_timing_counter_delta(generation, w->start_generation);
  const uint32_t delta_matrix =
      scan_timing_counter_delta(matrix_count, w->start_matrix_count);
  const uint32_t delta_missed =
      scan_timing_counter_delta(missed, w->start_missed);

  w->raw_hz = (uint32_t)(((uint64_t)delta_generation * cpu_hz + elapsed / 2u) /
                         elapsed);
  w->matrix_hz =
      (uint32_t)(((uint64_t)delta_matrix * cpu_hz + elapsed / 2u) / elapsed);

  const uint64_t total = (uint64_t)delta_matrix + delta_missed;
  if (total > 0u) {
    w->missed_rate_ppm = (uint32_t)(((uint64_t)delta_missed * 1000000u +
                                     total / 2u) /
                                    total);
    w->missed_valid = true;
  } else {
    w->missed_rate_ppm = 0u;
    w->missed_valid = false;
  }

  w->valid = true;

  w->start_cycle = now_cycle;
  w->start_generation = generation;
  w->start_matrix_count = matrix_count;
  w->start_missed = missed;
  return true;
}

typedef struct {
  uint32_t buckets[SCAN_TIMING_HISTOGRAM_BUCKETS];
  uint32_t count;
  uint32_t max_cycles;
} scan_timing_histogram_t;

static inline void scan_timing_histogram_reset(scan_timing_histogram_t *h) {
  memset(h, 0, sizeof(*h));
}

static inline uint32_t
scan_timing_histogram_bucket_index(uint32_t cycles) {
  if (cycles < 16u) {
    return 0u;
  }

  uint32_t log2;
#if defined(__GNUC__) || defined(__clang__)
  log2 = 31u - (uint32_t)__builtin_clz((unsigned int)cycles);
#else
  log2 = 0u;
  for (uint32_t value = cycles; value > 1u; value >>= 1u) {
    ++log2;
  }
#endif

  const uint32_t index = log2 - 3u;
  if (index >= SCAN_TIMING_HISTOGRAM_BUCKETS) {
    return SCAN_TIMING_HISTOGRAM_BUCKETS - 1u;
  }
  return index;
}

static inline void
scan_timing_histogram_record(scan_timing_histogram_t *h, uint32_t cycles) {
  const uint32_t index = scan_timing_histogram_bucket_index(cycles);
  ++h->buckets[index];
  ++h->count;
  if (cycles > h->max_cycles) {
    h->max_cycles = cycles;
  }
}

static inline uint32_t
scan_timing_histogram_bucket_upper(uint32_t index) {
  if (index >= SCAN_TIMING_HISTOGRAM_BUCKETS - 1u) {
    return UINT32_MAX;
  }
  return 16u << index;
}

// Returns a bucket upper-bound approximation; the result is never above the
// observed maximum.
static inline uint32_t
scan_timing_histogram_percentile(const scan_timing_histogram_t *h,
                                 uint32_t permille) {
  if (h->count == 0u) {
    return 0u;
  }

  uint64_t rank = ((uint64_t)h->count * permille + 999u) / 1000u;
  if (rank == 0u) {
    rank = 1u;
  }
  if (rank > h->count) {
    rank = h->count;
  }

  uint32_t cumulative = 0u;
  for (uint32_t index = 0u; index < SCAN_TIMING_HISTOGRAM_BUCKETS; ++index) {
    cumulative += h->buckets[index];
    if (cumulative >= rank) {
      const uint32_t upper = scan_timing_histogram_bucket_upper(index);
      return upper < h->max_cycles ? upper : h->max_cycles;
    }
  }

  return h->max_cycles;
}

// AT32 GPIO SCR register: lower 16 bits set and upper 16 bits clear. A single
// write therefore updates only the listed MUX GPIO pins.
static inline uint32_t scan_timing_mux_scr_mask(const uint16_t *pins,
                                                uint32_t pin_count,
                                                uint32_t channel) {
  uint32_t mask = 0u;
  for (uint32_t index = 0u; index < pin_count; ++index) {
    if (((channel >> index) & 1u) != 0u) {
      mask |= pins[index];
    } else {
      mask |= (uint32_t)pins[index] << 16u;
    }
  }
  return mask;
}
