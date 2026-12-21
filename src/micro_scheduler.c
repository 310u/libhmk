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

#include "micro_scheduler.h"

#include <string.h>

#include "advanced_keys.h"
#include "commands.h"
#include "encoder.h"
#include "hardware/hardware.h"
#include "joystick.h"
#include "layout.h"
#include "rgb.h"
#include "scan_lite.h"
#include "scan_profile.h"
#include "slider.h"
#include "trackball.h"
#include "tusb.h"
#include "usb_runtime.h"
#include "xinput.h"

#if HMK_SCAN_PROFILE
#include "analog_scan.h"
#include "matrix.h"
#endif

#ifndef HMK_USB_TASK_INTERVAL_US
#define HMK_USB_TASK_INTERVAL_US 125u
#endif

#ifndef HMK_LAYOUT_TASK_INTERVAL_US
#define HMK_LAYOUT_TASK_INTERVAL_US 1000u
#endif

#ifndef HMK_XINPUT_TASK_INTERVAL_US
#define HMK_XINPUT_TASK_INTERVAL_US 1000u
#endif

#ifndef HMK_TRACKBALL_TASK_INTERVAL_US
#define HMK_TRACKBALL_TASK_INTERVAL_US 1000u
#endif

#ifndef HMK_JOYSTICK_TASK_INTERVAL_US
#define HMK_JOYSTICK_TASK_INTERVAL_US 1000u
#endif

#ifndef HMK_ENCODER_TASK_INTERVAL_US
#define HMK_ENCODER_TASK_INTERVAL_US 1000u
#endif

#ifndef HMK_SLIDER_TASK_INTERVAL_US
#define HMK_SLIDER_TASK_INTERVAL_US 1000u
#endif

#ifndef HMK_RGB_TASK_INTERVAL_US
#define HMK_RGB_TASK_INTERVAL_US 16666u
#endif

#ifndef HMK_COMMAND_TASK_INTERVAL_US
#define HMK_COMMAND_TASK_INTERVAL_US 2000u
#endif

typedef void (*task_fn_t)(void);

typedef struct {
  task_fn_t fn;
  uint32_t interval_us;
  uint32_t last_run_us;
  bool enabled;
  uint8_t timing_id;
#if MATRIX_16K_TIMING_HISTOGRAM
  uint32_t timing_thin_counter;
#endif
} micro_task_entry_t;

static void usb_combined_task(void) {
  tud_task();
  usb_runtime_task();
}

static micro_task_entry_t tasks[] = {
    {.fn = usb_combined_task,
     .interval_us = HMK_USB_TASK_INTERVAL_US,
     .last_run_us = 0,
     .enabled = true,
     .timing_id = SCAN_TIMING_HISTOGRAM_USB_TASK},
#if HMK_ENABLE_LAYOUT_TASK
    {.fn = layout_task,
     .interval_us = HMK_LAYOUT_TASK_INTERVAL_US,
     .last_run_us = 0,
     .enabled = true,
     .timing_id = SCAN_TIMING_HISTOGRAM_LAYOUT_TASK},
#endif
#if HMK_ENABLE_XINPUT_TASK
    {.fn = xinput_task,
     .interval_us = HMK_XINPUT_TASK_INTERVAL_US,
     .last_run_us = 0,
     .enabled = true,
     .timing_id = SCAN_TIMING_HISTOGRAM_XINPUT_TASK},
#endif
#if defined(TRACKBALL_ENABLED) && HMK_ENABLE_TRACKBALL_TASK
    {.fn = trackball_task,
     .interval_us = HMK_TRACKBALL_TASK_INTERVAL_US,
     .last_run_us = 0,
     .enabled = true,
     .timing_id = 0xFFu},
#endif
#if defined(JOYSTICK_ENABLED) && HMK_ENABLE_JOYSTICK_TASK
    {.fn = joystick_task,
     .interval_us = HMK_JOYSTICK_TASK_INTERVAL_US,
     .last_run_us = 0,
     .enabled = true,
     .timing_id = SCAN_TIMING_HISTOGRAM_JOYSTICK_TASK},
#endif
#if HMK_ENABLE_ENCODER_TASK
    {.fn = encoder_task,
     .interval_us = HMK_ENCODER_TASK_INTERVAL_US,
     .last_run_us = 0,
     .enabled = true,
     .timing_id = 0xFFu},
#endif
#if HMK_ENABLE_SLIDER_TASK
    {.fn = slider_task,
     .interval_us = HMK_SLIDER_TASK_INTERVAL_US,
     .last_run_us = 0,
     .enabled = true,
     .timing_id = 0xFFu},
#endif
#if defined(RGB_ENABLED) && HMK_ENABLE_RGB_TASK
    {.fn = rgb_task,
     .interval_us = HMK_RGB_TASK_INTERVAL_US,
     .last_run_us = 0,
     .enabled = true,
     .timing_id = SCAN_TIMING_HISTOGRAM_RGB_TASK},
#endif
#if HMK_ENABLE_COMMAND_TASK
    {.fn = command_task,
     .interval_us = HMK_COMMAND_TASK_INTERVAL_US,
     .last_run_us = 0,
     .enabled = true,
     .timing_id = SCAN_TIMING_HISTOGRAM_COMMAND_TASK},
#endif
};

