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

#include "commands.h"

#include "advanced_keys.h"
#include "analog_scan.h"
#include "diagnostic_mode.h"
#include "eeconfig.h"
#include "hardware/hardware.h"
#include "joystick.h"
#include "layout.h"
#include "matrix.h"
#include "metadata.h"
#include "micro_scheduler.h"
#include "profile_runtime.h"
#include "mux_diag1.h"
#include "mux_dma.h"
#include "rgb.h"
#include "scan_lite.h"
#include "scan_profile.h"
#include "trackball.h"
#include "tusb.h"

// Helper macro to verify command parameters
#define COMMAND_VERIFY(cond)                                                   \
  if (!(cond)) {                                                               \
    success = false;                                                           \
    break;                                                                     \
  }

static uint8_t out_buf[RAW_HID_EP_SIZE];
static uint8_t pending_request[RAW_HID_EP_SIZE];
static uint8_t pending_response[RAW_HID_EP_SIZE];
static uint16_t command_bottom_out_threshold[NUM_KEYS];
static volatile bool command_request_pending = false;
static volatile bool has_pending_response = false;
static const uint8_t keyboard_metadata[] = {KEYBOARD_METADATA};

static distance_curve_config_t command_distance_curve_staging;
static bool command_distance_curve_staged;

static bool
command_validate_gamepad_options(const gamepad_options_t *gamepad_options) {
  for (uint8_t i = 1; i < 4; i++) {
    if (gamepad_options->analog_curve[i][0] <=
        gamepad_options->analog_curve[i - 1][0])
      return false;
  }
  return true;
}

static uint32_t command_profile_base_addr(uint8_t profile) {
  return offsetof(eeconfig_t, profiles) +
         (uint32_t)profile * sizeof(eeconfig_profile_t);
}

static bool command_write_profile_bytes(uint8_t profile, uint32_t field_offset,
                                        const void *data, uint32_t len) {
  return wear_leveling_write(command_profile_base_addr(profile) + field_offset,
                             data, len);
}

static void command_reset_if_current_profile(uint8_t profile) {
  if (profile == eeconfig->current_profile)
    layout_reset_runtime_state();
}

static void command_reload_if_current_profile(uint8_t profile) {
  if (profile == eeconfig->current_profile)
    profile_runtime_reload_current();
}

static void command_apply_analog_scan_runtime_config(void) {
  if (!analog_set_mux_sample_delay_us(eeconfig->mux_sample_delay_us)) {
    (void)analog_set_mux_sample_delay_us(ADC_SAMPLE_DELAY_DEFAULT);
  }
}

void command_init(void) {
  command_request_pending = false;
  has_pending_response = false;
  command_distance_curve_staged = false;
}

bool command_enqueue(const uint8_t *buf, uint16_t len) {
  if (len != RAW_HID_EP_SIZE || command_request_pending || has_pending_response)
    return false;

  memcpy(pending_request, buf, RAW_HID_EP_SIZE);
  command_request_pending = true;
  return true;
}

static void command_fill_matrix_scan_diagnostics(command_out_buffer_t *out) {
  matrix_refresh_scan_diagnostics();
  const matrix_scan_diagnostics_t *diag = matrix_get_scan_diagnostics();
  out->matrix_scan_diagnostics.matrix_scan_count = diag->scan_count;
  out->matrix_scan_diagnostics.matrix_scan_hz = diag->matrix_scan_hz;
  out->matrix_scan_diagnostics.last_matrix_scan_us = diag->last_scan_us;
  out->matrix_scan_diagnostics.max_matrix_scan_us = diag->max_scan_us;
  out->matrix_scan_diagnostics.raw_scan_hz = diag->raw_scan_hz;
  out->matrix_scan_diagnostics.last_raw_scan_us = diag->last_raw_scan_us;
  out->matrix_scan_diagnostics.max_raw_scan_us = diag->max_raw_scan_us;
  out->matrix_scan_diagnostics.full_scan_generation =
      diag->full_scan_generation;
  out->matrix_scan_diagnostics.missed_generation_count =
      diag->missed_generation_count;
  out->matrix_scan_diagnostics.matrix_processing_divider =
      diag->matrix_processing_divider;
  out->matrix_scan_diagnostics.intentional_skip_count =
      diag->intentional_skip_count;
  out->matrix_scan_diagnostics.coalesced_generation_count =
      diag->coalesced_generation_count;
  out->matrix_scan_diagnostics.overload_missed_generation_count =
      diag->overload_missed_generation_count;
  out->matrix_scan_diagnostics.scheduler_budget_exhausted_count =
      diag->scheduler_budget_exhausted_count;
  out->matrix_scan_diagnostics.matrix_catchup_scan_count =
      diag->matrix_catchup_scan_count;
  out->matrix_scan_diagnostics.expected_matrix_scan_hz =
      diag->expected_matrix_scan_hz > UINT16_MAX
          ? UINT16_MAX
          : (uint16_t)diag->expected_matrix_scan_hz;
  out->matrix_scan_diagnostics.matrix_fast_overrun_count =
      diag->matrix_fast_overrun_count > UINT8_MAX
          ? UINT8_MAX
          : (uint8_t)diag->matrix_fast_overrun_count;
}

static void command_fill_analog_scan_diagnostics(command_out_buffer_t *out) {
  const analog_scan_diagnostics_t *diag = analog_get_scan_diagnostics();
  out->analog_scan_diagnostics.mux_sample_delay_us = diag->mux_sample_delay_us;
  out->analog_scan_diagnostics.mux_step_count = diag->mux_step_count;
  out->analog_scan_diagnostics.scan_count = diag->scan_count;
  out->analog_scan_diagnostics.last_scan_cycles = diag->last_scan_cycles;
  out->analog_scan_diagnostics.max_scan_cycles = diag->max_scan_cycles;
  out->analog_scan_diagnostics.last_scan_us = diag->last_scan_us;
  out->analog_scan_diagnostics.max_scan_us = diag->max_scan_us;
  out->analog_scan_diagnostics.estimated_scan_hz = diag->estimated_scan_hz;
  out->analog_scan_diagnostics.bad_channel_id_count =
      diag->bad_channel_id_count;
  out->analog_scan_diagnostics.dma_overrun_count = diag->dma_overrun_count;
  out->analog_scan_diagnostics.overrun_count = diag->overrun_count;
  out->analog_scan_diagnostics.spi_error_count = diag->spi_error_count;
  out->analog_scan_diagnostics.missed_scan_count = diag->missed_scan_count;
  out->analog_scan_diagnostics.dma_error_count = diag->dma_error_count;
  out->analog_scan_diagnostics.hw_fallback_count = diag->hw_fallback_count;
  out->analog_scan_diagnostics.adc_start_path = diag->adc_start_path;
}

