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

#include "advanced_keys.h"
#include "commands.h"
#include "crc32.h"
#include "deferred_actions.h"
#include "diagnostic_mode.h"
#include "eeconfig.h"
#include "encoder.h"
#include "hardware/hardware.h"
#include "hid.h"
#include "joystick.h"
#include "layout.h"
#include "matrix.h"
#include "micro_scheduler.h"
#include "mux_diag1.h"
#include "rgb.h"
#include "scan_lite.h"
#include "scan_profile.h"
#include "tusb.h"
#include "usb_runtime.h"
#include "wear_leveling.h"
#include "xinput.h"
#include "slider.h"
#include "trackball.h"

#if defined(MOCHIKO_R22) && !defined(USB_ENUM_DIAGNOSTIC) && !defined(USB_BOOT_DIAGNOSTIC_EECONFIG)
#include "analog_scan.h"
#include "hardware/rgb_api.h"
#include "mochiko22.h"
#endif

// HMK_ENABLE_* flags are defined in micro_scheduler.h
// They can be overridden to 0 before that header is included.

#ifndef HMK_USB_TASK_INTERVAL
// TinyUSB task polling cadence. Values > 2 reduce USB interrupt overhead and can
// improve high-rate matrix scheduling at the cost of slightly higher command
// latency. For low-rate builds, keep the legacy every-other-loop default.
#define HMK_USB_TASK_INTERVAL 2u
#endif

#ifndef HMK_USB_TASK_PHASE
#define HMK_USB_TASK_PHASE 0u
#endif

#ifndef HMK_STAGGER_BACKGROUND_TASKS
// Staggering every loop can starve matrix throughput under heavy host traffic.
// Keep legacy burst mode as the safe default; enable staggering explicitly for
// controlled experiments.
#define HMK_STAGGER_BACKGROUND_TASKS 0
#endif

#ifndef HMK_LAYOUT_TASK_INTERVAL
#define HMK_LAYOUT_TASK_INTERVAL 8u
#endif

#ifndef HMK_LAYOUT_TASK_PHASE
#define HMK_LAYOUT_TASK_PHASE 0u
#endif

#ifndef HMK_XINPUT_TASK_INTERVAL
#define HMK_XINPUT_TASK_INTERVAL 8u
#endif

#ifndef HMK_XINPUT_TASK_PHASE
#define HMK_XINPUT_TASK_PHASE 0u
#endif

#ifndef HMK_TRACKBALL_TASK_INTERVAL
#define HMK_TRACKBALL_TASK_INTERVAL 8u
#endif

#ifndef HMK_TRACKBALL_TASK_PHASE
#define HMK_TRACKBALL_TASK_PHASE 0u
#endif

#ifndef HMK_JOYSTICK_TASK_INTERVAL
#define HMK_JOYSTICK_TASK_INTERVAL 8u
#endif

#ifndef HMK_JOYSTICK_TASK_PHASE
#define HMK_JOYSTICK_TASK_PHASE 0u
#endif

#ifndef HMK_ENCODER_TASK_INTERVAL
#define HMK_ENCODER_TASK_INTERVAL 8u
#endif

#ifndef HMK_ENCODER_TASK_PHASE
#define HMK_ENCODER_TASK_PHASE 0u
#endif

#ifndef HMK_SLIDER_TASK_INTERVAL
#define HMK_SLIDER_TASK_INTERVAL 8u
#endif

#ifndef HMK_SLIDER_TASK_PHASE
#define HMK_SLIDER_TASK_PHASE 0u
#endif

#ifndef HMK_RGB_TASK_INTERVAL
#define HMK_RGB_TASK_INTERVAL 8u
#endif

#ifndef HMK_RGB_TASK_PHASE
#define HMK_RGB_TASK_PHASE 0u
#endif

#ifndef HMK_COMMAND_TASK_INTERVAL
#define HMK_COMMAND_TASK_INTERVAL 8u
#endif