#define TASK_COUNT (sizeof(tasks) / sizeof(tasks[0]))

#if MATRIX_16K_TIMING_HISTOGRAM
static scan_timing_histogram_t
    micro_task_histograms[SCAN_TIMING_HISTOGRAM_COUNT -
                          SCAN_TIMING_HISTOGRAM_USB_TASK];
// Bumped by micro_scheduler_reset_timing_histograms() so a task that resets
// diagnostics mid-execution does not record its pre-reset measurement.
static uint32_t micro_task_histogram_epoch = 0u;
#endif

#if HMK_SCAN_LITE_FG
static uint32_t micro_scheduler_lite_task_id(uint8_t timing_id) {
  switch (timing_id) {
  case SCAN_TIMING_HISTOGRAM_USB_TASK:
    return SCAN_LITE_TASK_SCHEDULER_USB;
  case SCAN_TIMING_HISTOGRAM_LAYOUT_TASK:
    return SCAN_LITE_TASK_SCHEDULER_LAYOUT;
  case SCAN_TIMING_HISTOGRAM_XINPUT_TASK:
    return SCAN_LITE_TASK_SCHEDULER_XINPUT;
  case SCAN_TIMING_HISTOGRAM_JOYSTICK_TASK:
    return SCAN_LITE_TASK_SCHEDULER_JOYSTICK;
  case SCAN_TIMING_HISTOGRAM_RGB_TASK:
    return SCAN_LITE_TASK_SCHEDULER_RGB;
  case SCAN_TIMING_HISTOGRAM_COMMAND_TASK:
    return SCAN_LITE_TASK_SCHEDULER_COMMAND;
  default:
    return SCAN_LITE_TASK_SCHEDULER_OTHER;
  }
}
#endif

#if HMK_SCAN_PROFILE
static uint8_t micro_scheduler_profile_task_id(uint8_t timing_id) {
  switch (timing_id) {
  case SCAN_TIMING_HISTOGRAM_USB_TASK:
    return SCAN_PROFILE_TASK_SCHEDULER_USB;
  case SCAN_TIMING_HISTOGRAM_LAYOUT_TASK:
    return SCAN_PROFILE_TASK_SCHEDULER_LAYOUT;
  case SCAN_TIMING_HISTOGRAM_XINPUT_TASK:
    return SCAN_PROFILE_TASK_SCHEDULER_XINPUT;
  case SCAN_TIMING_HISTOGRAM_JOYSTICK_TASK:
    return SCAN_PROFILE_TASK_SCHEDULER_JOYSTICK;
  case SCAN_TIMING_HISTOGRAM_RGB_TASK:
    return SCAN_PROFILE_TASK_SCHEDULER_RGB;
  case SCAN_TIMING_HISTOGRAM_COMMAND_TASK:
    return SCAN_PROFILE_TASK_SCHEDULER_COMMAND;
  default:
    return SCAN_PROFILE_TASK_SCHEDULER_OTHER;
  }
}
#endif

static uint32_t current_task_idx = 0;

void micro_scheduler_init(void) {
  uint32_t now = timer_read_us();
#if MATRIX_16K_TIMING_HISTOGRAM
  memset(micro_task_histograms, 0, sizeof(micro_task_histograms));
#endif
  for (size_t i = 0; i < TASK_COUNT; i++) {
    tasks[i].last_run_us = now;
#if MATRIX_16K_TIMING_HISTOGRAM
    tasks[i].timing_thin_counter = 0u;
#endif
  }
  current_task_idx = 0;
}

void micro_scheduler_reset_timing_histograms(void) {
#if MATRIX_16K_TIMING_HISTOGRAM
  memset(micro_task_histograms, 0, sizeof(micro_task_histograms));
  for (size_t i = 0; i < TASK_COUNT; i++) {
    tasks[i].timing_thin_counter = 0u;
  }
  micro_task_histogram_epoch++;
#endif
  // last_run_us and current_task_idx are deliberately preserved.
}