#if MATRIX_16K_TIMING_HISTOGRAM
static bool
command_fill_scan_timing_histogram(command_out_buffer_t *out, uint8_t index) {
  const scan_timing_histogram_t *histogram = NULL;

  if (index == SCAN_TIMING_HISTOGRAM_FAST_DURATION ||
      index == SCAN_TIMING_HISTOGRAM_FAST_PERIOD) {
    histogram = matrix_get_timing_histogram(index);
  } else if (index == SCAN_TIMING_HISTOGRAM_DMA_ISR ||
             index == SCAN_TIMING_HISTOGRAM_TIMER_ISR) {
    histogram = analog_get_timing_histogram(index);
  } else if (index >= SCAN_TIMING_HISTOGRAM_USB_TASK &&
             index < SCAN_TIMING_HISTOGRAM_COUNT) {
    histogram = micro_scheduler_get_timing_histogram(index);
  }

  if (histogram == NULL) {
    return false;
  }

  out->scan_timing_histogram.index = index;
  out->scan_timing_histogram.count = histogram->count;
  out->scan_timing_histogram.median_cycles =
      scan_timing_histogram_percentile(histogram, 500u);
  out->scan_timing_histogram.p95_cycles =
      scan_timing_histogram_percentile(histogram, 950u);
  out->scan_timing_histogram.p99_cycles =
      scan_timing_histogram_percentile(histogram, 990u);
  out->scan_timing_histogram.max_cycles = histogram->max_cycles;
#if defined(F_CPU)
  out->scan_timing_histogram.cpu_hz = (uint32_t)F_CPU;
#else
  out->scan_timing_histogram.cpu_hz = 0u;
#endif
  return true;
}
#endif

void command_process(const uint8_t *buf) {
  const command_in_buffer_t *in = (const command_in_buffer_t *)buf;
  command_out_buffer_t *out = (command_out_buffer_t *)out_buf;

  memset(out_buf, 0, sizeof(out_buf));

#if HMK_MUX_DMA_ENABLED
  // C1.1: remember the in-flight / most recent command so a fault
  // record can show whether it landed near command-172 traffic.
  {
    const bool has_page =
        in->command_id == COMMAND_GET_MUX_DMA &&
        (buf[1] == MUX_DMA_OP_PAGE || buf[1] == MUX_DMA_OP_FAULT_PAGE ||
         buf[1] == MUX_DMA_OP_FAULT_EXT_PAGE ||
         buf[1] == MUX_DMA_OP_PHASE_PAGE ||
         buf[1] == MUX_DMA_OP_PHASE_EXT_PAGE ||
         buf[1] == MUX_DMA_OP_PHASE_RETRY_PAGE ||
#if HMK_MUX_DMA_USB_DIAG
         buf[1] == MUX_DMA_OP_PHASE_DIAG1_PAGE ||
#endif
         buf[1] == MUX_DMA_OP_PHASE_B13_PAGE);
    mux_dma_note_command_begin(
        in->command_id, buf[1],
        has_page ? (uint32_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8))
                 : 0u,
        has_page, board_cycle_count());
  }