#ifndef HMK_COMMAND_TASK_PHASE
#define HMK_COMMAND_TASK_PHASE 0u
#endif

static inline bool main_task_due(uint32_t loop_count, uint32_t interval,
                                 uint32_t phase) {
  if (interval <= 1u) {
    return true;
  }

  return (loop_count % interval) == (phase % interval);
}

static void main_apply_analog_scan_runtime_config(void) {
  if (!analog_set_mux_sample_delay_us(eeconfig->mux_sample_delay_us)) {
    (void)analog_set_mux_sample_delay_us(ADC_SAMPLE_DELAY_DEFAULT);
  }
}

#if defined(MOCHIKO_R22) && !defined(USB_ENUM_DIAGNOSTIC) && !defined(USB_BOOT_DIAGNOSTIC_EECONFIG)
static m22_power main_m22_power;
static m22_off_deadline main_m22_off_deadline;
static const uint8_t main_m22_off_frame[NUM_LEDS * 3u] = {0};
static bool main_runtime_initialized = false;
static m22_adc_policy main_m22_adc_policy;
static volatile m22_diagnostics main_m22_diagnostics;
static bool main_m22_prev_mounted;

static void main_m22_reset_key_state(void);

static bool main_m22_allowed(void) {
  return tud_mounted() && !tud_suspended();
}

static void main_m22_pump(void) {
  tud_task();
  usb_runtime_task();
  rgb_driver_task();

  const bool mounted = tud_mounted();
  if (!main_m22_prev_mounted && mounted) {
    m22_adc_policy_reset(&main_m22_adc_policy);
  }
  main_m22_prev_mounted = mounted;
}

static void main_m22_apply_stage(enum m22_stage previous,
                                 enum m22_stage stage) {
  if (stage == previous) {
    return;
  }

  switch (stage) {
  case M22_OFF:
    m22_off_deadline_clear(&main_m22_off_deadline);
    if (previous == M22_DISCHARGE || previous == M22_RIGHT) {
      analog_scan_stop();
      board_mochiko22_right_disable();
    }
    break;
  case M22_RIGHT:
    board_mochiko22_right_enable();
    break;
  case M22_BOTH:
    board_mochiko22_left_enable();
    break;
  case M22_DISCHARGE:
    analog_scan_stop();
    board_mochiko22_left_disable();
    rgb_driver_write(main_m22_off_frame,
                     (uint16_t)sizeof(main_m22_off_frame));
    m22_off_deadline_start(&main_m22_off_deadline, timer_read());
    break;
  case M22_READY:
  default:
    break;
  }
}

static enum m22_stage main_m22_step(bool allowed) {
  const enum m22_stage previous = main_m22_power.state;
  const uint32_t now = timer_read();
  const bool off_expired =
      m22_off_deadline_expired(&main_m22_off_deadline, now);

  if (off_expired && rgb_driver_is_busy()) {
    rgb_driver_m22_abort_off_timeout();
  }

  const bool stop_ready = !rgb_driver_is_busy() || off_expired;
  const enum m22_stage stage =
      m22_tick(&main_m22_power, allowed, now, stop_ready);
  main_m22_apply_stage(previous, stage);
  return stage;
}

static void main_m22_wait_ready(void) {
  while (main_m22_power.state != M22_READY) {
    main_m22_pump();
    (void)main_m22_step(main_m22_allowed());
  }
}

static void main_m22_power_down(void) {
  if (main_m22_power.state != M22_OFF &&
      main_m22_power.state != M22_DISCHARGE) {
    (void)main_m22_step(false);
  }

  while (main_m22_power.state != M22_OFF) {
    main_m22_pump();
    (void)main_m22_step(main_m22_allowed());
  }
}

static void main_m22_record_adc(enum m22_fault_stage stage, uint8_t result) {
  m22_diagnostics diagnostics = main_m22_diagnostics;
  m22_diag_record_adc(&diagnostics, stage, result);
  main_m22_diagnostics = diagnostics;
}