void micro_scheduler_run(void) {
  uint32_t start_us = timer_read_us();
#if HMK_SCAN_PROFILE
  scan_profile_parent_t profile_parent;
  scan_profile_parent_begin(&profile_parent);
#endif

  for (size_t i = 0; i < TASK_COUNT; i++) {
    uint32_t idx = (current_task_idx + i) % TASK_COUNT;
    micro_task_entry_t *t = &tasks[idx];

    if (!t->enabled || t->fn == NULL) {
      continue;
    }

    uint32_t now = timer_read_us();
    if ((now - t->last_run_us) >= t->interval_us) {
#if MATRIX_16K_TIMING_HISTOGRAM
      bool measure = false;
      uint32_t start = 0u;
      const uint32_t histogram_epoch = micro_task_histogram_epoch;
#if HMK_SCAN_LITE_FG
      const uint32_t lite_task_id = micro_scheduler_lite_task_id(t->timing_id);
      const uint32_t lite_epoch = scan_lite_epoch();
      scan_lite_task_call(lite_task_id);
#endif
      if (t->timing_id != 0xFFu) {
#if HMK_SCAN_LITE_FG
        measure = scan_lite_fg_sample_due(&t->timing_thin_counter);
#else
        measure = ((++t->timing_thin_counter & 15u) == 0u);
#endif
        if (measure) {
          start = board_cycle_count();
        }
      }
#endif
#if HMK_SCAN_PROFILE
      bool profile_delay_ge_period = false;
      const uint32_t profile_delay_us = scan_profile_task_delay_us(
          now - t->last_run_us, t->interval_us, &profile_delay_ge_period);
      scan_profile_matrix_deadline_t profile_deadline;
      scan_profile_matrix_deadline_capture(
          &profile_deadline, analog_scan_get_full_scan_generation(),
          matrix_get_next_processing_generation(),
          (uint32_t)MATRIX_PROCESSING_DIVIDER);
      scan_profile_task_scope_t profile_scope;
      scan_profile_task_begin(
          &profile_scope, micro_scheduler_profile_task_id(t->timing_id));
#endif
      t->fn();
#if HMK_SCAN_PROFILE
      scan_profile_task_mark_end(&profile_scope);
      const uint32_t profile_deadline_crossed =
          scan_profile_matrix_deadline_crossed_count(
              &profile_deadline, analog_scan_get_full_scan_generation(),
              (uint32_t)MATRIX_PROCESSING_DIVIDER);
#endif
#if MATRIX_16K_TIMING_HISTOGRAM
      // Skip the record if diagnostics were reset while this task ran.
      if (measure && histogram_epoch == micro_task_histogram_epoch) {
        const uint32_t elapsed_cycles = board_cycle_count() - start;
        scan_timing_histogram_record(
            &micro_task_histograms[t->timing_id -
                                   SCAN_TIMING_HISTOGRAM_USB_TASK],
            elapsed_cycles);
#if HMK_SCAN_LITE_FG
        // Wall time including interrupts; no DMA share is subtracted.
        scan_lite_task_sample(lite_task_id, elapsed_cycles, lite_epoch);
#endif
      }
#endif
      t->last_run_us = timer_read_us();

      // Check if budget is exhausted
      const bool budget_exhausted =
          timer_elapsed_us(start_us) >= MICRO_SCHEDULER_MAX_BUDGET_US;
#if HMK_SCAN_LITE_FG
      if (budget_exhausted) {
        scan_lite_task_budget_break(lite_task_id);
      }
#endif
#if HMK_SCAN_PROFILE
      scan_profile_task_commit(&profile_scope, profile_delay_us,
                               profile_delay_ge_period,
                               profile_deadline.overdue ? 1u : 0u,
                               profile_deadline_crossed,
                               budget_exhausted ? 1u : 0u);
#endif
      if (budget_exhausted) {
        current_task_idx = (idx + 1) % TASK_COUNT;
        break;
      }
    }
  }
#if HMK_SCAN_PROFILE
  scan_profile_parent_end(&profile_parent,
                          SCAN_PROFILE_TASK_SCHEDULER_MANAGEMENT);
#endif
}

const scan_timing_histogram_t *
micro_scheduler_get_timing_histogram(uint8_t index) {
#if MATRIX_16K_TIMING_HISTOGRAM
  if (index >= SCAN_TIMING_HISTOGRAM_USB_TASK &&
      index < SCAN_TIMING_HISTOGRAM_COUNT) {
    return &micro_task_histograms[index - SCAN_TIMING_HISTOGRAM_USB_TASK];
  }
#else
  (void)index;
#endif
  return NULL;
}