#endif
  bool success = true;
  switch (in->command_id) {
  case COMMAND_FIRMWARE_VERSION: {
    out->firmware_version = FIRMWARE_VERSION;
    break;
  }
  case COMMAND_REBOOT: {
    board_reset();
    break;
  }
  case COMMAND_BOOTLOADER: {
    board_enter_bootloader();
    break;
  }
  case COMMAND_FACTORY_RESET: {
    success = eeconfig_reset();
    if (success) {
      command_apply_analog_scan_runtime_config();
      profile_runtime_reload_current();
    }
    break;
  }
  case COMMAND_RECALIBRATE: {
    matrix_recalibrate(true);
    break;
  }
  case COMMAND_ANALOG_INFO: {
    const command_in_analog_info_t *p = &in->analog_info;
    command_out_analog_info_t *o = out->analog_info;

    COMMAND_VERIFY(p->offset < NUM_KEYS);

    for (uint32_t i = 0;
         i < M_ARRAY_SIZE(out->analog_info) && i + p->offset < NUM_KEYS; i++) {
      // cppcheck-suppress arrayIndexOutOfBoundsCond ; loop bounds i+offset
      o[i].adc_value = key_matrix[i + p->offset].adc_filtered;
      // cppcheck-suppress arrayIndexOutOfBoundsCond ; loop bounds i+offset
      o[i].distance = key_matrix[i + p->offset].distance;
    }
    break;
  }
  case COMMAND_ANALOG_INFO_RAW: {
    const command_in_analog_info_t *p = &in->analog_info;
    command_out_analog_info_t *o = out->analog_info;

    COMMAND_VERIFY(p->offset < NUM_KEYS);

    for (uint32_t i = 0;
         i < M_ARRAY_SIZE(out->analog_info) && i + p->offset < NUM_KEYS; i++) {
      // cppcheck-suppress arrayIndexOutOfBoundsCond ; loop bounds i+offset
      o[i].adc_value = key_matrix[i + p->offset].adc_raw;
      // cppcheck-suppress arrayIndexOutOfBoundsCond ; loop bounds i+offset
      o[i].distance = key_matrix[i + p->offset].distance;
    }
    break;
  }
  case COMMAND_GET_ANALOG_RAW_CHANNELS: {
#if ADC_NUM_RAW_INPUTS > 0
    const command_in_analog_info_t *p = &in->analog_info;
    command_out_analog_info_t *o = out->analog_info;

    COMMAND_VERIFY(p->offset < ADC_NUM_RAW_INPUTS);

    for (uint32_t i = 0; i < M_ARRAY_SIZE(out->analog_info) &&
                         i + p->offset < ADC_NUM_RAW_INPUTS;
         i++) {
      o[i].adc_value = analog_read_raw((uint8_t)(i + p->offset));
      o[i].distance = 0u;
    }
    break;
#else
    success = false;
    break;
#endif
  }
  case COMMAND_GET_ANALOG_DEBUG_FRAMES: {
    const command_in_analog_info_t *p = &in->analog_info;
    command_out_analog_info_t *o = out->analog_info;
    const uint16_t debug_frame_count = analog_debug_frame_count();

    COMMAND_VERIFY(p->offset < debug_frame_count);

    for (uint32_t i = 0; i < M_ARRAY_SIZE(out->analog_info) &&
                         i + p->offset < debug_frame_count;
         i++) {
      o[i].adc_value = analog_read_debug_frame((uint8_t)(i + p->offset));
      o[i].distance = 0u;
    }
    break;
  }
  case COMMAND_GET_CALIBRATION: {
    out->calibration = eeconfig->calibration;
    break;
  }
  case COMMAND_SET_CALIBRATION: {
    success = EECONFIG_WRITE(calibration, &in->calibration);
    break;
  }
  case COMMAND_GET_PROFILE: {
    out->current_profile = eeconfig->current_profile;
    break;
  }
  case COMMAND_GET_OPTIONS: {
    out->options = eeconfig->options;
    break;
  }
  case COMMAND_SET_OPTIONS: {
    success = EECONFIG_WRITE(options, &in->options);
    break;
  }
  case COMMAND_RESET_PROFILE: {
    const command_in_reset_profile_t *p = &in->reset_profile;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);

    success = eeconfig_reset_profile(p->profile);
    if (success && p->profile == eeconfig->current_profile)
      profile_runtime_reload_current();
    break;
  }
  case COMMAND_DUPLICATE_PROFILE: {
    const command_in_duplicate_profile_t *p = &in->duplicate_profile;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    COMMAND_VERIFY(p->src_profile < NUM_PROFILES);

    success = EECONFIG_WRITE(profiles[p->profile],
                             &eeconfig->profiles[p->src_profile]);
    if (success && p->profile == eeconfig->current_profile)
      profile_runtime_reload_current();
    break;
  }
  case COMMAND_GET_KEYMAP: {
    const command_in_keymap_t *p = &in->keymap;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    COMMAND_VERIFY(p->layer < NUM_LAYERS);
    COMMAND_VERIFY(p->offset < NUM_KEYS);

    memcpy(out->keymap,
           eeconfig->profiles[p->profile].keymap[p->layer] + p->offset,
           M_MIN(M_ARRAY_SIZE(out->keymap), (uint32_t)(NUM_KEYS - p->offset)) *
               sizeof(uint8_t));
    break;
  }
  case COMMAND_GET_METADATA: {
    const command_in_metadata_t *p = &in->metadata;

    COMMAND_VERIFY(p->offset < sizeof(keyboard_metadata));

    out->metadata.len = sizeof(keyboard_metadata) - p->offset;
    memcpy(out->metadata.metadata, &keyboard_metadata[p->offset],
           M_MIN(sizeof(out->metadata.metadata), out->metadata.len));
    break;
  }
  case COMMAND_GET_SERIAL: {
    memset(out->serial, 0, sizeof(out->serial));
    board_serial(out->serial);
    break;
  }
  case COMMAND_SAVE_CALIBRATION_THRESHOLD: {
    for (uint32_t i = 0; i < NUM_KEYS; i++) {
      if (key_matrix[i].adc_bottom_out_value < key_matrix[i].adc_rest_value)
        command_bottom_out_threshold[i] = 0;
      else
        command_bottom_out_threshold[i] =
            key_matrix[i].adc_bottom_out_value - key_matrix[i].adc_rest_value;
    }
    success =
        EECONFIG_WRITE(bottom_out_threshold, command_bottom_out_threshold);
    break;
  }
  case COMMAND_SET_KEYMAP: {
    const command_in_keymap_t *p = &in->keymap;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    COMMAND_VERIFY(p->layer < NUM_LAYERS);
    COMMAND_VERIFY(p->offset < NUM_KEYS);
    COMMAND_VERIFY(p->len <= M_ARRAY_SIZE(p->keymap) &&
                   p->len <= NUM_KEYS - p->offset);

    const uint32_t field_offset =
        offsetof(eeconfig_profile_t, keymap) +
        p->layer * sizeof(eeconfig->profiles[0].keymap[0]) +
        p->offset * sizeof(uint8_t);
    success = command_write_profile_bytes(p->profile, field_offset, p->keymap,
                                          sizeof(uint8_t) * p->len);
    if (success)
      command_reset_if_current_profile(p->profile);
    break;
  }
  case COMMAND_GET_ACTUATION_MAP: {
    const command_in_actuation_map_t *p = &in->actuation_map;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    COMMAND_VERIFY(p->offset < NUM_KEYS);

    memcpy(out->actuation_map,
           eeconfig->profiles[p->profile].actuation_map + p->offset,
           M_MIN(M_ARRAY_SIZE(out->actuation_map),
                 (uint32_t)(NUM_KEYS - p->offset)) *
               sizeof(actuation_t));
    break;
  }
  case COMMAND_SET_ACTUATION_MAP: {
    const command_in_actuation_map_t *p = &in->actuation_map;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    COMMAND_VERIFY(p->offset < NUM_KEYS);
    COMMAND_VERIFY(p->len <= M_ARRAY_SIZE(p->actuation_map) &&
                   p->len <= NUM_KEYS - p->offset);

    const uint32_t field_offset = offsetof(eeconfig_profile_t, actuation_map) +
                                  p->offset * sizeof(actuation_t);
    success =
        command_write_profile_bytes(p->profile, field_offset, p->actuation_map,
                                    sizeof(actuation_t) * p->len);
    break;
  }
  case COMMAND_GET_ADVANCED_KEYS: {
    const command_in_advanced_keys_t *p = &in->advanced_keys;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    COMMAND_VERIFY(p->offset < NUM_ADVANCED_KEYS);

    memcpy(out->advanced_keys,
           eeconfig->profiles[p->profile].advanced_keys + p->offset,
           M_MIN(M_ARRAY_SIZE(out->advanced_keys),
                 (uint32_t)(NUM_ADVANCED_KEYS - p->offset)) *
               sizeof(advanced_key_t));
    break;
  }
  case COMMAND_SET_ADVANCED_KEYS: {
    const command_in_advanced_keys_t *p = &in->advanced_keys;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    COMMAND_VERIFY(p->offset < NUM_ADVANCED_KEYS);
    COMMAND_VERIFY(p->len <= M_ARRAY_SIZE(p->advanced_keys) &&
                   p->len <= NUM_ADVANCED_KEYS - p->offset);

    const uint32_t field_offset = offsetof(eeconfig_profile_t, advanced_keys) +
                                  p->offset * sizeof(advanced_key_t);
    success =
        command_write_profile_bytes(p->profile, field_offset, p->advanced_keys,
                                    sizeof(advanced_key_t) * p->len);
    if (success)
      command_reload_if_current_profile(p->profile);
    break;
  }
  case COMMAND_GET_TICK_RATE: {
    const command_in_tick_rate_t *p = &in->tick_rate;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);

    out->tick_rate = eeconfig->profiles[p->profile].tick_rate;
    break;
  }
  case COMMAND_SET_TICK_RATE: {
    const command_in_tick_rate_t *p = &in->tick_rate;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);

    success = command_write_profile_bytes(
        p->profile, offsetof(eeconfig_profile_t, tick_rate), &p->tick_rate,
        sizeof(p->tick_rate));
    break;
  }
  case COMMAND_GET_GAMEPAD_BUTTONS: {
    const command_in_gamepad_buttons_t *p = &in->gamepad_buttons;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    COMMAND_VERIFY(p->offset < NUM_KEYS);

    memcpy(out->gamepad_buttons,
           eeconfig->profiles[p->profile].gamepad_buttons + p->offset,
           M_MIN(M_ARRAY_SIZE(out->gamepad_buttons),
                 (uint32_t)(NUM_KEYS - p->offset)) *
               sizeof(uint8_t));
    break;
  }
  case COMMAND_SET_GAMEPAD_BUTTONS: {
    const command_in_gamepad_buttons_t *p = &in->gamepad_buttons;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    COMMAND_VERIFY(p->offset < NUM_KEYS);
    COMMAND_VERIFY(p->len <= M_ARRAY_SIZE(p->gamepad_buttons) &&
                   p->len <= NUM_KEYS - p->offset);

    const uint32_t field_offset =
        offsetof(eeconfig_profile_t, gamepad_buttons) +
        p->offset * sizeof(uint8_t);
    success = command_write_profile_bytes(
        p->profile, field_offset, p->gamepad_buttons, sizeof(uint8_t) * p->len);
    if (success)
      command_reset_if_current_profile(p->profile);
    break;
  }
  case COMMAND_GET_GAMEPAD_OPTIONS: {
    const command_in_gamepad_options_t *p = &in->gamepad_options;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);

    out->gamepad_options = eeconfig->profiles[p->profile].gamepad_options;
    break;
  }
  case COMMAND_SET_GAMEPAD_OPTIONS: {
    const command_in_gamepad_options_t *p = &in->gamepad_options;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    COMMAND_VERIFY(command_validate_gamepad_options(&p->gamepad_options));

    success = command_write_profile_bytes(
        p->profile, offsetof(eeconfig_profile_t, gamepad_options),
        &p->gamepad_options, sizeof(p->gamepad_options));
    if (success)
      command_reset_if_current_profile(p->profile);
    break;
  }
  case COMMAND_GET_MACROS: {
    const command_in_macros_t *p = &in->macros;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    COMMAND_VERIFY(p->offset < NUM_MACROS);

    memcpy(
        out->macros, eeconfig->profiles[p->profile].macros + p->offset,
        M_MIN(M_ARRAY_SIZE(out->macros), (uint32_t)(NUM_MACROS - p->offset)) *
            sizeof(macro_t));
    break;
  }
  case COMMAND_SET_MACROS: {
    const command_in_macros_t *p = &in->macros;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    COMMAND_VERIFY(p->offset < NUM_MACROS);
    COMMAND_VERIFY(p->len <= M_ARRAY_SIZE(p->macros) &&
                   p->len <= NUM_MACROS - p->offset);

    // EECONFIG_WRITE_N cannot be used here because the field contains variables
    // (p->profile, p->offset), which are not allowed in offsetof().
    const uint32_t field_offset =
        offsetof(eeconfig_profile_t, macros) + p->offset * sizeof(macro_t);
    success = command_write_profile_bytes(p->profile, field_offset, p->macros,
                                          sizeof(macro_t) * p->len);
    if (success)
      command_reset_if_current_profile(p->profile);
    break;
  }