static enum m22_adc_init_result
main_m22_map_wait_result(enum m22_wait_result wait) {
  switch (wait) {
  case M22_WAIT_USB_ABORT:
    return M22_ADC_INIT_USB_ABORT;
  case M22_WAIT_TIMEOUT:
    return M22_ADC_INIT_TIMEOUT;
  case M22_WAIT_ERROR:
    return M22_ADC_INIT_DMA_ERROR;
  case M22_WAIT_PENDING:
  case M22_WAIT_DONE:
  default:
    return M22_ADC_INIT_OK;
  }
}

static enum m22_adc_init_result main_m22_start_analog(void) {
  uint8_t stage = (uint8_t)M22_FAULT_NONE;
  const enum m22_adc_init_result init_result =
      analog_init_m22(main_m22_allowed, main_m22_pump, &stage);
  if (init_result != M22_ADC_INIT_OK) {
    return init_result;
  }

  main_apply_analog_scan_runtime_config();

  const uint32_t start = timer_read();
  for (;;) {
    main_m22_pump();
    const enum m22_wait_result wait = m22_wait_decide(
        analog_scan_get_full_scan_generation() >= 2u, false,
        main_m22_allowed(), timer_read(), start, M22_ADC_SCAN2_TIMEOUT_MS);
    if (wait == M22_WAIT_PENDING) {
      continue;
    }
    if (wait == M22_WAIT_DONE) {
      m22_adc_policy_on_success(&main_m22_adc_policy);
      return M22_ADC_INIT_OK;
    }

    if (wait == M22_WAIT_USB_ABORT) {
      m22_diagnostics diagnostics = main_m22_diagnostics;
      diagnostics.last_stage = (uint8_t)M22_FAULT_ADC_SCAN2;
      diagnostics.last_result = (uint8_t)wait;
      main_m22_diagnostics = diagnostics;
    } else {
      main_m22_record_adc(M22_FAULT_ADC_SCAN2, (uint8_t)wait);
    }
    return main_m22_map_wait_result(wait);
  }
}

static void main_m22_start_analog_confirmed(void) {
  for (;;) {
    const enum m22_adc_init_result result = main_m22_start_analog();
    if (result == M22_ADC_INIT_OK) {
      return;
    }

    if (result == M22_ADC_INIT_USB_ABORT) {
      main_m22_power_down();
      main_m22_wait_ready();
      continue;
    }

    const enum m22_adc_action action =
        m22_adc_policy_on_fault(&main_m22_adc_policy);
    main_m22_power_down();

    if (action == M22_ADC_RETRY) {
      const uint32_t start = timer_read();
      while ((uint32_t)(timer_read() - start) < M22_ADC_RETRY_DELAY_MS) {
        main_m22_pump();
        if (!main_m22_allowed()) {
          break;
        }
      }
      main_m22_wait_ready();
      continue;
    }

    main_m22_reset_key_state();
    while (main_m22_adc_policy.latched || !main_m22_allowed()) {
      main_m22_pump();
    }
    main_m22_wait_ready();
  }
}

static void main_m22_reset_key_state(void) {
  if (!main_runtime_initialized) {
    return;
  }

  matrix_reset_runtime_state();
  layout_reset_runtime_state();
}
#endif