#if defined(RGB_ENABLED)
  case COMMAND_GET_RGB_CONFIG: {
    const command_in_rgb_config_t *p = &in->rgb_config;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    COMMAND_VERIFY(p->offset < sizeof(rgb_config_t));

    const rgb_config_t *config = &eeconfig->profiles[p->profile].rgb_config;
    memcpy(out->rgb_config_data, ((const uint8_t *)config) + p->offset,
           M_MIN(M_ARRAY_SIZE(out->rgb_config_data),
                 (uint32_t)(sizeof(rgb_config_t) - p->offset)));
    break;
  }
  case COMMAND_SET_RGB_CONFIG: {
    const command_in_rgb_config_t *p = &in->rgb_config;

    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    COMMAND_VERIFY(p->offset < sizeof(rgb_config_t));
    COMMAND_VERIFY(p->len <= M_ARRAY_SIZE(p->data) &&
                   p->len <= sizeof(rgb_config_t) - p->offset);

    const uint32_t field_offset =
        offsetof(eeconfig_profile_t, rgb_config) + p->offset * sizeof(uint8_t);
    success = command_write_profile_bytes(p->profile, field_offset, p->data,
                                          sizeof(uint8_t) * p->len);

    if (success && p->profile == eeconfig->current_profile) {
      memcpy(rgb_get_config(), &eeconfig->profiles[p->profile].rgb_config,
             sizeof(rgb_config_t));
      rgb_apply_config();
    }
    break;
  }
#endif
#if defined(JOYSTICK_ENABLED)
  case COMMAND_GET_JOYSTICK_STATE: {
    joystick_state_t state = joystick_get_state();
    out->joystick_state.profile = eeconfig->current_profile;
    out->joystick_state.raw_x = state.raw_x;
    out->joystick_state.raw_y = state.raw_y;
    out->joystick_state.out_x = state.out_x;
    out->joystick_state.out_y = state.out_y;
    out->joystick_state.sw = state.sw;
    out->joystick_state.calibrated_x = state.calibrated_x;
    out->joystick_state.calibrated_y = state.calibrated_y;
    out->joystick_state.corrected_x = state.corrected_x;
    out->joystick_state.corrected_y = state.corrected_y;
    break;
  }
  case COMMAND_GET_JOYSTICK_CONFIG: {
    const command_in_joystick_config_t *p = &in->joystick_config;
    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    joystick_config_t config;
    memcpy(&config, &eeconfig->profiles[p->profile].joystick_config,
           sizeof(config));
    memcpy(out->joystick_config.data, &config, sizeof(joystick_config_t));
    break;
  }
  case COMMAND_SET_JOYSTICK_CONFIG: {
    const command_in_joystick_config_t *p = &in->joystick_config;
    joystick_config_t joystick_config;
    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    memcpy(&joystick_config, &p->joystick_config, sizeof(joystick_config));
    joystick_config = joystick_normalize_config(joystick_config);

    success = command_write_profile_bytes(
        p->profile, offsetof(eeconfig_profile_t, joystick_config),
        &joystick_config, sizeof(joystick_config_t));

    if (success)
      command_reset_if_current_profile(p->profile);
    break;
  }
#endif
#if defined(RGB_ENABLED)
  case COMMAND_SET_HOST_TIME: {
    const command_in_host_time_t *p = &in->host_time;

    COMMAND_VERIFY(p->hours < 24u);
    COMMAND_VERIFY(p->minutes < 60u);
    COMMAND_VERIFY(p->seconds < 60u);

    rgb_set_clock_time(p->hours, p->minutes, p->seconds);
    break;
  }
#endif
  case COMMAND_GET_TRACKBALL_STATE: {
    trackball_diagnostic_state_t state;
    trackball_get_state(&state);
    out->trackball_state.enabled = state.enabled;
    out->trackball_state.current_cpi = state.current_cpi;
    out->trackball_state.last_dx = state.last_dx;
    out->trackball_state.last_dy = state.last_dy;
    break;
  }
#if defined(TRACKBALL_ENABLED)
  case COMMAND_GET_TRACKBALL_CONFIG: {
    const command_in_trackball_config_t *p = &in->trackball_config;
    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    trackball_config_t config;
    memcpy(&config, &eeconfig->profiles[p->profile].trackball_config,
           sizeof(config));
    memcpy(out->trackball_config.data, &config, sizeof(trackball_config_t));
    break;
  }
  case COMMAND_SET_TRACKBALL_CONFIG: {
    const command_in_trackball_config_t *p = &in->trackball_config;
    trackball_config_t config;
    COMMAND_VERIFY(p->profile < NUM_PROFILES);
    memcpy(&config, &p->trackball_config, sizeof(config));
    config = trackball_normalize_config(config);

    success = command_write_profile_bytes(
        p->profile, offsetof(eeconfig_profile_t, trackball_config), &config,
        sizeof(trackball_config_t));

    if (success)
      command_reset_if_current_profile(p->profile);
    break;
  }