int main(void) {
#if defined(USB_ENUM_DIAGNOSTIC)
  board_init();
  timer_init();
  tud_init(BOARD_TUD_RHPORT);

  while (1) {
    tud_task();
#if defined(__arm__)
    __asm__ volatile ("wfi");
#endif
  }

  return 0;
#elif defined(USB_BOOT_DIAGNOSTIC_EECONFIG)
  board_init();
  timer_init();
  usb_runtime_init();
  crc32_init();
  flash_init();
  wear_leveling_init();
  eeconfig_init();
  tud_init(BOARD_TUD_RHPORT);

  while (1) {
    tud_task();
    usb_runtime_task();
#if defined(__arm__)
    __asm__ volatile ("wfi");
#endif
  }

  return 0;
#else
  // Initialize the hardware
  board_init();
  timer_init();
  usb_runtime_init();
  crc32_init();
  flash_init();

  // Initialize the persistent configuration
  wear_leveling_init();
  eeconfig_init();
#if defined(RECOVERY_RESET_CURRENT_PROFILE_RGB) && defined(RGB_ENABLED)
  (void)eeconfig_reset_profile_rgb(eeconfig->current_profile);
#endif

  // Start USB before optional peripherals so the device can still enumerate
  // even if a later hardware block fails to initialize.
  tud_init(BOARD_TUD_RHPORT);

#if defined(MOCHIKO_R22) && !defined(USB_ENUM_DIAGNOSTIC) && !defined(USB_BOOT_DIAGNOSTIC_EECONFIG)
  board_mochiko22_sensor_power_init();
  rgb_driver_init();
  rgb_driver_write(main_m22_off_frame,
                   (uint16_t)sizeof(main_m22_off_frame));
  main_m22_wait_ready();
#endif

  // Initialize the core modules
#if defined(MOCHIKO_R22) && !defined(USB_ENUM_DIAGNOSTIC) && !defined(USB_BOOT_DIAGNOSTIC_EECONFIG)
  main_m22_start_analog_confirmed();
#else
  analog_init();
  main_apply_analog_scan_runtime_config();
#endif
  matrix_init();
#if defined(RGB_ENABLED)
  rgb_init();
#endif
  hid_init();
  deferred_action_init();
  advanced_key_init();
  xinput_init();
  layout_init();
  encoder_init();
#if defined(JOYSTICK_ENABLED)
  joystick_init();
#endif
  trackball_init();
  slider_init();
  command_init();
  diagnostic_mode_init();
#if HMK_SCAN_PROFILE
  scan_profile_init();
#endif
#if HMK_SCAN_LITE_ENABLED
  scan_lite_init();
#endif
  micro_scheduler_init();

#if defined(MOCHIKO_R22) && !defined(USB_ENUM_DIAGNOSTIC) && !defined(USB_BOOT_DIAGNOSTIC_EECONFIG)
  main_runtime_initialized = true;
#endif

  while (1) {
    static uint32_t loop_count = 0;

#if HMK_SCAN_PROFILE
    // Loop counting lives in scan_profile_main_loop(); loop_count itself is
    // deliberately left unincremented so the USB cadence of the profile
    // build stays identical to the comparison builds.
    scan_profile_main_loop(diagnostic_mode_is_active());
#endif

    if (main_task_due(loop_count, HMK_USB_TASK_INTERVAL, HMK_USB_TASK_PHASE)) {
#if HMK_SCAN_PROFILE
      scan_profile_scope_t profile_usb_scope;
      scan_profile_scope_begin(&profile_usb_scope,
                               SCAN_PROFILE_TASK_MAIN_USB_DIRECT);
#endif
#if HMK_SCAN_LITE_FG
      // Main-loop direct USB, kept distinct from scheduler USB.  Sampled
      // 1/16 like the scheduler tasks; calls are counted every time.
      static uint32_t lite_usb_thin_counter = 0u;
      const uint32_t lite_usb_epoch = scan_lite_epoch();
      const bool lite_usb_measure =
          scan_lite_fg_sample_due(&lite_usb_thin_counter);
      const uint32_t lite_usb_start =
          lite_usb_measure ? board_cycle_count() : 0u;
      scan_lite_task_call(SCAN_LITE_TASK_MAIN_USB_DIRECT);
#endif
      tud_task();
      usb_runtime_task();
#if HMK_SCAN_LITE_FG
      if (lite_usb_measure) {
        scan_lite_task_sample(SCAN_LITE_TASK_MAIN_USB_DIRECT,
                              board_cycle_count() - lite_usb_start,
                              lite_usb_epoch);
      }
#endif
#if HMK_SCAN_PROFILE
      scan_profile_scope_end(&profile_usb_scope);
#endif
    }

#if defined(MOCHIKO_R22) && !defined(USB_ENUM_DIAGNOSTIC) && !defined(USB_BOOT_DIAGNOSTIC_EECONFIG)
    if (!main_m22_allowed()) {
      main_m22_power_down();
      main_m22_reset_key_state();
      main_m22_wait_ready();
      main_m22_start_analog_confirmed();
      rgb_driver_m22_recover();
      rgb_apply_config();
      continue;
    }
#endif

#if HMK_SCAN_PROFILE
    scan_profile_scope_t profile_analog_scope;
    scan_profile_scope_begin(&profile_analog_scope,
                             SCAN_PROFILE_TASK_MAIN_ANALOG_TASK);
#endif
    analog_task();
#if HMK_SCAN_PROFILE
    scan_profile_scope_end(&profile_analog_scope);
#endif
#if defined(HMK_ADC_MUX_TIMER_DMA) && HMK_ADC_MUX_TIMER_DMA
    // Both routes stopped. No more generations will arrive to drive
    // divider-gated releases. Keep pumping USB and retry pending reports.
    if (analog_mux_input_stopped()) {
      static bool released = false;
      if (!released) {
        matrix_reset_runtime_state();
        layout_reset_runtime_state();
#if defined(JOYSTICK_ENABLED)
        joystick_init();
#endif
        released = true;
      }
      hid_send_reports();
      xinput_task();
#if HMK_MUX_DMA_USB_DIAG
      mux_diag1_deferred_task(board_cycle_count);
#endif
#if HMK_ENABLE_COMMAND_TASK
      command_task();
#endif
      continue;
    }
#endif
    // matrix_task() accounts for itself (parent + fast child) in matrix.c.
    matrix_task();
#if HMK_MUX_DMA_USB_DIAG
    // Fix4 deferred Diag1 correlation: after USB service,
    // fault handling (analog_task) and scan (matrix_task),
    // before command handling.  Bounded per call, so
    // pending candidates at OP8 are a normal designed
    // state (reported explicitly), not a drained guarantee.
    mux_diag1_deferred_task(board_cycle_count);
#endif

#if HMK_SCAN_PROFILE
    scan_profile_scope_t profile_diagnostic_scope;
    scan_profile_scope_begin(&profile_diagnostic_scope,
                             SCAN_PROFILE_TASK_MAIN_DIAGNOSTIC_MODE_TASK);
#endif
    diagnostic_mode_task();
#if HMK_SCAN_PROFILE
    scan_profile_scope_end(&profile_diagnostic_scope);
#endif
    if (diagnostic_mode_is_active()) {
#if HMK_SCAN_PROFILE
      scan_profile_scope_t profile_housekeeping_scope;
      scan_profile_scope_begin(&profile_housekeeping_scope,
                               SCAN_PROFILE_TASK_MAIN_HOUSEKEEPING);
#endif
      matrix_scan_housekeeping();
#if HMK_SCAN_PROFILE
      scan_profile_scope_end(&profile_housekeeping_scope);
#endif
#if HMK_ENABLE_COMMAND_TASK
#if HMK_SCAN_PROFILE
      scan_profile_scope_t profile_command_scope;
      scan_profile_scope_begin(&profile_command_scope,
                               SCAN_PROFILE_TASK_MAIN_COMMAND_DIRECT);
#endif
      command_task();
#if HMK_SCAN_PROFILE
      scan_profile_scope_end(&profile_command_scope);
#endif
#endif
    } else {
#if HMK_SCAN_PROFILE
      scan_profile_scope_t profile_housekeeping_scope;
      scan_profile_scope_begin(&profile_housekeeping_scope,
                               SCAN_PROFILE_TASK_MAIN_HOUSEKEEPING);
#endif
      matrix_scan_housekeeping();
#if HMK_SCAN_PROFILE
      scan_profile_scope_end(&profile_housekeeping_scope);
#endif
      // micro_scheduler_run() accounts for itself (parent + task children)
      // in micro_scheduler.c.
      micro_scheduler_run();
    }
  }

  return 0;
#endif
}