#endif
  case COMMAND_GET_ANALOG_SCAN_CONFIG: {
    out->analog_scan_config.mux_sample_delay_us =
        analog_get_mux_sample_delay_us();
    break;
  }
  case COMMAND_SET_ANALOG_SCAN_CONFIG: {
    const uint16_t previous_delay_us = analog_get_mux_sample_delay_us();

    COMMAND_VERIFY(analog_set_mux_sample_delay_us(
        in->analog_scan_config.mux_sample_delay_us));

    success = EECONFIG_WRITE(mux_sample_delay_us,
                             &in->analog_scan_config.mux_sample_delay_us);
    if (!success) {
      (void)analog_set_mux_sample_delay_us(previous_delay_us);
    }
    break;
  }
  case COMMAND_GET_KALMAN_CONFIG: {
    memcpy(&out->kalman_config, matrix_get_kalman_config(),
           sizeof(out->kalman_config));
    break;
  }
  case COMMAND_SET_KALMAN_CONFIG: {
    success = matrix_set_kalman_config(&in->kalman_config);
    break;
  }
  case COMMAND_GET_DISTANCE_CURVE_CONFIG: {
    const command_in_distance_curve_config_get_t *p =
        &in->distance_curve_config_get;
    const distance_curve_config_t *config = matrix_get_distance_curve_config();
    const uint32_t config_size = (uint32_t)sizeof(*config);

    COMMAND_VERIFY(p->offset < config_size);

    const uint32_t remaining = config_size - p->offset;
    out->distance_curve_config.len =
        (uint8_t)(remaining < COMMAND_DISTANCE_CURVE_CHUNK_SIZE
                      ? remaining
                      : COMMAND_DISTANCE_CURVE_CHUNK_SIZE);
    memcpy(out->distance_curve_config.data,
           ((const uint8_t *)config) + p->offset,
           out->distance_curve_config.len);
    break;
  }
  case COMMAND_SET_DISTANCE_CURVE_CONFIG: {
    const command_in_distance_curve_config_set_t *p =
        &in->distance_curve_config_set;
    const uint32_t config_size =
        (uint32_t)sizeof(command_distance_curve_staging);

    COMMAND_VERIFY(p->len <= COMMAND_DISTANCE_CURVE_CHUNK_SIZE);
    COMMAND_VERIFY(p->offset < config_size);
    COMMAND_VERIFY((uint32_t)p->offset + p->len <= config_size);

    if (p->offset == 0u) {
      memset(&command_distance_curve_staging, 0,
             sizeof(command_distance_curve_staging));
      command_distance_curve_staged = true;
    }

    COMMAND_VERIFY(command_distance_curve_staged);
    memcpy(((uint8_t *)&command_distance_curve_staging) + p->offset, p->data,
           p->len);

    if ((uint32_t)p->offset + p->len == config_size) {
      success =
          matrix_set_distance_curve_config(&command_distance_curve_staging);
      command_distance_curve_staged = false;
    }
    break;
  }
  case COMMAND_GET_DIAGNOSTIC_MODE: {
    out->diagnostic_mode.active = diagnostic_mode_is_active();
    break;
  }
  case COMMAND_SET_DIAGNOSTIC_MODE: {
    COMMAND_VERIFY(analog_diag_channel_identity_enabled());
    diagnostic_mode_set_active(in->diagnostic_mode.active);
    out->diagnostic_mode.active = diagnostic_mode_is_active();
    break;
  }
  case COMMAND_CAPTURE_ANALOG_DIAG_BASELINE: {
    COMMAND_VERIFY(analog_diag_channel_identity_enabled());
    COMMAND_VERIFY(diagnostic_mode_is_active());
    diagnostic_mode_touch();
    analog_diag_capture_baseline();
    break;
  }
  case COMMAND_RUN_ANALOG_CHANNEL_IDENTITY_TEST: {
    const command_in_analog_channel_identity_test_t *p =
        &in->analog_channel_identity_test;
    command_out_analog_channel_identity_result_t *o =
        &out->analog_channel_identity_result;
    analog_channel_identity_result_t result;

    COMMAND_VERIFY(diagnostic_mode_is_active());
    diagnostic_mode_touch();
    COMMAND_VERIFY(p->expected_key < NUM_KEYS);
    COMMAND_VERIFY(analog_diag_run_channel_identity_test(
        p->expected_key, p->min_delta, p->max_secondary_ratio_percent,
        &result));

    o->expected_key = result.expected_key;
    o->expected_step = result.expected_step;
    o->expected_lane = result.expected_lane;
    o->observed_max_step = result.observed_max_step;
    o->observed_max_lane = result.observed_max_lane;
    o->observed_logical_key = result.observed_logical_key;
    o->observed_second_step = result.observed_second_step;
    o->observed_second_lane = result.observed_second_lane;
    o->observed_max_delta = result.observed_max_delta;
    o->observed_second_delta = result.observed_second_delta;
    o->min_delta = result.min_delta;
    o->max_secondary_ratio_percent = result.max_secondary_ratio_percent;
    o->failure_reason = (uint8_t)result.failure_reason;
    o->pass = result.pass;
    break;
  }
  case COMMAND_GET_ANALOG_RAW_BY_STEP: {
    const command_in_analog_raw_by_step_t *p = &in->analog_raw_by_step;
    command_out_analog_raw_by_step_t *o = &out->analog_raw_by_step;
    const uint8_t lane_count = analog_diag_adc_lane_count();

    COMMAND_VERIFY(analog_diag_channel_identity_enabled());
    COMMAND_VERIFY(diagnostic_mode_is_active());
    diagnostic_mode_touch();
    COMMAND_VERIFY(p->step < analog_diag_mux_step_count());
    COMMAND_VERIFY(lane_count <= COMMAND_ANALOG_DIAG_MAX_ADC_LANES);

    o->step = p->step;
    o->lane_count = lane_count;
    for (uint8_t lane = 0; lane < lane_count; lane++) {
      o->raw_by_lane[lane] = analog_diag_read_raw_by_step(p->step, lane);
      o->baseline_by_lane[lane] =
          analog_diag_read_baseline_by_step(p->step, lane);
      o->delta_by_lane[lane] = analog_diag_read_delta_by_step(p->step, lane);
    }
    break;
  }
  case COMMAND_GET_MATRIX_SCAN_DIAGNOSTICS: {
    command_fill_matrix_scan_diagnostics(out);
    break;
  }
  case COMMAND_RESET_MATRIX_SCAN_DIAGNOSTICS: {
    // Preserve the processing schedule and also clear the scheduler task
    // histograms so one reset starts a consistent measurement window.
    matrix_reset_scan_diagnostics_preserve_schedule();
    micro_scheduler_reset_timing_histograms();
#if HMK_SCAN_PROFILE
    scan_profile_reset_all();
#endif
#if HMK_SCAN_LITE_ENABLED
    scan_lite_reset_all();
#endif
    break;
  }
  case COMMAND_GET_ANALOG_SCAN_DIAGNOSTICS: {
    command_fill_analog_scan_diagnostics(out);
    break;
  }
#if defined(HMK_ADC_HW_TRIGGER) && HMK_ADC_HW_TRIGGER
  case COMMAND_GET_ADC_HW_FAILURE: {
    _Static_assert(sizeof(hmk_adc_failure_t) + 1u <= RAW_HID_EP_SIZE,
                   "ADC snapshot exceeds Raw HID report");
    memcpy(out_buf + 1, analog_get_hw_failure(), sizeof(hmk_adc_failure_t));
    break;
  }
#endif
  case COMMAND_RESET_ANALOG_SCAN_DIAGNOSTICS: {
    // analog_reset_scan_diagnostics() keeps the ADC start path, the HW
    // fallback count and the DMA error count (and the 169 failure record).
    analog_reset_scan_diagnostics();
#if HMK_SCAN_PROFILE
    scan_profile_reset_all();
#endif
#if HMK_SCAN_LITE_ENABLED
    scan_lite_reset_all();
#endif
    break;
  }
#if MATRIX_16K_TIMING_HISTOGRAM
  case COMMAND_GET_SCAN_TIMING_HISTOGRAM: {
    COMMAND_VERIFY(command_fill_scan_timing_histogram(
        out, in->scan_timing_histogram.index));
    break;
  }
#endif
#if HMK_SCAN_PROFILE
  case COMMAND_GET_SCAN_PROFILE: {
    // Payload after the command id: [0]=op, and for PAGE
    // [1:3]=page_index u16LE, [3:7]=expected_snapshot_id u32LE.
    switch (buf[1]) {
    case SCAN_PROFILE_OP_QUERY: {
      success = scan_profile_command_query(out_buf + 1);
      break;
    }
    case SCAN_PROFILE_OP_RESET: {
      matrix_reset_scan_diagnostics_preserve_schedule();
      analog_reset_scan_diagnostics();
      micro_scheduler_reset_timing_histograms();
      scan_profile_reset_all();
      success = scan_profile_command_reset_response(out_buf + 1);
      break;
    }
    case SCAN_PROFILE_OP_COMMIT: {
      matrix_refresh_scan_diagnostics();
      const matrix_scan_diagnostics_t *matrix_diag =
          matrix_get_scan_diagnostics();
      const analog_scan_diagnostics_t *analog_diag =
          analog_get_scan_diagnostics();
      const scan_profile_snapshot_source_t source = {
          .full_scan_generation = matrix_diag->full_scan_generation,
          .matrix_scan_count = matrix_diag->scan_count,
          .missed_generation_count = matrix_diag->missed_generation_count,
          .matrix_processing_divider =
              matrix_diag->matrix_processing_divider,
          .adc_start_path = analog_diag->adc_start_path,
          .hw_fallback_count = analog_diag->hw_fallback_count,
          .analog_dma_error_count = analog_diag->dma_error_count,
          .diagnostic_mode_active = diagnostic_mode_is_active(),
      };
      success = scan_profile_command_commit(&source, out_buf + 1);
      break;
    }
    case SCAN_PROFILE_OP_PAGE: {
      const uint16_t page_index =
          (uint16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
      const uint32_t expected_snapshot_id =
          (uint32_t)buf[4] | ((uint32_t)buf[5] << 8) |
          ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 24);
      success = scan_profile_command_read_page(page_index,
                                               expected_snapshot_id,
                                               out_buf + 1);
      break;
    }
    default: {
      success = false;
      break;
    }
    }
    break;
  }
#endif
#if HMK_SCAN_LITE_ENABLED
  case COMMAND_GET_SCAN_LITE: {
    // Same payload shape as command 170: [0]=op, PAGE adds
    // [1:3]=page_index u16LE, [3:7]=expected_snapshot_id u32LE.
    switch (buf[1]) {
    case SCAN_LITE_OP_QUERY: {
      success = scan_lite_command_query(out_buf + 1);
      break;
    }
    case SCAN_LITE_OP_RESET: {
      matrix_reset_scan_diagnostics_preserve_schedule();
      analog_reset_scan_diagnostics();
      micro_scheduler_reset_timing_histograms();
      scan_lite_reset_all();
      success = scan_lite_command_reset_response(out_buf + 1);
      break;
    }
    case SCAN_LITE_OP_COMMIT: {
      matrix_refresh_scan_diagnostics();
      const matrix_scan_diagnostics_t *matrix_diag =
          matrix_get_scan_diagnostics();
      const analog_scan_diagnostics_t *analog_diag =
          analog_get_scan_diagnostics();
      const scan_lite_snapshot_source_t source = {
          .generation = matrix_diag->full_scan_generation,
          .matrix_scan_count = matrix_diag->scan_count,
          .missed_generation_count = matrix_diag->missed_generation_count,
          .matrix_processing_divider =
              matrix_diag->matrix_processing_divider,
          .adc_start_path = analog_diag->adc_start_path,
          .hw_fallback_count = analog_diag->hw_fallback_count,
          .analog_dma_error_count = analog_diag->dma_error_count,
          .diagnostic_mode_active = diagnostic_mode_is_active(),
      };
      success = scan_lite_command_commit(&source, out_buf + 1);
      break;
    }
    case SCAN_LITE_OP_PAGE: {
      const uint16_t page_index =
          (uint16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
      const uint32_t expected_snapshot_id =
          (uint32_t)buf[4] | ((uint32_t)buf[5] << 8) |
          ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 24);
      success = scan_lite_command_read_page(page_index, expected_snapshot_id,
                                            out_buf + 1);
      break;
    }
    default: {
      success = false;
      break;
    }
    }
    break;
  }
#endif
#if HMK_MUX_DMA_ENABLED
  case COMMAND_GET_MUX_DMA: {
    // Same payload shape as commands 170/171.
    switch (buf[1]) {
    case MUX_DMA_OP_QUERY: {
      success = mux_dma_command_query(out_buf + 1);
      break;
    }
    case MUX_DMA_OP_RESET: {
      matrix_reset_scan_diagnostics_preserve_schedule();
      analog_reset_scan_diagnostics();
      micro_scheduler_reset_timing_histograms();
#if HMK_SCAN_LITE_ENABLED
      scan_lite_reset_all();
#endif
      mux_dma_reset_diagnostics();
      success = mux_dma_command_reset_response(out_buf + 1);
      break;
    }
    case MUX_DMA_OP_COMMIT: {
      matrix_refresh_scan_diagnostics();
      const matrix_scan_diagnostics_t *matrix_diag =
          matrix_get_scan_diagnostics();
      mux_dma_snapshot_source_t source;
      analog_mux_dma_snapshot_source(&source);
      source.matrix_scan_count = matrix_diag->scan_count;
      source.missed_generation_count = matrix_diag->missed_generation_count;
      success = mux_dma_command_commit(&source, out_buf + 1);
      break;
    }
    case MUX_DMA_OP_PAGE: {
      const uint16_t page_index =
          (uint16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
      const uint32_t expected_snapshot_id =
          (uint32_t)buf[4] | ((uint32_t)buf[5] << 8) |
          ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 24);
      success = mux_dma_command_read_page(page_index, expected_snapshot_id,
                                          out_buf + 1);
      break;
    }
    case MUX_DMA_OP_FAULT_INFO: {
      // No COMMIT: report the first-fault record state directly, with
      // the current path kept distinct from the at-fault path.
      success = mux_dma_command_fault_info(
          analog_get_scan_diagnostics()->adc_start_path, out_buf + 1);
      break;
    }
    case MUX_DMA_OP_FAULT_PAGE: {
      const uint16_t page_index =
          (uint16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
      const uint32_t expected_record_id =
          (uint32_t)buf[4] | ((uint32_t)buf[5] << 8) |
          ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 24);
      success = mux_dma_command_fault_page(page_index, expected_record_id,
                                          out_buf + 1);
      break;
    }
    case MUX_DMA_OP_FAULT_EXT_INFO: {
      success = mux_dma_command_fault_ext_info(out_buf + 1);
      break;
    }
    case MUX_DMA_OP_FAULT_EXT_PAGE: {
      const uint16_t page_index =
          (uint16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
      const uint32_t expected_record_id =
          (uint32_t)buf[4] | ((uint32_t)buf[5] << 8) |
          ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 24);
      success = mux_dma_command_fault_ext_page(page_index, expected_record_id,
                                              out_buf + 1);
      break;
    }
    case MUX_DMA_OP_PHASE_SNAPSHOT: {
      // Unit B1 aggregate snapshot (ops 8/9); no COMMIT/RESET first,
      // counters are since boot.
      success = mux_dma_command_phase_snapshot(
          analog_mux_get_start_serial(),
          analog_get_scan_diagnostics()->adc_start_path, out_buf + 1);
      break;
    }
    case MUX_DMA_OP_PHASE_PAGE: {
      const uint16_t page_index =
          (uint16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
      const uint32_t expected_snapshot_id =
          (uint32_t)buf[4] | ((uint32_t)buf[5] << 8) |
          ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 24);
      success = mux_dma_command_phase_page(page_index,
                                           expected_snapshot_id,
                                           out_buf + 1);
      break;
    }
    case MUX_DMA_OP_PHASE_EXT_SNAPSHOT: {
      // B1.1 extension aggregate (ops 10/11); serves only the
      // record committed by the preceding op 8, never re-aggregates.
      success = mux_dma_command_phase_ext_snapshot(out_buf + 1);
      break;
    }
    case MUX_DMA_OP_PHASE_EXT_PAGE: {
      const uint16_t page_index =
          (uint16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
      const uint32_t expected_snapshot_id =
          (uint32_t)buf[4] | ((uint32_t)buf[5] << 8) |
          ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 24);
      success = mux_dma_command_phase_ext_page(page_index,
                                              expected_snapshot_id,
                                              out_buf + 1);
      break;
    }
    case MUX_DMA_OP_PHASE_RETRY_SNAPSHOT: {
      // B1.2 retry aggregate (ops 12/13); serves only the record
      // committed by the preceding op 8, never re-aggregates.
      success = mux_dma_command_phase_retry_snapshot(out_buf + 1);
      break;
    }
    case MUX_DMA_OP_PHASE_RETRY_PAGE: {
      const uint16_t page_index =
          (uint16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
      const uint32_t expected_snapshot_id =
          (uint32_t)buf[4] | ((uint32_t)buf[5] << 8) |
          ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 24);
      success = mux_dma_command_phase_retry_page(page_index,
                                                expected_snapshot_id,
                                                out_buf + 1);
      break;
    }
    case MUX_DMA_OP_PHASE_B13_SNAPSHOT: {
      // B1.3 profile + retry-follow aggregate (ops 14/15); serves
      // only the record committed by the preceding op 8.
      success = mux_dma_command_phase_b13_snapshot(out_buf + 1);
      break;
    }
    case MUX_DMA_OP_PHASE_B13_PAGE: {
      const uint16_t page_index =
          (uint16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
      const uint32_t expected_snapshot_id =
          (uint32_t)buf[4] | ((uint32_t)buf[5] << 8) |
          ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 24);
      success = mux_dma_command_phase_b13_page(page_index,
                                              expected_snapshot_id,
                                              out_buf + 1);
      break;
    }
#if HMK_MUX_DMA_USB_DIAG
    case MUX_DMA_OP_PHASE_DIAG1_SNAPSHOT: {
      // Diag1 USB correlation record (ops 16/17, D01 only);
      // serves only the record committed by op 8.
      success = mux_diag1_command_snapshot(out_buf + 1);
      break;
    }
    case MUX_DMA_OP_PHASE_DIAG1_PAGE: {
      const uint16_t page_index =
          (uint16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
      const uint32_t expected_snapshot_id =
          (uint32_t)buf[4] | ((uint32_t)buf[5] << 8) |
          ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 24);
      success = mux_diag1_command_page(page_index,
                                       expected_snapshot_id,
                                       out_buf + 1);
      break;
    }
#endif
    default: {
      success = false;
      break;
    }
    }
    break;
  }
#endif
  default: {
    // Unknown command
    success = false;
    break;
  }
  }

#if HMK_MUX_DMA_ENABLED
  mux_dma_note_command_end(board_cycle_count());
#endif
  // Echo the command ID back to the host if successful
  out->command_id = success ? in->command_id : COMMAND_UNKNOWN;

  memcpy(pending_response, out_buf, RAW_HID_EP_SIZE);
  has_pending_response = true;
}

void command_task(void) {
  if (command_request_pending && !has_pending_response) {
    command_process(pending_request);
    command_request_pending = false;
  }

  if (has_pending_response && tud_hid_n_ready(USB_ITF_RAW_HID) &&
      tud_hid_n_report(USB_ITF_RAW_HID, 0, pending_response, RAW_HID_EP_SIZE)) {
    has_pending_response = false;
  }
}
