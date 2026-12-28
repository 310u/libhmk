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

#include "hardware/hardware.h"
#include "usb_bootstrap.h"

#include "at32f402_405.h"
#include "analog_scan.h"
#include "mux_diag1.h"
#include "mux_dma.h"
#include "scan_lite.h"
#include "scan_profile.h"

#if !defined(HMK_ADC_HW_TRIGGER)
#define HMK_ADC_HW_TRIGGER 0
#endif
#if !defined(HMK_16K_EXPERIMENT_BOARD)
#define HMK_16K_EXPERIMENT_BOARD 0
#endif
#if (HMK_ADC_HW_TRIGGER || HMK_ADC_DMA_FAST) && !HMK_16K_EXPERIMENT_BOARD
#error "HMK_ADC_HW_TRIGGER/HMK_ADC_DMA_FAST are mochiko40he experiment only"
#endif
#if HMK_ADC_HW_TRIGGER && (ADC_NUM_MUX_INPUTS != 5 || ADC_NUM_RAW_INPUTS != 2 || \
                           ADC_NUM_MUX_SELECT_PINS != 3 || defined(MOCHIKO_R22))
#error "HMK_ADC_HW_TRIGGER requires 5 mux + 2 raw inputs, 3 select pins, non-R22"
#endif
#if HMK_MUX_DMA_ENABLED && (!HMK_ADC_HW_TRIGGER || !HMK_16K_EXPERIMENT_BOARD || \
                            ADC_NUM_MUX_INPUTS != 5 || ADC_NUM_RAW_INPUTS != 2 || \
                            ADC_NUM_MUX_SELECT_PINS != 3 || defined(MOCHIKO_R22))
#error "Phase 3-C requires HW trigger, 5 mux + 2 raw, 3 select pins, non-R22"
#endif
#if HMK_ADC_MUX_TIMER_DMA && (HMK_SCAN_LITE_IRQ || HMK_SCAN_PROFILE)
#error "C1 must not advertise the 171 DMA feature or Full profile"
#endif
#if HMK_ADC_HW_TRIGGER || HMK_ADC_DMA_FAST
#include "hmk_adc_timing.h"
#endif
#define ANALOG_PHASE2_FAULT_HANDLING (HMK_ADC_HW_TRIGGER || HMK_ADC_DMA_FAST)

#if defined(MOCHIKO_R22)
#include "mochiko22.h"
#endif

#if defined(ANALOG_BACKEND_MCU_ADC)

#ifndef ANALOG_IRQ_PREEMPT_PRIORITY
#define ANALOG_IRQ_PREEMPT_PRIORITY 1
#endif

#ifndef ANALOG_IRQ_SUBPRIORITY
#define ANALOG_IRQ_SUBPRIORITY 0
#endif

// GPIO ports for each ADC channel
static gpio_type *channel_ports[] = {
    GPIOA, GPIOA, GPIOA, GPIOA, GPIOA, GPIOA, GPIOA, GPIOA,
    GPIOB, GPIOB, GPIOC, GPIOC, GPIOC, GPIOC, GPIOC, GPIOC,
};

_Static_assert(M_ARRAY_SIZE(channel_ports) == ADC_NUM_CHANNELS,
               "Invalid number of ADC channels");

// GPIO pins for each ADC channel
static const uint16_t channel_pins[] = {
    GPIO_PINS_0, GPIO_PINS_1, GPIO_PINS_2, GPIO_PINS_3,
    GPIO_PINS_4, GPIO_PINS_5, GPIO_PINS_6, GPIO_PINS_7,
    GPIO_PINS_0, GPIO_PINS_1, GPIO_PINS_0, GPIO_PINS_1,
    GPIO_PINS_2, GPIO_PINS_3, GPIO_PINS_4, GPIO_PINS_5,
};

_Static_assert(M_ARRAY_SIZE(channel_pins) == ADC_NUM_CHANNELS,
               "Invalid number of ADC channels");

#if ADC_NUM_MUX_INPUTS > 0
// ADC channels connected to each multiplexer input
static const uint8_t mux_input_channels[] = ADC_MUX_INPUT_CHANNELS;

_Static_assert(M_ARRAY_SIZE(mux_input_channels) == ADC_NUM_MUX_INPUTS,
               "Invalid number of ADC multiplexer inputs");

// GPIO ports for each multiplexer select pin
static gpio_type *mux_select_ports[] = ADC_MUX_SELECT_PORTS;

_Static_assert(M_ARRAY_SIZE(mux_select_ports) == ADC_NUM_MUX_SELECT_PINS,
               "Invalid number of multiplexer select pins");

// GPIO pins for each multiplexer select pin
static const uint16_t mux_select_pins[] = ADC_MUX_SELECT_PINS;

_Static_assert(M_ARRAY_SIZE(mux_select_pins) == ADC_NUM_MUX_SELECT_PINS,
               "Invalid number of multiplexer select pins");
#endif

#if ANALOG_MUX_GPIO_SCR && ADC_NUM_MUX_INPUTS > 0
static gpio_type *analog_mux_scr_port;
static uint32_t analog_mux_scr_masks[1u << ADC_NUM_MUX_SELECT_PINS];
static bool analog_mux_scr_ready;
#endif

#if ADC_NUM_MUX_INPUTS > 0
__attribute__((always_inline)) static inline void
analog_mux_select_channel(uint8_t channel) {
#if ANALOG_MUX_GPIO_SCR
  if (analog_mux_scr_ready) {
    // AT32 GPIO SCR lower 16 bits set, upper 16 bits clear, so one write
    // updates only the listed select pins; never read-modify-write the whole
    // output port.
    analog_mux_scr_port->scr =
        analog_mux_scr_masks[channel & ((1u << ADC_NUM_MUX_SELECT_PINS) - 1u)];
    return;
  }
#endif
  for (uint32_t i = 0; i < ADC_NUM_MUX_SELECT_PINS; i++) {
    gpio_bits_write(mux_select_ports[i], mux_select_pins[i],
                    (confirm_state)((channel >> i) & 1));
  }
}

#if ANALOG_MUX_GPIO_SCR
static void analog_mux_scr_init(void) {
  analog_mux_scr_ready = false;
  if (ADC_NUM_MUX_SELECT_PINS == 0) {
    return;
  }

  gpio_type *port = mux_select_ports[0];
  for (uint32_t i = 1; i < ADC_NUM_MUX_SELECT_PINS; i++) {
    if (mux_select_ports[i] != port) {
      return;
    }
  }

  const uint32_t channel_count = 1u << ADC_NUM_MUX_SELECT_PINS;
  for (uint32_t channel = 0; channel < channel_count; channel++) {
    analog_mux_scr_masks[channel] = scan_timing_mux_scr_mask(
        mux_select_pins, (uint32_t)ADC_NUM_MUX_SELECT_PINS, channel);
  }
  analog_mux_scr_port = port;
  analog_mux_scr_ready = true;
}
#endif
#endif

#if ADC_NUM_RAW_INPUTS > 0
// ADC channels connected to each raw input
static const uint8_t raw_input_channels[] = ADC_RAW_INPUT_CHANNELS;

_Static_assert(M_ARRAY_SIZE(raw_input_channels) == ADC_NUM_RAW_INPUTS,
               "Invalid number of ADC raw inputs");
#endif

#if DIGITAL_NUM_INPUTS > 0
// GPIO ports for each digital input.
static gpio_type *digital_input_ports[] = DIGITAL_INPUT_PORTS;

_Static_assert(M_ARRAY_SIZE(digital_input_ports) == DIGITAL_NUM_INPUTS,
               "Invalid number of digital input ports");

// GPIO pins for each digital input.
static const uint16_t digital_input_pins[] = DIGITAL_INPUT_PINS;

_Static_assert(M_ARRAY_SIZE(digital_input_pins) == DIGITAL_NUM_INPUTS,
               "Invalid number of digital input pins");

// Vector containing the physical key number for each digital input.
static const uint16_t digital_input_vector[] = DIGITAL_INPUT_VECTOR;

_Static_assert(M_ARRAY_SIZE(digital_input_vector) == DIGITAL_NUM_INPUTS,
               "Invalid number of digital input mappings");

static void analog_enable_gpio_clock(gpio_type *port) {
  if (port == NULL) {
    return;
  }
#if defined(GPIOA)
  if (port == GPIOA) {
    crm_periph_clock_enable(CRM_GPIOA_PERIPH_CLOCK, TRUE);
    return;
  }
#endif
#if defined(GPIOB)
  if (port == GPIOB) {
    crm_periph_clock_enable(CRM_GPIOB_PERIPH_CLOCK, TRUE);
    return;
  }
#endif
#if defined(GPIOC)
  if (port == GPIOC) {
    crm_periph_clock_enable(CRM_GPIOC_PERIPH_CLOCK, TRUE);
    return;
  }
#endif
#if defined(GPIOD)
  if (port == GPIOD) {
    crm_periph_clock_enable(CRM_GPIOD_PERIPH_CLOCK, TRUE);
    return;
  }
#endif
#if defined(GPIOE)
  if (port == GPIOE) {
    crm_periph_clock_enable(CRM_GPIOE_PERIPH_CLOCK, TRUE);
    return;
  }
#endif
#if defined(GPIOF)
  if (port == GPIOF) {
    crm_periph_clock_enable(CRM_GPIOF_PERIPH_CLOCK, TRUE);
    return;
  }
#endif
}

static void analog_init_digital_inputs(void) {
  for (uint32_t i = 0; i < DIGITAL_NUM_INPUTS; i++) {
    gpio_init_type digital_gpio_init;

    analog_enable_gpio_clock(digital_input_ports[i]);

    gpio_default_para_init(&digital_gpio_init);
    digital_gpio_init.gpio_pins = digital_input_pins[i];
    digital_gpio_init.gpio_mode = GPIO_MODE_INPUT;
#if defined(DIGITAL_INPUT_PULLUP)
    digital_gpio_init.gpio_pull = GPIO_PULL_UP;
#elif defined(DIGITAL_INPUT_PULLDOWN)
    digital_gpio_init.gpio_pull = GPIO_PULL_DOWN;
#else
    digital_gpio_init.gpio_pull = GPIO_PULL_NONE;
#endif
    gpio_init(digital_input_ports[i], &digital_gpio_init);
  }
}

static bool analog_digital_input_pressed(uint32_t index) {
#if defined(DIGITAL_INPUT_ACTIVE_HIGH)
  return gpio_input_data_bit_read(digital_input_ports[index],
                                  digital_input_pins[index]) != RESET;
#else
  return gpio_input_data_bit_read(digital_input_ports[index],
                                  digital_input_pins[index]) == RESET;
#endif
}

static bool analog_read_digital_input(uint8_t key, uint16_t *value) {
  const uint16_t physical_key = (uint16_t)key + 1u;

  for (uint32_t i = 0; i < DIGITAL_NUM_INPUTS; i++) {
    if (digital_input_vector[i] != physical_key) {
      continue;
    }

    *value = analog_digital_input_pressed(i) ? ADC_MAX_VALUE : 0u;
    return true;
  }

  return false;
}
#endif

static adc_base_config_type adc_base_struct;
static dma_init_type dma_init_struct;
static gpio_init_type gpio_init_struct;

// Set to true when `adc_values` is filled for the first time
static volatile bool adc_initialized = false;
#if !defined(MOCHIKO_R22) && ADC_NUM_MUX_INPUTS > 0
static uint8_t current_mux_channel = 0u;
#endif
#if ANALOG_PHASE2_FAULT_HANDLING
static volatile bool analog_fault_pending = false;
static volatile uint32_t analog_dma_error_count = 0u;
static uint32_t analog_hw_fallback_count = 0u;
static uint32_t analog_adc_start_path = 0u;
static uint32_t analog_recovery_retries = 0u;
static uint32_t analog_last_generation = 0u;
static uint32_t analog_last_generation_ms = 0u;
static bool analog_generation_seen = false;
#endif
#if HMK_ADC_HW_TRIGGER
static volatile bool analog_hw_active = false;
static uint32_t analog_hw_timer_hz = 0u;
// This record survives both fallback reinitialization and diagnostic resets.
static hmk_adc_failure_t hw_failure = {.version = 1u};
static hmk_adc_failure_stage_t hw_stage;
static uint32_t hw_first_start;
static volatile uint32_t hw_first_end;
static volatile bool hw_first_done;

const hmk_adc_failure_t *analog_get_hw_failure(void) { return &hw_failure; }
#endif
#if defined(MOCHIKO_R22)
#define ANALOG_M22_INIT_MUX_GPIO ((uint8_t)(1u << 0))
#define ANALOG_M22_INIT_DMA ((uint8_t)(1u << 1))
#define ANALOG_M22_INIT_TMR ((uint8_t)(1u << 2))
#define ANALOG_M22_INIT_IRQS ((uint8_t)(1u << 3))
#define ANALOG_M22_INIT_ADC ((uint8_t)(1u << 4))
#define ANALOG_M22_INIT_DMA_CHANNEL ((uint8_t)(1u << 5))
#define ANALOG_M22_INIT_CONVERSION ((uint8_t)(1u << 6))

static bool analog_initialized = false;
static uint8_t analog_m22_init_progress = 0u;
#if ADC_NUM_MUX_INPUTS > 0
static uint8_t current_mux_channel = 0u;
#endif
volatile m22_diagnostics analog_m22_diagnostics;
#endif
// Buffer for DMA transfer
__attribute__((aligned(8))) static volatile uint16_t
    adc_buffer[ADC_NUM_MUX_INPUTS + ADC_NUM_RAW_INPUTS];
#if HMK_ADC_MUX_TIMER_DMA
// C1: 2 frames x 8 steps x 7 ranks, half/full completion per frame.
// Static SRAM, 4-byte aligned; never on the ISR stack.
__attribute__((aligned(4))) static volatile uint16_t
    analog_mux_frames[2][MUX_DMA_STEPS][MUX_DMA_LANES];
// Completed-half staging lives in mux_dma_state (unit B transaction).
static uint32_t analog_mux_scr_ring[MUX_DMA_STEPS];
static volatile bool analog_mux_active = false;
static bool analog_mux_stopped;
static bool analog_mux_recovery_tried = false;
static bool analog_mux_force_step_route = false;
static uint32_t analog_mux_period_n = 0u;
static uint32_t analog_mux_compare_k = 0u;
static dma_init_type analog_mux_dma_struct;
static tmr_output_config_type analog_mux_output_struct;
#endif
#if HMK_MUX_DMA_ENABLED
// Phase 3-C1.1 observation state.  Written on start/reconfiguration and
// on each validated frame; read only when the first fault is captured.
// This adds a few stores to the normal ISR path and no register reads
// beyond the DMA2 flag reads noted in analog_mux_dma_isr().
static uint32_t analog_mux_start_serial = 0u;
static uint32_t analog_mux_delay_reconfig_count = 0u;
static uint32_t analog_mux_initial_ht_held_count = 0u;
static bool analog_prev_good_valid = false;
static uint32_t analog_prev_good_entry_cycle = 0u;
static uint32_t analog_prev_good_isr_cycles = 0u;
static uint32_t analog_prev_good_flags = 0u;
static uint32_t analog_prev_good_adc_remaining = 0u;
static uint32_t analog_prev_good_gpio_remaining = 0u;
static uint32_t analog_prev_good_odt = 0u;
static uint32_t analog_prev_good_timer_count = 0u;
static uint32_t analog_prev_good_published = 0u;
// C1.2 unit A extension context for the previous good frame.
static uint32_t analog_prev_good_t0_cycle = 0u;
static uint32_t analog_prev_good_adc_after = 0u;
static uint32_t analog_prev_good_gpio_after = 0u;
static uint32_t analog_prev_good_cnt_after = 0u;
static uint32_t analog_prev_good_start_serial = 0u;
static bool analog_mux_initial_ht_held = false;
// Reconfiguration context: what started the current run, with the
// requested delay and the N/K in effect before it.
static uint32_t analog_mux_next_start_source =
    MUX_DMA_RECONFIG_SOURCE_INITIAL;
static uint32_t analog_mux_next_start_requested_us = 0u;
static uint32_t analog_mux_last_start_source =
    MUX_DMA_RECONFIG_SOURCE_UNKNOWN;
static uint32_t analog_mux_last_reconfig_requested_us = 0u;
static uint32_t analog_mux_reconfig_old_n = 0u;
static uint32_t analog_mux_reconfig_old_k = 0u;
#if HMK_ADC_MUX_TIMER_DMA
// Unit B phase context: precomputed config plus the previous
// published frame's selected observation (continuity / consecutive
// one-step checks).  Reset on every new start_serial.
static mux_dma_phase_config_t analog_mux_phase_config;
static bool analog_prev_phase_valid = false;
static bool analog_prev_phase_published_normal = false;
static bool analog_prev_phase_was_one_step = false;
static bool analog_prev_phase_half = false;
static bool analog_prev_phase_position_valid = false;
static bool analog_prev_phase_time_valid = false;
static int32_t analog_prev_phase_position = 0;
static uint32_t analog_prev_phase_start_serial = 0u;
static uint32_t analog_prev_phase_t0_cycle = 0u;
static uint32_t analog_prev_phase_t1_cycle = 0u;
static uint32_t analog_prev_phase_cnt_after = 0u;
static uint32_t analog_prev_phase_attempt_index = 0u;
static bool analog_mux_prev_entry_valid = false;
static uint32_t analog_mux_prev_entry_cycle = 0u;
#endif // HMK_ADC_MUX_TIMER_DMA (unit B phase context)
#endif
static analog_scan_diagnostics_t analog_scan_diagnostics;
static volatile uint16_t analog_mux_sample_delay_us = ADC_SAMPLE_DELAY_DEFAULT;
#if MATRIX_16K_TIMING_HISTOGRAM
static uint32_t analog_dma_isr_thin_counter;
static uint32_t analog_timer_isr_thin_counter;
#endif

#if ADC_NUM_MUX_INPUTS > 0
static volatile bool analog_mux_delay_reconfigure_pending = false;
#if HMK_MUX_DMA_ENABLED
// True only while a delay reconfiguration is being processed (the
// pending flag drops at processing start); cleared on every exit.
static volatile bool analog_mux_delay_reconfig_in_progress = false;
#endif
static uint32_t analog_mux_last_full_scan_cycle = 0u;
static bool analog_mux_last_full_scan_cycle_valid = false;
static uint32_t analog_mux_last_diag_refresh_count = UINT32_MAX;

static uint32_t analog_mux_cycles_to_us(uint32_t cycles) {
#if defined(F_CPU) && F_CPU > 0
  return (uint32_t)(((uint64_t)cycles * 1000000ull) / (uint64_t)F_CPU);
#else
  (void)cycles;
  return 0u;
#endif
}

static uint32_t analog_mux_cycles_to_hz(uint32_t cycles) {
#if defined(F_CPU) && F_CPU > 0
  if (cycles == 0u) {
    return 0u;
  }

  return (uint32_t)(((uint64_t)F_CPU + ((uint64_t)cycles / 2ull)) /
                    (uint64_t)cycles);
#else
  (void)cycles;
  return 0u;
#endif
}

static uint8_t analog_mux_step_count(void) {
  return (uint8_t)(1u << ADC_NUM_MUX_SELECT_PINS);
}

static uint16_t analog_mux_timer_period(uint16_t delay_us) {
  return (uint16_t)(((F_CPU / 1000000u) * (uint32_t)delay_us) - 1u);
}

static void analog_update_mux_scan_delay_in_diagnostics(void) {
  analog_scan_diagnostics.mux_sample_delay_us = analog_mux_sample_delay_us;
  analog_scan_diagnostics.mux_step_count = analog_mux_step_count();
}

static void analog_program_mux_delay_timer(void) {
  tmr_period_value_set(TMR6, analog_mux_timer_period(analog_mux_sample_delay_us));
  tmr_counter_value_set(TMR6, 0u);
}

static void analog_apply_pending_mux_delay(void) {
  if (!analog_mux_delay_reconfigure_pending) {
    return;
  }
#if HMK_MUX_DMA_ENABLED
  analog_mux_delay_reconfig_in_progress = true;
#endif
#if HMK_ADC_HW_TRIGGER
  if (analog_hw_active) {
    // TMR2 is stopped here (one-cycle mode, DMA ISR step boundary), so the
    // period can be replaced without a spurious overflow trigger.
    uint32_t period = 0u;
    if (hmk_adc_hw_trigger_period(analog_hw_timer_hz,
                                  analog_mux_sample_delay_us, 0u, &period)) {
      tmr_period_value_set(TMR2, period);
      tmr_counter_value_set(TMR2, 0u);
#if HMK_MUX_DMA_ENABLED
      mux_dma_state.audit.requested_delay_us = analog_mux_sample_delay_us;
      mux_dma_state.audit.tmr_period_n = period + 1u;
      mux_dma_state.audit.computed_wait_cycles = period + 1u;
#endif
    }
    analog_mux_delay_reconfigure_pending = false;
#if HMK_MUX_DMA_ENABLED
    analog_mux_delay_reconfig_in_progress = false;
#endif
    return;
  }
#endif
  analog_program_mux_delay_timer();
  analog_mux_delay_reconfigure_pending = false;
#if HMK_MUX_DMA_ENABLED
  analog_mux_delay_reconfig_in_progress = false;
#endif
}

static void analog_record_full_scan_cycle(uint32_t end_cycle) {
  if (!analog_mux_last_full_scan_cycle_valid) {
    analog_mux_last_full_scan_cycle = end_cycle;
    analog_mux_last_full_scan_cycle_valid = true;
    return;
  }

  const uint32_t elapsed_cycles = end_cycle - analog_mux_last_full_scan_cycle;
  analog_mux_last_full_scan_cycle = end_cycle;

  analog_scan_diagnostics.scan_count++;
  analog_scan_diagnostics.last_scan_cycles = elapsed_cycles;
  if (elapsed_cycles > analog_scan_diagnostics.max_scan_cycles) {
    analog_scan_diagnostics.max_scan_cycles = elapsed_cycles;
  }
}

static void analog_refresh_scan_timing_diagnostics(void) {
  const uint32_t scan_count = analog_scan_diagnostics.scan_count;

  if (scan_count == analog_mux_last_diag_refresh_count)
    return;

  analog_mux_last_diag_refresh_count = scan_count;
  analog_scan_diagnostics.last_scan_us =
      analog_mux_cycles_to_us(analog_scan_diagnostics.last_scan_cycles);
  analog_scan_diagnostics.max_scan_us =
      analog_mux_cycles_to_us(analog_scan_diagnostics.max_scan_cycles);
  analog_scan_diagnostics.estimated_scan_hz =
      analog_mux_cycles_to_hz(analog_scan_diagnostics.last_scan_cycles);
}

static void analog_reset_mux_full_scan_timing(void) {
  analog_mux_last_full_scan_cycle = 0u;
  analog_mux_last_full_scan_cycle_valid = false;
  analog_mux_last_diag_refresh_count = UINT32_MAX;
}
#else
static void analog_update_mux_scan_delay_in_diagnostics(void) {
  analog_scan_diagnostics.mux_sample_delay_us = 0u;
  analog_scan_diagnostics.mux_step_count = 0u;
}
#endif

#if HMK_MUX_DMA_ENABLED
static mux_dma_fault_capture_t *analog_mux_fault_begin(
    uint32_t source, uint32_t stage,
                                        uint32_t reason, uint32_t detail,
                                        uint32_t fail_mask, bool entry_valid,
                                        uint32_t entry_cycle,
                                        uint32_t detect_cycle,
                                        bool count_secondary);
static void analog_mux_fault_capture_simple(uint32_t source, uint32_t stage,
                                            uint32_t reason, uint32_t detail,
                                            uint32_t fail_mask, bool read_hw,
                                            bool count_secondary);
// Phase 3-C clock audit.  The historical order (divider set, then
// adc_reset) is reproduced only to record both CCTRL values; the divider
// is re-applied and validated before the ADC is enabled, so no conversion
// ever runs on an unverified divider.  Returns false (startup refused)
// when ADCCLK would exceed 28 MHz or PCLK2, or is unknown.
static bool analog_mux_audit_clock(void) {
  mux_dma_audit_t *audit = &mux_dma_state.audit;
  crm_clocks_freq_type clocks;
  crm_clocks_freq_get(&clocks);
  audit->hclk_hz = clocks.ahb_freq;
  audit->pclk1_hz = clocks.apb1_freq;
  audit->pclk2_hz = clocks.apb2_freq;
  audit->tmr2_hz = hmk_adc_timer_clock_hz(clocks.ahb_freq, clocks.apb1_freq);
  audit->requested_delay_us = analog_mux_sample_delay_us;
  audit->seq_len = ADC_NUM_MUX_INPUTS + ADC_NUM_RAW_INPUTS;
  audit->sample_time_code = (uint32_t)ADC_NUM_SAMPLE_CYCLES;
  audit->clock_valid = false;
  audit->clock_rejected = false;

  adc_clock_div_set(ADC_DIV_8);
  audit->cctrl_after_div_set = ADCCOM->cctrl;
  adc_reset(ADC1);
  audit->cctrl_after_reset = ADCCOM->cctrl;
  // Final order: clock enable -> ADC reset -> divider set -> readback.
  adc_clock_div_set(ADC_DIV_8);
  audit->cctrl_after_reapply = ADCCOM->cctrl;
  audit->adc_div_field = ADCCOM->cctrl_bit.adcdiv;
  uint32_t adc_hz = 0u;
  if (audit->adc_div_field != (uint32_t)ADC_DIV_8 ||
      !mux_dma_adc_clock_validate(audit->hclk_hz, audit->pclk2_hz,
                                  audit->adc_div_field, &adc_hz)) {
    audit->adc_hz = adc_hz;
    audit->clock_rejected = true;
    analog_mux_fault_capture_simple(
        MUX_DMA_FAULT_SOURCE_STARTUP, MUX_DMA_FAULT_STAGE_STARTUP_CLOCK,
        MUX_DMA_FAULT_CLOCK_REJECTED, MUX_DMA_DETAIL_CLOCK_REJECTED,
        MUX_DMA_FAIL_CLOCK, false, true);
    mux_dma_note_fault(MUX_DMA_FAULT_CLOCK_REJECTED);
    return false;
  }
  audit->adc_hz = adc_hz;
  audit->clock_valid = true;
  return true;
}

static void analog_mux_audit_capture_config(void) {
  mux_dma_audit_t *audit = &mux_dma_state.audit;
  audit->spt1_raw = ADC1->spt1;
  audit->spt2_raw = ADC1->spt2;
  audit->osq1_raw = ADC1->osq1;
  audit->osq2_raw = ADC1->osq2;
  audit->osq3_raw = ADC1->osq3;
}

#if HMK_ADC_MUX_TIMER_DMA
// Runtime pin check: C1 is wired for PC1/PC2/PC3 on one port only.
static bool analog_mux_pins_ok(void) {
  return analog_mux_scr_ready && analog_mux_scr_port == GPIOC &&
         mux_select_pins[0] == GPIO_PINS_1 &&
         mux_select_pins[1] == GPIO_PINS_2 &&
         mux_select_pins[2] == GPIO_PINS_3;
}
#endif
#endif // HMK_MUX_DMA_ENABLED

#if HMK_MUX_DMA_ENABLED
// Begin the first-fault capture with the common context.  Returns
// NULL when a record already exists; count_secondary distinguishes a
// new fault episode (counted) from a consequence of the recorded
// fault such as the fallback that follows it (not counted again).
// The caller fills observation groups into the capture and then
// either packs immediately (non-ISR) or defers packing to
// analog_task (ISR); VALID is published last by the packer.
static mux_dma_fault_capture_t *analog_mux_fault_begin(
    uint32_t source, uint32_t stage, uint32_t reason, uint32_t detail,
    uint32_t fail_mask, bool entry_valid, uint32_t entry_cycle,
    uint32_t detect_cycle, bool count_secondary) {
  if (!count_secondary &&
      mux_dma_fault_record_state() != MUX_DMA_FAULT_STATE_EMPTY) {
    return NULL;
  }
  mux_dma_fault_capture_t *capture = mux_dma_fault_capture_begin();
  if (capture == NULL) {
    return NULL;
  }
  capture->source = source;
  capture->stage = stage;
  capture->fault_reason = reason;
  capture->detail_reason = detail;
  capture->fail_mask = fail_mask;
  capture->uptime_ms = timer_read();
  if (entry_valid) {
    capture->valid_flags |= MUX_DMA_CAPTURE_VALID_ENTRY;
    capture->entry_cycle = entry_cycle;
  }
  capture->detect_cycle = detect_cycle;
  if (analog_prev_good_valid &&
      analog_prev_good_start_serial == analog_mux_start_serial) {
    capture->valid_flags |= MUX_DMA_CAPTURE_VALID_PREV_GOOD;
    capture->prev_good_entry_cycle = analog_prev_good_entry_cycle;
    capture->prev_good_isr_cycles = analog_prev_good_isr_cycles;
    capture->prev_good_flags = analog_prev_good_flags;
    capture->prev_good_adc_remaining = analog_prev_good_adc_remaining;
    capture->prev_good_gpio_remaining = analog_prev_good_gpio_remaining;
    capture->prev_good_odt = analog_prev_good_odt;
    capture->prev_good_timer_count = analog_prev_good_timer_count;
    capture->prev_good_published = analog_prev_good_published;
    capture->prev_good_t0_cycle = analog_prev_good_t0_cycle;
    capture->prev_good_adc_after = analog_prev_good_adc_after;
    capture->prev_good_gpio_after = analog_prev_good_gpio_after;
    capture->prev_good_cnt_after = analog_prev_good_cnt_after;
    capture->prev_good_start_serial = analog_prev_good_start_serial;
  }
  capture->adc_start_path = analog_adc_start_path;
  capture->start_serial = analog_mux_start_serial;
  capture->delay_reconfig_count = analog_mux_delay_reconfig_count;
  capture->initial_ht_held_count = analog_mux_initial_ht_held_count;
  capture->delay_reconfig_pending =
      analog_mux_delay_reconfigure_pending ? 1u : 0u;
  capture->delay_reconfig_in_progress =
      analog_mux_delay_reconfig_in_progress ? 1u : 0u;
  capture->fault_pending_at_detect = analog_fault_pending ? 1u : 0u;
  capture->adc_initialized = adc_initialized ? 1u : 0u;
#if HMK_ADC_MUX_TIMER_DMA
  capture->mux_active = analog_mux_active ? 1u : 0u;
  capture->valid_flags |= MUX_DMA_CAPTURE_VALID_FIRST_HT_PENDING;
  capture->first_ht_pending = adc_initialized ? 0u : 1u;
  capture->initial_ht_state =
      adc_initialized ? MUX_DMA_INITIAL_HT_INITIALIZED
                      : (analog_mux_initial_ht_held
                             ? MUX_DMA_INITIAL_HT_HELD_WAIT_TC
                             : MUX_DMA_INITIAL_HT_PENDING);
#else
  capture->mux_active = 0u;
  capture->initial_ht_state = adc_initialized
                                  ? MUX_DMA_INITIAL_HT_INITIALIZED
                                  : MUX_DMA_INITIAL_HT_PENDING;
#endif
  capture->full_scan_generation = analog_scan_get_full_scan_generation();
  capture->requested_delay_us = analog_mux_sample_delay_us;
  capture->cctrl = ADCCOM->cctrl;
  capture->reconfig_source = analog_mux_last_start_source;
  capture->reconfig_requested_delay_us =
      analog_mux_last_reconfig_requested_us;
  capture->reconfig_old_period_n = analog_mux_reconfig_old_n;
  capture->reconfig_old_compare_k = analog_mux_reconfig_old_k;
#if HMK_ADC_MUX_TIMER_DMA
  capture->reconfig_new_period_n = analog_mux_period_n;
  capture->reconfig_new_compare_k = analog_mux_compare_k;
#else
  capture->reconfig_new_period_n = mux_dma_state.audit.tmr_period_n;
  capture->reconfig_new_compare_k = mux_dma_state.audit.tmr_compare_k;
#endif
  if (mux_dma_published_since_restart_valid()) {
    // RESET-immune per-start_serial counter; the saved first-fault
    // value is a snapshot and never moves afterwards.
    capture->valid_flags |= MUX_DMA_CAPTURE_VALID_PUBLISHED_SINCE_RESTART;
    capture->published_since_restart = mux_dma_published_since_restart();
  }
  return capture;
}

// Capture a fault outside the DMA ISRs and pack it immediately.
// read_hw must only be true while the DMA/timer registers still hold
// the fault-time state (i.e. before analog_phase2_stop() or any flag
// clear); the values are stored raw.
static void analog_mux_fault_capture_simple(uint32_t source, uint32_t stage,
                                            uint32_t reason, uint32_t detail,
                                            uint32_t fail_mask, bool read_hw,
                                            bool count_secondary) {
  mux_dma_fault_capture_t *capture = analog_mux_fault_begin(
      source, stage, reason, detail, fail_mask, false, 0u,
      board_cycle_count(), count_secondary);
  if (capture == NULL) {
    return;
  }
  if (read_hw) {
    uint32_t dma1_flags = 0u;
    if (dma_interrupt_flag_get(DMA1_HDT1_FLAG) == SET) {
      dma1_flags |= MUX_DMA_FLAGBIT_HT;
    }
    if (dma_interrupt_flag_get(DMA1_FDT1_FLAG) == SET) {
      dma1_flags |= MUX_DMA_FLAGBIT_TC;
    }
    if (dma_interrupt_flag_get(DMA1_DTERR1_FLAG) == SET) {
      dma1_flags |= MUX_DMA_FLAGBIT_DTERR;
    }
    capture->valid_flags |= MUX_DMA_CAPTURE_VALID_DMA1_FLAGS |
                            MUX_DMA_CAPTURE_VALID_ADC_REMAINING |
                            MUX_DMA_CAPTURE_VALID_ADC_AT_DETECT;
    capture->dma1_flags = dma1_flags;
    const uint32_t adc_remaining = dma_data_number_get(DMA1_CHANNEL1);
    capture->adc_remaining = adc_remaining;
    capture->adc_remaining_at_detect = adc_remaining;
#if HMK_ADC_MUX_TIMER_DMA
    if (analog_mux_active) {
      uint32_t dma2_flags = 0u;
      if (dma_flag_get(DMA2_HDT1_FLAG) == SET) {
        dma2_flags |= MUX_DMA_FLAGBIT_HT;
      }
      if (dma_flag_get(DMA2_FDT1_FLAG) == SET) {
        dma2_flags |= MUX_DMA_FLAGBIT_TC;
      }
      if (dma_flag_get(DMA2_DTERR1_FLAG) == SET) {
        dma2_flags |= MUX_DMA_FLAGBIT_DTERR;
      }
      capture->valid_flags |= MUX_DMA_CAPTURE_VALID_DMA2_FLAGS |
                              MUX_DMA_CAPTURE_VALID_DMA2_AT_DETECT |
                              MUX_DMA_CAPTURE_VALID_ODT_CNT_AT_DETECT;
      capture->dma2_flags = dma2_flags;
      capture->dma2_remaining_at_detect =
          dma_data_number_get(DMA2_CHANNEL1);
      capture->odt_at_detect = (GPIOC->odt >> 1u) & 7u;
      capture->tmr_counter_at_detect = TMR2->cval;
    }
#endif
  }
  mux_dma_fault_capture_pack();
}
#endif // HMK_MUX_DMA_ENABLED (fault capture helpers)

#if defined(MOCHIKO_R22)
static void analog_m22_record_adc(enum m22_fault_stage stage,
                                  uint8_t result) {
  m22_diagnostics diagnostics = analog_m22_diagnostics;
  m22_diag_record_adc(&diagnostics, stage, result);
  analog_m22_diagnostics = diagnostics;
}

static enum m22_adc_init_result
analog_m22_wait_failed(enum m22_wait_result wait,
                       enum m22_fault_stage stage, uint8_t *fault_stage) {
  enum m22_adc_init_result result;

  switch (wait) {
  case M22_WAIT_USB_ABORT:
    result = M22_ADC_INIT_USB_ABORT;
    break;
  case M22_WAIT_TIMEOUT:
    result = M22_ADC_INIT_TIMEOUT;
    break;
  case M22_WAIT_ERROR:
    result = M22_ADC_INIT_DMA_ERROR;
    break;
  case M22_WAIT_PENDING:
  case M22_WAIT_DONE:
  default:
    result = M22_ADC_INIT_OK;
    break;
  }

  if (result != M22_ADC_INIT_OK) {
    analog_scan_stop();
    if (wait == M22_WAIT_USB_ABORT) {
      m22_diagnostics diagnostics = analog_m22_diagnostics;
      diagnostics.last_stage = (uint8_t)stage;
      diagnostics.last_result = (uint8_t)wait;
      analog_m22_diagnostics = diagnostics;
    } else {
      analog_m22_record_adc(stage, (uint8_t)wait);
    }
    if (fault_stage != NULL) {
      *fault_stage = (uint8_t)stage;
    }
  }

  return result;
}

void analog_scan_stop(void) {
  const uint8_t progress = analog_m22_init_progress;

  if (progress == 0u && !analog_initialized) {
    return;
  }

  if ((progress & ANALOG_M22_INIT_IRQS) != 0u) {
    NVIC_DisableIRQ(ADC1_IRQn);
    NVIC_DisableIRQ(DMA1_Channel1_IRQn);
#if ADC_NUM_MUX_INPUTS > 0
    NVIC_DisableIRQ(TMR6_GLOBAL_IRQn);
#endif
    NVIC_ClearPendingIRQ(ADC1_IRQn);
    NVIC_ClearPendingIRQ(DMA1_Channel1_IRQn);
#if ADC_NUM_MUX_INPUTS > 0
    NVIC_ClearPendingIRQ(TMR6_GLOBAL_IRQn);
#endif
  }

#if ADC_NUM_MUX_INPUTS > 0
  if ((progress & ANALOG_M22_INIT_TMR) != 0u) {
    tmr_counter_enable(TMR6, FALSE);
    tmr_interrupt_enable(TMR6, TMR_OVF_INT, FALSE);
    tmr_flag_clear(TMR6, TMR_OVF_FLAG);
  }
#endif

  if ((progress & (ANALOG_M22_INIT_DMA | ANALOG_M22_INIT_DMA_CHANNEL)) !=
      0u) {
    if ((progress & ANALOG_M22_INIT_DMA_CHANNEL) != 0u) {
      dma_channel_enable(DMA1_CHANNEL1, FALSE);
    }
    dma_interrupt_enable(DMA1_CHANNEL1, DMA_FDT_INT, FALSE);
    dma_flag_clear(DMA1_FDT1_FLAG);
    dma_flag_clear(DMA1_GL1_FLAG);
    dma_flag_clear(DMA1_DTERR1_FLAG);
  }

  if ((progress & ANALOG_M22_INIT_ADC) != 0u) {
    adc_enable(ADC1, FALSE);
  }

#if ADC_NUM_MUX_INPUTS > 0
  if ((progress & ANALOG_M22_INIT_MUX_GPIO) != 0u) {
    for (uint32_t i = 0; i < ADC_NUM_MUX_SELECT_PINS; ++i) {
      gpio_bits_write(mux_select_ports[i], mux_select_pins[i], FALSE);
    }
  }
  current_mux_channel = 0u;
#endif

  adc_initialized = false;
  analog_initialized = false;
  analog_scan_reset();
  analog_m22_init_progress = 0u;
}
#endif

#if defined(MOCHIKO_R22)
static enum m22_adc_init_result
analog_init_common(bool (*allowed)(void), void (*pump)(void),
                   uint8_t *fault_stage) {
#else
static bool analog_init_common(bool use_hw) {
#if !HMK_ADC_HW_TRIGGER
  (void)use_hw;
#endif
#if HMK_ADC_MUX_TIMER_DMA
  const bool mux_route = use_hw && !analog_mux_force_step_route;
#else
  const bool mux_route = false;
  (void)mux_route;
#endif
  adc_initialized = false;
#if ADC_NUM_MUX_INPUTS > 0
  current_mux_channel = 0u;
#endif
#if HMK_MUX_DMA_ENABLED
  // New start_serial: the previous run's good frame must not leak
  // into this run's entry delta (null until the first good frame of
  // this run).  The first-fault record is deliberately not cleared.
  analog_mux_start_serial++;
  analog_prev_good_valid = false;
#if HMK_ADC_MUX_TIMER_DMA
  analog_prev_phase_valid = false;
  analog_mux_prev_entry_valid = false;
#endif
  mux_dma_note_restart();
  mux_dma_discard_staged();
  analog_mux_initial_ht_held = false;
  analog_mux_last_start_source = analog_mux_next_start_source;
  analog_mux_next_start_source = MUX_DMA_RECONFIG_SOURCE_UNKNOWN;
  analog_mux_last_reconfig_requested_us =
      analog_mux_next_start_requested_us != 0u
          ? analog_mux_next_start_requested_us
          : analog_mux_sample_delay_us;
  analog_mux_next_start_requested_us = 0u;
#if HMK_ADC_MUX_TIMER_DMA
  analog_mux_reconfig_old_n = analog_mux_period_n;
  analog_mux_reconfig_old_k = analog_mux_compare_k;
#else
  analog_mux_reconfig_old_n = mux_dma_state.audit.tmr_period_n;
  analog_mux_reconfig_old_k = mux_dma_state.audit.tmr_compare_k;
#endif
#endif
#endif
#if defined(MOCHIKO_R22)
  const bool use_m22_wait = allowed != NULL && pump != NULL;

  analog_initialized = false;
  adc_initialized = false;
#if ADC_NUM_MUX_INPUTS > 0
  current_mux_channel = 0u;
#endif
#endif
  // Enable peripheral clocks
  crm_periph_clock_enable(CRM_ADC1_PERIPH_CLOCK, TRUE);
  crm_periph_clock_enable(CRM_DMA1_PERIPH_CLOCK, TRUE);
#if HMK_ADC_MUX_TIMER_DMA
  if (mux_route) {
    crm_periph_clock_enable(CRM_DMA2_PERIPH_CLOCK, TRUE);
  }
#endif
  crm_periph_clock_enable(CRM_GPIOA_PERIPH_CLOCK, TRUE);
  crm_periph_clock_enable(CRM_GPIOB_PERIPH_CLOCK, TRUE);
  crm_periph_clock_enable(CRM_GPIOC_PERIPH_CLOCK, TRUE);
#if ADC_NUM_MUX_INPUTS > 0
  crm_periph_clock_enable(CRM_TMR6_PERIPH_CLOCK, TRUE);
#if HMK_ADC_HW_TRIGGER
  if (use_hw) {
    crm_periph_clock_enable(CRM_TMR2_PERIPH_CLOCK, TRUE);
  }
#endif
#endif

#if DIGITAL_NUM_INPUTS > 0
  analog_init_digital_inputs();
#endif
  analog_scan_reset();
  memset(&analog_scan_diagnostics, 0, sizeof(analog_scan_diagnostics));
#if MATRIX_16K_TIMING_HISTOGRAM
  analog_dma_isr_thin_counter = 0u;
  analog_timer_isr_thin_counter = 0u;
#endif
#if HMK_ADC_MUX_TIMER_DMA
  if (!mux_route) {
    analog_mux_sample_delay_us = ADC_SAMPLE_DELAY_DEFAULT;
  }
#else
  analog_mux_sample_delay_us = ADC_SAMPLE_DELAY_DEFAULT;
#endif
  analog_update_mux_scan_delay_in_diagnostics();
#if ADC_NUM_MUX_INPUTS > 0
  analog_mux_delay_reconfigure_pending = false;
  analog_reset_mux_full_scan_timing();
#endif

  // Initialize the ADC peripheral
#if HMK_MUX_DMA_ENABLED
  if (!analog_mux_audit_clock()) {
    // Over-spec or unknown ADCCLK: refuse to start.  No conversion has
    // run on the unverified divider.
    return false;
  }
#else
  adc_clock_div_set(ADC_DIV_8);
  adc_reset(ADC1);
#endif
  adc_base_default_para_init(&adc_base_struct);
  adc_base_struct.sequence_mode = TRUE;
  adc_base_struct.repeat_mode = FALSE;
  adc_base_struct.data_align = ADC_RIGHT_ALIGNMENT;
  adc_base_struct.ordinary_channel_length =
      ADC_NUM_MUX_INPUTS + ADC_NUM_RAW_INPUTS;
  adc_base_config(ADC1, &adc_base_struct);

#if ADC_NUM_MUX_INPUTS > 0
  // Initialize the multiplexer input channels
  for (uint32_t i = 0; i < ADC_NUM_MUX_INPUTS; i++) {
    adc_ordinary_channel_set(ADC1,
                             (adc_channel_select_type)mux_input_channels[i],
                             i + 1, ADC_NUM_SAMPLE_CYCLES);

    gpio_default_para_init(&gpio_init_struct);
    gpio_init_struct.gpio_mode = GPIO_MODE_ANALOG;
    gpio_init_struct.gpio_pins = channel_pins[mux_input_channels[i]];
    gpio_init(channel_ports[mux_input_channels[i]], &gpio_init_struct);
  }

  // Initialize multiplexer select pins
  for (uint32_t i = 0; i < ADC_NUM_MUX_SELECT_PINS; i++) {
    gpio_default_para_init(&gpio_init_struct);
    gpio_init_struct.gpio_pins = mux_select_pins[i];
    gpio_init_struct.gpio_mode = GPIO_MODE_OUTPUT;
    gpio_init_struct.gpio_pull = GPIO_PULL_NONE;
    gpio_init_struct.gpio_drive_strength = GPIO_DRIVE_STRENGTH_STRONGER;
#if defined(MOCHIKO_R22)
    gpio_bits_write(mux_select_ports[i], mux_select_pins[i], FALSE);
    gpio_init(mux_select_ports[i], &gpio_init_struct);
    gpio_bits_write(mux_select_ports[i], mux_select_pins[i], FALSE);
#else
    gpio_init(mux_select_ports[i], &gpio_init_struct);
#if ANALOG_PHASE2_FAULT_HANDLING
    // Both startup paths and retries start with current_mux_channel == 0.
    gpio_bits_write(mux_select_ports[i], mux_select_pins[i], FALSE);
#else
    gpio_bits_write(mux_select_ports[i], mux_select_pins[i], TRUE);
#endif
#endif
  }
#if ANALOG_MUX_GPIO_SCR
  analog_mux_scr_init();
#endif
#if defined(MOCHIKO_R22)
  analog_m22_init_progress |= ANALOG_M22_INIT_MUX_GPIO;
#endif
#endif

#if ADC_NUM_RAW_INPUTS > 0
  // Initialize the raw input channels
  for (uint32_t i = 0; i < ADC_NUM_RAW_INPUTS; i++) {
    adc_ordinary_channel_set(ADC1,
                             (adc_channel_select_type)raw_input_channels[i],
                             ADC_NUM_MUX_INPUTS + i + 1, ADC_NUM_SAMPLE_CYCLES);

    gpio_default_para_init(&gpio_init_struct);
    gpio_init_struct.gpio_pins = channel_pins[raw_input_channels[i]];
    gpio_init_struct.gpio_mode = GPIO_MODE_ANALOG;
    gpio_init_struct.gpio_pull = GPIO_PULL_NONE;
    gpio_init(channel_ports[raw_input_channels[i]], &gpio_init_struct);
  }
#endif

#if HMK_MUX_DMA_ENABLED
  analog_mux_audit_capture_config();
#endif

  // Configure the ADC trigger source. The HW path keeps the external
  // trigger disabled until TMR2 is fully configured (tmr_base_init raises a
  // software overflow that must not reach the ADC).
#if HMK_ADC_HW_TRIGGER
  if (use_hw) {
    adc_ordinary_conversion_trigger_set(ADC1, ADC12_ORDINARY_TRIG_SOFTWARE,
                                        FALSE);
  } else
#endif
  {
    adc_ordinary_conversion_trigger_set(ADC1, ADC12_ORDINARY_TRIG_SOFTWARE,
                                        TRUE);
  }

  // Initialize the DMA peripheral
  dma_reset(DMA1_CHANNEL1);
  dma_default_para_init(&dma_init_struct);
#if HMK_ADC_MUX_TIMER_DMA
  dma_init_struct.buffer_size =
      mux_route ? MUX_DMA_FRAME_HALFWORDS
                : (ADC_NUM_MUX_INPUTS + ADC_NUM_RAW_INPUTS);
  dma_init_struct.memory_base_addr =
      mux_route ? (uint32_t)analog_mux_frames : (uint32_t)adc_buffer;
#else
  dma_init_struct.buffer_size = ADC_NUM_MUX_INPUTS + ADC_NUM_RAW_INPUTS;
  dma_init_struct.memory_base_addr = (uint32_t)adc_buffer;
#endif
  dma_init_struct.direction = DMA_DIR_PERIPHERAL_TO_MEMORY;
  dma_init_struct.memory_data_width = DMA_MEMORY_DATA_WIDTH_HALFWORD;
  dma_init_struct.memory_inc_enable = TRUE;
  dma_init_struct.peripheral_base_addr = (uint32_t)&ADC1->odt;
  dma_init_struct.peripheral_data_width = DMA_PERIPHERAL_DATA_WIDTH_HALFWORD;
  dma_init_struct.peripheral_inc_enable = FALSE;
  dma_init_struct.priority = DMA_PRIORITY_HIGH;
  dma_init_struct.loop_mode_enable = TRUE;
  dma_init(DMA1_CHANNEL1, &dma_init_struct);

  // Configure the DMA multiplexer to use ADC1
  dmamux_enable(DMA1, TRUE);
  dmamux_init(DMA1MUX_CHANNEL1, DMAMUX_DMAREQ_ID_ADC1);
  // Enable DMA transfer complete interrupt
  dma_interrupt_enable(DMA1_CHANNEL1, DMA_FDT_INT, TRUE);
#if HMK_ADC_MUX_TIMER_DMA
  if (mux_route) {
    dma_interrupt_enable(DMA1_CHANNEL1, DMA_HDT_INT, TRUE);
  }
#endif
#if ANALOG_PHASE2_FAULT_HANDLING
  dma_interrupt_enable(DMA1_CHANNEL1, DMA_DTERR_INT, TRUE);
#endif

  // Enable ADC DMA mode
  adc_dma_mode_enable(ADC1, TRUE);
#if defined(MOCHIKO_R22)
  analog_m22_init_progress |= ANALOG_M22_INIT_DMA;
#endif

#if ADC_NUM_MUX_INPUTS > 0
#if HMK_ADC_HW_TRIGGER
  if (use_hw) {
    hw_stage = HMK_ADC_PERIOD_INVALID;
    hw_first_done = false;
    crm_clocks_freq_type clocks;
    crm_clocks_freq_get(&clocks);
    analog_hw_timer_hz =
        hmk_adc_timer_clock_hz(clocks.ahb_freq, clocks.apb1_freq);
#if HMK_ADC_MUX_TIMER_DMA
    if (mux_route) {
      // C1: continuous TMR2.  Overflow requests DMA2 CH1 (GPIO SCR ring),
      // CH1 compare drives TRGOUT into the ADC.  No TMR2 IRQ, no external
      // pin AF change.  Initial safe-side timing: N=1944/K=540 at 216 MHz.
      if (!analog_mux_pins_ok()) {
        analog_mux_fault_capture_simple(
            MUX_DMA_FAULT_SOURCE_STARTUP, MUX_DMA_FAULT_STAGE_STARTUP_PIN,
            MUX_DMA_FAULT_PIN_CONFIG, MUX_DMA_DETAIL_PIN_CONFIG,
            MUX_DMA_FAIL_PIN_CONFIG, false, true);
        mux_dma_note_fault(MUX_DMA_FAULT_PIN_CONFIG);
        return false;
      }
      uint32_t period_n = 0u;
      uint32_t compare_k = 0u;
      if (!mux_dma_timing(analog_hw_timer_hz, analog_mux_sample_delay_us,
                          mux_dma_state.audit.adc_hz,
                          (uint32_t)ADC_NUM_SAMPLE_CYCLES, &period_n,
                          &compare_k)) {
        mux_dma_fault_capture_t *fault_capture = analog_mux_fault_begin(
            MUX_DMA_FAULT_SOURCE_STARTUP, MUX_DMA_FAULT_STAGE_STARTUP_TIMING,
            MUX_DMA_FAULT_STARTUP, MUX_DMA_DETAIL_STARTUP,
            MUX_DMA_FAIL_STARTUP, false, 0u, board_cycle_count(), true);
        if (fault_capture != NULL) {
          fault_capture->valid_flags |= MUX_DMA_CAPTURE_VALID_PERIOD;
          fault_capture->period_n = 0u;
          fault_capture->compare_k = 0u;
          mux_dma_fault_capture_pack();
        }
        mux_dma_note_fault(MUX_DMA_FAULT_STARTUP);
        return false;
      }
      analog_mux_period_n = period_n;
      analog_mux_compare_k = compare_k;
      // Precompute the phase-judgement cycle bounds here, outside
      // the ISR (HCLK/TMR2 conversion included).
      (void)mux_dma_phase_config_init(
          &analog_mux_phase_config, period_n, compare_k,
          mux_dma_state.audit.adc_hz, mux_dma_state.audit.hclk_hz,
          analog_hw_timer_hz, mux_dma_state.audit.sample_time_code,
          MUX_DMA_LANES, MUX_DMA_STEPS);
      mux_dma_state.audit.tmr_period_n = period_n;
      mux_dma_state.audit.tmr_compare_k = compare_k;
      mux_dma_state.audit.computed_wait_cycles = compare_k;
      uint8_t ring_order[MUX_DMA_STEPS];
      mux_dma_ring_order(ring_order);
      for (uint32_t i = 0u; i < MUX_DMA_STEPS; i++) {
        analog_mux_scr_ring[i] = analog_mux_scr_masks[ring_order[i]];
      }
      // CPU pre-sets step 0 while everything is stopped; the first compare
      // acquires step 0 and the first overflow advances to step 1.
      analog_mux_scr_port->scr = analog_mux_scr_masks[0];
      current_mux_channel = 0u;

      tmr_reset(TMR2);
      tmr_counter_enable(TMR2, FALSE);
      tmr_dma_request_enable(TMR2, TMR_OVERFLOW_DMA_REQUEST, FALSE);
      tmr_base_init(TMR2, period_n - 1u, 0u);
      tmr_cnt_dir_set(TMR2, TMR_COUNT_UP);
      tmr_one_cycle_mode_enable(TMR2, FALSE);
      tmr_output_default_para_init(&analog_mux_output_struct);
      analog_mux_output_struct.oc_mode = TMR_OUTPUT_CONTROL_PWM_MODE_A;
      analog_mux_output_struct.oc_output_state = FALSE;
      analog_mux_output_struct.occ_output_state = FALSE;
      tmr_output_channel_config(TMR2, TMR_SELECT_CHANNEL_1,
                                &analog_mux_output_struct);
      tmr_channel_value_set(TMR2, TMR_SELECT_CHANNEL_1, compare_k);
      tmr_output_channel_buffer_enable(TMR2, TMR_SELECT_CHANNEL_1, FALSE);
      tmr_primary_mode_select(TMR2, TMR_PRIMARY_SEL_COMPARE);
      tmr_interrupt_enable(TMR2, TMR_OVF_INT, FALSE);
      tmr_interrupt_enable(TMR2, TMR_C1_INT, FALSE);
      tmr_flag_clear(TMR2, TMR_OVF_FLAG);
      tmr_flag_clear(TMR2, TMR_C1_INT);
      tmr_counter_value_set(TMR2, 0u);

      // GPIO ring DMA: memory -> GPIOC SCR, 32-bit, circular.  Only the
      // transfer-error interrupt is enabled.
      dma_reset(DMA2_CHANNEL1);
      dma_default_para_init(&analog_mux_dma_struct);
      analog_mux_dma_struct.buffer_size = MUX_DMA_STEPS;
      analog_mux_dma_struct.direction = DMA_DIR_MEMORY_TO_PERIPHERAL;
      analog_mux_dma_struct.memory_base_addr = (uint32_t)analog_mux_scr_ring;
      analog_mux_dma_struct.memory_data_width = DMA_MEMORY_DATA_WIDTH_WORD;
      analog_mux_dma_struct.memory_inc_enable = TRUE;
      analog_mux_dma_struct.peripheral_base_addr =
          (uint32_t)&analog_mux_scr_port->scr;
      analog_mux_dma_struct.peripheral_data_width =
          DMA_PERIPHERAL_DATA_WIDTH_WORD;
      analog_mux_dma_struct.peripheral_inc_enable = FALSE;
      analog_mux_dma_struct.priority = DMA_PRIORITY_HIGH;
      analog_mux_dma_struct.loop_mode_enable = TRUE;
      dma_init(DMA2_CHANNEL1, &analog_mux_dma_struct);
      dmamux_enable(DMA2, TRUE);
      dmamux_init(DMA2MUX_CHANNEL1, DMAMUX_DMAREQ_ID_TMR2_OVERFLOW);
      dma_interrupt_enable(DMA2_CHANNEL1, DMA_FDT_INT, FALSE);
      dma_interrupt_enable(DMA2_CHANNEL1, DMA_HDT_INT, FALSE);
      dma_interrupt_enable(DMA2_CHANNEL1, DMA_DTERR_INT, TRUE);
      dma_flag_clear(DMA2_FDT1_FLAG);
      dma_flag_clear(DMA2_HDT1_FLAG);
      dma_flag_clear(DMA2_DTERR1_FLAG);
      dma_flag_clear(DMA2_GL1_FLAG);
      NVIC_ClearPendingIRQ(DMA2_Channel1_IRQn);
      NVIC_ClearPendingIRQ(DMA1_Channel1_IRQn);
      dma_flag_clear(DMA1_HDT1_FLAG);
      // Route TRGOUT only after the synthetic update was cleared; TMR2
      // stays stopped through ADC enable and calibration.
      adc_ordinary_conversion_trigger_set(
          ADC1, ADC12_ORDINARY_TRIG_TMR2TRGOUT, TRUE);
      hw_stage = HMK_ADC_CAL_PREP_TIMEOUT;
    } else
#endif
    {
    uint32_t period = 0u;
    if (!hmk_adc_hw_trigger_period(analog_hw_timer_hz,
                                   analog_mux_sample_delay_us, 0u, &period)) {
      return false;
    }
#if HMK_MUX_DMA_ENABLED
    mux_dma_state.audit.tmr_period_n = period + 1u;
    mux_dma_state.audit.tmr_compare_k = 0u;
    mux_dma_state.audit.computed_wait_cycles = period + 1u;
#endif
    // Order matters: tmr_base_init software-triggers overflow to reload
    // PR/DIV, so it runs before TRGOUT selection and with the ADC external
    // trigger still disabled. No TMR2 interrupt is used.
    tmr_reset(TMR2);
    tmr_counter_enable(TMR2, FALSE);
    tmr_base_init(TMR2, period, 0u);
    tmr_cnt_dir_set(TMR2, TMR_COUNT_UP);
    tmr_one_cycle_mode_enable(TMR2, TRUE);
    tmr_primary_mode_select(TMR2, TMR_PRIMARY_SEL_OVERFLOW);
    tmr_interrupt_enable(TMR2, TMR_OVF_INT, FALSE);
    tmr_flag_clear(TMR2, TMR_OVF_FLAG);
    tmr_counter_value_set(TMR2, 0u);
    // Route only after the synthetic update has been cleared. Keep TMR2
    // stopped through ADC enable and both calibration steps.
    adc_ordinary_conversion_trigger_set(
        ADC1, ADC12_ORDINARY_TRIG_TMR2TRGOUT, TRUE);
    hw_stage = HMK_ADC_CAL_PREP_TIMEOUT;
    }
  } else
#endif
  {
    // Initialize the timer peripheral
    tmr_base_init(TMR6, analog_mux_timer_period(analog_mux_sample_delay_us),
                  0);
    tmr_cnt_dir_set(TMR6, TMR_COUNT_UP);
#if ANALOG_PHASE2_FAULT_HANDLING
    // tmr_base_init generates an update. Do not trigger before calibration.
    tmr_flag_clear(TMR6, TMR_OVF_FLAG);
    NVIC_ClearPendingIRQ(TMR6_GLOBAL_IRQn);
#endif
    tmr_interrupt_enable(TMR6, TMR_OVF_INT, TRUE);
  }
#if defined(MOCHIKO_R22)
  analog_m22_init_progress |= ANALOG_M22_INIT_TMR;
#endif
#endif

  // Enable interrupts
  nvic_irq_enable(ADC1_IRQn, ANALOG_IRQ_PREEMPT_PRIORITY,
                  ANALOG_IRQ_SUBPRIORITY);
  nvic_irq_enable(DMA1_Channel1_IRQn, ANALOG_IRQ_PREEMPT_PRIORITY,
                  ANALOG_IRQ_SUBPRIORITY);
#if HMK_ADC_MUX_TIMER_DMA
  if (mux_route) {
    nvic_irq_enable(DMA2_Channel1_IRQn, ANALOG_IRQ_PREEMPT_PRIORITY,
                    ANALOG_IRQ_SUBPRIORITY);
  }
#endif
#if ADC_NUM_MUX_INPUTS > 0
#if HMK_ADC_HW_TRIGGER
  if (!use_hw)
#endif
  {
    nvic_irq_enable(TMR6_GLOBAL_IRQn, ANALOG_IRQ_PREEMPT_PRIORITY,
                    ANALOG_IRQ_SUBPRIORITY);
  }
#endif
#if defined(MOCHIKO_R22)
  analog_m22_init_progress |= ANALOG_M22_INIT_IRQS;
#endif

  // Enable the ADC peripheral
  adc_enable(ADC1, TRUE);
#if defined(MOCHIKO_R22)
  analog_m22_init_progress |= ANALOG_M22_INIT_ADC;
#endif

  // Calibrate the ADC
  adc_calibration_init(ADC1);
#if defined(MOCHIKO_R22)
  if (use_m22_wait) {
    const uint32_t start = timer_read();
    enum m22_wait_result wait;
    do {
      pump();
      wait = m22_wait_decide(adc_calibration_init_status_get(ADC1) != SET,
                             false, allowed(), timer_read(), start,
                             M22_ADC_CAL_PREP_TIMEOUT_MS);
    } while (wait == M22_WAIT_PENDING);
    if (wait != M22_WAIT_DONE) {
      return analog_m22_wait_failed(wait, M22_FAULT_ADC_CAL_PREP,
                                    fault_stage);
    }
  } else
#endif
  {
#if ANALOG_PHASE2_FAULT_HANDLING
    const uint32_t cal_start = timer_read();
#endif
    while (adc_calibration_init_status_get(ADC1) == SET) {
      usb_bootstrap_pump();
#if ANALOG_PHASE2_FAULT_HANDLING
      if (hmk_adc_wait_failed(timer_read(), cal_start, 20u, analog_fault_pending)) {
        return false;
      }
#endif
    }
  }

#if HMK_ADC_HW_TRIGGER
  if (use_hw)
    hw_stage = HMK_ADC_CAL_TIMEOUT;
#endif
  adc_calibration_start(ADC1);
#if defined(MOCHIKO_R22)
  if (use_m22_wait) {
    const uint32_t start = timer_read();
    enum m22_wait_result wait;
    do {
      pump();
      wait = m22_wait_decide(adc_calibration_status_get(ADC1) != SET, false,
                             allowed(), timer_read(), start,
                             M22_ADC_CAL_TIMEOUT_MS);
    } while (wait == M22_WAIT_PENDING);
    if (wait != M22_WAIT_DONE) {
      return analog_m22_wait_failed(wait, M22_FAULT_ADC_CAL, fault_stage);
    }
  } else
#endif
  {
#if ANALOG_PHASE2_FAULT_HANDLING
    const uint32_t cal_start = timer_read();
#endif
    while (adc_calibration_status_get(ADC1) == SET) {
      usb_bootstrap_pump();
#if ANALOG_PHASE2_FAULT_HANDLING
      if (hmk_adc_wait_failed(timer_read(), cal_start, 20u, analog_fault_pending)) {
        return false;
      }
#endif
    }
  }

#if HMK_MUX_DMA_ENABLED
  mux_dma_state.audit.cctrl_after_cal = ADCCOM->cctrl;
#endif
  // Enable DMA after ADC initialization
  dma_channel_enable(DMA1_CHANNEL1, TRUE);
#if defined(MOCHIKO_R22)
  analog_m22_init_progress |= ANALOG_M22_INIT_DMA_CHANNEL;
#endif
  // Start the ADC conversion
#if HMK_ADC_HW_TRIGGER
  if (use_hw) {
    hw_stage = HMK_ADC_FIRST_SCAN_TIMEOUT;
    tmr_counter_value_set(TMR2, 0u);
    hw_first_start = board_cycle_count();
#if HMK_ADC_MUX_TIMER_DMA
    if (mux_route) {
      // Publish state, arm both DMAs, start TMR2 last.
      mux_dma_state.expect_half = true;
      analog_mux_stopped = false;
#if HMK_MUX_DMA_USB_DIAG
      // Diag1 D01: arm the USB-history consumption for this
      // C1 run and, at the first start (initialisation
      // complete: USB/DMA/SysTick priorities are set), record
      // the effective NVIC/clock state.  Unexpected values are
      // recorded only, never reconfigured.  SysTick priority
      // comes from SCB SHP and its enable from SysTick CTRL
      // TICKINT, not from an external-IRQ enable read.
      {
        // F4: copy the just-determined C1 configuration
        // (audit values are final for this generation) before
        // DMA2/TMR2 start; no audit pointer is retained.
        const mux_diag1_config_t diag1_c1_config = {
            .hclk_hz = mux_dma_state.audit.hclk_hz,
            .pclk1_hz = mux_dma_state.audit.pclk1_hz,
            .pclk2_hz = mux_dma_state.audit.pclk2_hz,
            .tmr2_hz = mux_dma_state.audit.tmr2_hz,
            .adc_hz = mux_dma_state.audit.adc_hz,
            .period_n = mux_dma_state.audit.tmr_period_n,
            .compare_k = mux_dma_state.audit.tmr_compare_k,
            .requested_delay_us =
                mux_dma_state.audit.requested_delay_us,
            .clock_valid = mux_dma_state.audit.clock_valid,
        };
        mux_diag1_note_c1_start(board_cycle_count(), timer_read(), true,
                                analog_mux_start_serial,
                                mux_dma_state.reset_id,
                                &diag1_c1_config);
      }
      if (!mux_diag1_nvic_snapshot_taken()) {
        const mux_diag1_nvic_snapshot_t nvic_snapshot = {
            .prigroup = (SCB->AIRCR >> 8u) & 7u,
            .prio_otghs = NVIC_GetPriority(OTGHS_IRQn),
            .prio_wkup = NVIC_GetPriority(OTGHS_WKUP_IRQn),
            .prio_dma1_ch1 = NVIC_GetPriority(DMA1_Channel1_IRQn),
            .prio_dma2_ch1 = NVIC_GetPriority(DMA2_Channel1_IRQn),
            .prio_systick = (uint32_t)SCB->SHP[11] >> 4u,
            .enable_otghs =
                (NVIC->ISER[OTGHS_IRQn / 32u] &
                 (1u << (OTGHS_IRQn % 32u))) != 0u,
            .enable_wkup =
                (NVIC->ISER[OTGHS_WKUP_IRQn / 32u] &
                 (1u << (OTGHS_WKUP_IRQn % 32u))) != 0u,
            .enable_dma1_ch1 =
                (NVIC->ISER[DMA1_Channel1_IRQn / 32u] &
                 (1u << (DMA1_Channel1_IRQn % 32u))) != 0u,
            .enable_dma2_ch1 =
                (NVIC->ISER[DMA2_Channel1_IRQn / 32u] &
                 (1u << (DMA2_Channel1_IRQn % 32u))) != 0u,
            .systick_tickint =
                (SysTick->CTRL & SysTick_CTRL_TICKINT_Msk) != 0u,
            .systick_enable =
                (SysTick->CTRL & SysTick_CTRL_ENABLE_Msk) != 0u,
            .crm_ahben1 = CRM->ahben1,
            .crm_apb2en = CRM->apb2en,
            .cycle = board_cycle_count(),
            .ms = timer_read(),
            .ms_valid = true,
        };
        mux_diag1_note_nvic_snapshot(&nvic_snapshot);
      }
#endif
      analog_mux_active = true;
      dma_channel_enable(DMA2_CHANNEL1, TRUE);
      tmr_dma_request_enable(TMR2, TMR_OVERFLOW_DMA_REQUEST, TRUE);
    }
#endif
    tmr_counter_enable(TMR2, TRUE);
  } else
#endif
  {
    adc_ordinary_software_trigger_enable(ADC1, TRUE);
  }
#if defined(MOCHIKO_R22)
  analog_m22_init_progress |= ANALOG_M22_INIT_CONVERSION;

  // Wait for the ADC values to be initialized
  if (use_m22_wait) {
    const uint32_t start = timer_read();
    enum m22_wait_result wait;
    do {
      pump();
      wait = m22_wait_decide(
          adc_initialized, dma_flag_get(DMA1_DTERR1_FLAG) == SET, allowed(),
          timer_read(), start, M22_ADC_SCAN1_TIMEOUT_MS);
    } while (wait == M22_WAIT_PENDING);
    if (wait != M22_WAIT_DONE) {
      return analog_m22_wait_failed(wait, M22_FAULT_ADC_SCAN1,
                                    fault_stage);
    }
  } else
#endif
  {
#if ANALOG_PHASE2_FAULT_HANDLING
    const uint32_t scan_start = timer_read();
#endif
    while (!adc_initialized) {
      usb_bootstrap_pump();
#if ANALOG_PHASE2_FAULT_HANDLING
      // The DMA error ISR clears DTERR and latches analog_fault_pending.
      if (hmk_adc_wait_failed(timer_read(), scan_start, 100u,
                              analog_fault_pending ||
                                  dma_flag_get(DMA1_DTERR1_FLAG) == SET)) {
        return false;
      }
#endif
    }
  }

#if defined(MOCHIKO_R22)
  analog_initialized = true;
  return M22_ADC_INIT_OK;
#else
  return true;
#endif
}

#if ANALOG_PHASE2_FAULT_HANDLING && !defined(MOCHIKO_R22)
#if HMK_ADC_HW_TRIGGER
// Called from the main loop only, before either timer or DMA is reset.
// DMA is quiescent on a stall or error. Mask its IRQ to freeze the software
// cursor while reading the hardware state. Do not read ADC data registers.
static void analog_capture_hw_failure(void) {
  NVIC_DisableIRQ(DMA1_Channel1_IRQn);
  const uint32_t now = board_cycle_count();
  hw_failure.stage = hmk_adc_failure_reason(
      hw_stage, analog_fault_pending || dma_flag_get(DMA1_DTERR1_FLAG) == SET);
  hw_failure.timer_hz = analog_hw_timer_hz;
  hw_failure.delay_us = analog_mux_sample_delay_us;
  hw_failure.tmr_ctrl1 = TMR2->ctrl1;
  hw_failure.tmr_ctrl2 = TMR2->ctrl2;
  hw_failure.tmr_ists = TMR2->ists;
  hw_failure.tmr_counter = TMR2->cval;
  hw_failure.tmr_period = TMR2->pr;
  hw_failure.adc_ctrl2 = ADC1->ctrl2;
  hw_failure.adc_status = ADC1->sts;
  hw_failure.dma_remaining = DMA1_CHANNEL1->dtcnt;
  hw_failure.mux_channel = current_mux_channel;
  // One published generation per eight DMA completions, independent of
  // the resettable diagnostic counters. No extra per-step IRQ increment.
  hw_failure.dma_completed =
      analog_scan_get_full_scan_generation() * 8u + hw_failure.mux_channel;
  if (hw_stage == HMK_ADC_FIRST_SCAN_TIMEOUT ||
      hw_stage == HMK_ADC_RUNTIME_STALL) {
    const uint32_t end = hw_first_done ? hw_first_end : now;
    hw_failure.first_scan_elapsed_us =
        analog_mux_cycles_to_us(end - hw_first_start);
  }
}
#endif

// Stop acquisition without touching USB. Restart permission is dropped
// first so a pending DMA ISR cannot start another conversion.
static void analog_phase2_stop(void) {
  NVIC_DisableIRQ(DMA1_Channel1_IRQn);
  NVIC_DisableIRQ(TMR6_GLOBAL_IRQn);
#if HMK_ADC_MUX_TIMER_DMA
  NVIC_DisableIRQ(DMA2_Channel1_IRQn);
  analog_mux_active = false;
#if HMK_MUX_DMA_USB_DIAG
  // Diag1: C1 observation ends here (reason refined to
  // fallback/both-stopped when the recovery outcome is
  // known).  Ignored when C1 was not active.
  mux_diag1_note_c1_end(board_cycle_count(), timer_read(), true,
                        MUX_DIAG1_END_STOPPED);
#endif
#endif
#if HMK_ADC_HW_TRIGGER
  analog_hw_active = false;
#endif
  analog_fault_pending = false;
  adc_ordinary_conversion_trigger_set(ADC1, ADC12_ORDINARY_TRIG_SOFTWARE,
                                      FALSE);
#if HMK_ADC_HW_TRIGGER
  adc_ordinary_conversion_trigger_set(ADC1, ADC12_ORDINARY_TRIG_TMR2TRGOUT,
                                      FALSE);
  tmr_counter_enable(TMR2, FALSE);
#if HMK_ADC_MUX_TIMER_DMA
  tmr_dma_request_enable(TMR2, TMR_OVERFLOW_DMA_REQUEST, FALSE);
  // Bounded stop of the GPIO ring DMA after its request source is off.
  dma_channel_enable(DMA2_CHANNEL1, FALSE);
  for (uint32_t spin = 0u; spin < 1000u; spin++) {
    if (DMA2_CHANNEL1->ctrl_bit.chen == 0u) {
      break;
    }
  }
  dma_interrupt_enable(DMA2_CHANNEL1, DMA_DTERR_INT, FALSE);
  dma_flag_clear(DMA2_FDT1_FLAG);
  dma_flag_clear(DMA2_HDT1_FLAG);
  dma_flag_clear(DMA2_DTERR1_FLAG);
  dma_flag_clear(DMA2_GL1_FLAG);
  NVIC_ClearPendingIRQ(DMA2_Channel1_IRQn);
#endif
  tmr_flag_clear(TMR2, TMR_OVF_FLAG);
  tmr_flag_clear(TMR2, TMR_C1_INT);
#endif
#if ADC_NUM_MUX_INPUTS > 0
  tmr_counter_enable(TMR6, FALSE);
  tmr_interrupt_enable(TMR6, TMR_OVF_INT, FALSE);
  tmr_flag_clear(TMR6, TMR_OVF_FLAG);
  NVIC_ClearPendingIRQ(TMR6_GLOBAL_IRQn);
#endif
  dma_channel_enable(DMA1_CHANNEL1, FALSE);
  dma_interrupt_enable(DMA1_CHANNEL1, DMA_FDT_INT, FALSE);
  dma_interrupt_enable(DMA1_CHANNEL1, DMA_HDT_INT, FALSE);
  dma_flag_clear(DMA1_HDT1_FLAG);
  dma_interrupt_enable(DMA1_CHANNEL1, DMA_DTERR_INT, FALSE);
  dma_flag_clear(DMA1_FDT1_FLAG);
  dma_flag_clear(DMA1_DTERR1_FLAG);
  dma_flag_clear(DMA1_GL1_FLAG);
  NVIC_ClearPendingIRQ(DMA1_Channel1_IRQn);
  adc_enable(ADC1, FALSE);
  adc_initialized = false;
#if ADC_NUM_MUX_INPUTS > 0
  current_mux_channel = 0u;
#endif
  analog_generation_seen = false;
  analog_scan_reset();
}

// The caller has stopped any previous route. Never leave a partially
// initialized DMA/timer pair running after a failed TMR6 attempt.
static bool analog_phase2_start_legacy(void) {
  if (analog_init_common(false))
    return true;
  analog_phase2_stop();
  return false;
}
#if HMK_ADC_MUX_TIMER_DMA
// Both routes failed: release keys, centre the joystick axes, keep the
// diagnostic command alive.  No automatic retry loop.
bool analog_mux_input_stopped(void) { return analog_mux_stopped; }

static void analog_mux_publish_neutral(void) {
#if HMK_MUX_DMA_USB_DIAG
  mux_diag1_update_c1_end_reason(MUX_DIAG1_END_BOTH_STOPPED);
#endif
  analog_mux_stopped = true;
  analog_adc_start_path = 0u;
  static const uint16_t neutral[MUX_DMA_LANES] = {0u, 0u, 0u, 0u,
                                                  0u, 2048u, 2048u};
  analog_scan_reset();
  for (uint32_t step = 0u; step < MUX_DMA_STEPS; step++) {
    analog_scan_store_samples(neutral, (uint8_t)step);
  }
  analog_scan_record_full_scan_generation();
}
// One recovery attempt on the divider-verified C0 per-step route.
static bool analog_mux_recover_c0(uint16_t delay_us) {
  analog_mux_next_start_source = MUX_DMA_RECONFIG_SOURCE_C0_RECOVERY;
  analog_mux_next_start_requested_us = delay_us;
  analog_mux_force_step_route = true;
  const bool ok = hmk_adc_try_hw(&analog_hw_active, analog_init_common);
  analog_mux_force_step_route = false;
  if (!ok) {
    analog_mux_fault_capture_simple(
        MUX_DMA_FAULT_SOURCE_RECOVERY, MUX_DMA_FAULT_STAGE_RECOVERY_C0,
        MUX_DMA_FAULT_STARTUP, MUX_DMA_DETAIL_STARTUP, MUX_DMA_FAIL_STARTUP,
        true, true);
    analog_phase2_stop();
    analog_mux_publish_neutral();
    return false;
  }
  hw_stage = HMK_ADC_RUNTIME_STALL;
  analog_adc_start_path = 1u;
  analog_set_mux_sample_delay_us(delay_us);
  mux_dma_note_recovery();
#if HMK_MUX_DMA_USB_DIAG
  mux_diag1_update_c1_end_reason(MUX_DIAG1_END_FALLBACK_C0);
#endif
  return true;
}
#endif
#endif

void analog_init(void) {
#if defined(MOCHIKO_R22)
  if (analog_m22_init_progress != 0u || analog_initialized) {
    analog_scan_stop();
  }
  analog_m22_init_progress = 0u;
  (void)analog_init_common(NULL, NULL, NULL);
#elif HMK_ADC_MUX_TIMER_DMA
  mux_dma_init();
  if (hmk_adc_try_hw(&analog_hw_active, analog_init_common)) {
    hw_stage = HMK_ADC_RUNTIME_STALL;
    analog_adc_start_path = 3u; // C1 mux timer-DMA route
  } else {
    analog_mux_fault_capture_simple(
        MUX_DMA_FAULT_SOURCE_STARTUP, MUX_DMA_FAULT_STAGE_FIRST_SCAN,
        MUX_DMA_FAULT_STARTUP, MUX_DMA_DETAIL_STARTUP, MUX_DMA_FAIL_STARTUP,
        true, false);
    analog_capture_hw_failure();
    analog_phase2_stop();
    analog_hw_fallback_count++;
    mux_dma_note_fallback();
    analog_mux_recovery_tried = true;
    (void)analog_mux_recover_c0(analog_mux_sample_delay_us);
  }
#elif HMK_ADC_HW_TRIGGER
#if HMK_MUX_DMA_ENABLED
  mux_dma_init();
#endif
  if (hmk_adc_try_hw(&analog_hw_active, analog_init_common)) {
    hw_stage = HMK_ADC_RUNTIME_STALL;
    analog_adc_start_path = 1u;
  } else {
#if HMK_MUX_DMA_ENABLED
    analog_mux_fault_capture_simple(
        MUX_DMA_FAULT_SOURCE_STARTUP, MUX_DMA_FAULT_STAGE_FIRST_SCAN,
        MUX_DMA_FAULT_STARTUP, MUX_DMA_DETAIL_STARTUP, MUX_DMA_FAIL_STARTUP,
        true, false);
#endif
    analog_capture_hw_failure();
    analog_phase2_stop();
    analog_hw_fallback_count++;
#if HMK_MUX_DMA_ENABLED
    mux_dma_note_fallback();
#endif
    analog_adc_start_path = 2u;
    (void)analog_phase2_start_legacy();
  }
#elif HMK_ADC_DMA_FAST
  (void)analog_phase2_start_legacy();
#else
  (void)analog_init_common(false);
#endif
}

#if defined(MOCHIKO_R22)
enum m22_adc_init_result analog_init_m22(bool (*allowed)(void),
                                         void (*pump)(void),
                                         uint8_t *fault_stage) {
  if (analog_m22_init_progress != 0u || analog_initialized) {
    analog_scan_stop();
  }
  analog_m22_init_progress = 0u;
  return analog_init_common(allowed, pump, fault_stage);
}
#endif

void analog_task(void) {
#if HMK_MUX_DMA_ENABLED
  // Deferred first-fault packing (captured in a DMA ISR) runs here,
  // outside the ISR and before any stop/recovery/reconfiguration.
  if (mux_dma_fault_capture_pack_pending()) {
    mux_dma_fault_capture_pack();
  }
#endif
#if ANALOG_PHASE2_FAULT_HANDLING && !defined(MOCHIKO_R22)
#if HMK_ADC_MUX_TIMER_DMA
  if (analog_mux_stopped)
    return;
  // hmkconf MUX wait change: stop at a safe boundary and reconfigure both
  // DMAs and the phase; the period extends when the request does not fit.
  if (analog_mux_active && analog_mux_delay_reconfigure_pending &&
      !analog_fault_pending) {
    const uint16_t delay_us = analog_mux_sample_delay_us;
    analog_mux_delay_reconfigure_pending = false;
    analog_mux_delay_reconfig_in_progress = true;
    analog_mux_delay_reconfig_count++;
    analog_phase2_stop();
    analog_mux_sample_delay_us = delay_us;
    analog_mux_next_start_source = MUX_DMA_RECONFIG_SOURCE_DELAY;
    analog_mux_next_start_requested_us = delay_us;
    if (hmk_adc_try_hw(&analog_hw_active, analog_init_common)) {
      hw_stage = HMK_ADC_RUNTIME_STALL;
      analog_adc_start_path = 3u;
    } else {
      analog_mux_fault_capture_simple(
          MUX_DMA_FAULT_SOURCE_DELAY_RECONFIG, MUX_DMA_FAULT_STAGE_RECONFIG,
          MUX_DMA_FAULT_STARTUP, MUX_DMA_DETAIL_STARTUP,
          MUX_DMA_FAIL_STARTUP, true, false);
      analog_phase2_stop();
      analog_hw_fallback_count++;
      mux_dma_note_fallback();
      analog_mux_recovery_tried = true;
      (void)analog_mux_recover_c0(delay_us);
    }
    // Cleared on every exit of the reconfiguration (success, C0
    // recovery and both-stopped alike).
    analog_mux_delay_reconfig_in_progress = false;
    return;
  }
#endif
  if (!adc_initialized && !analog_fault_pending) {
    return;
  }
  const uint32_t generation = analog_scan_get_full_scan_generation();
  const uint32_t now = timer_read();
  if (!analog_generation_seen || generation != analog_last_generation) {
    analog_generation_seen = true;
    analog_last_generation = generation;
    analog_last_generation_ms = now;
    if (!analog_fault_pending) {
      return;
    }
  }
  const bool stalled = analog_generation_seen &&
                       (uint32_t)(now - analog_last_generation_ms) >= 50u;
  if (!analog_fault_pending && !stalled) {
    return;
  }
  if (stalled && !analog_fault_pending) {
    analog_dma_error_count++;
  }
  const uint16_t delay_us = analog_mux_sample_delay_us;
#if HMK_MUX_DMA_ENABLED
  if (stalled && !analog_fault_pending) {
    // First-fault capture before any register clear or C0 initialisation.
    mux_dma_fault_capture_t *capture = analog_mux_fault_begin(
        MUX_DMA_FAULT_SOURCE_ANALOG_TASK, MUX_DMA_FAULT_STAGE_TIMEOUT,
        MUX_DMA_FAULT_TIMEOUT, MUX_DMA_DETAIL_TIMEOUT_STALL,
        MUX_DMA_FAIL_TIMEOUT, false, 0u, board_cycle_count(), true);
    if (capture != NULL) {
      capture->valid_flags |= MUX_DMA_CAPTURE_VALID_TIMEOUT;
      capture->stall_threshold_ms = 50u;
      capture->generation_age_ms =
          (uint32_t)(now - analog_last_generation_ms);
#if HMK_ADC_MUX_TIMER_DMA
      capture->valid_flags |= MUX_DMA_CAPTURE_VALID_EXPECT;
      capture->expect_half = mux_dma_state.expect_half ? 1u : 0u;
      capture->expected_boundary = mux_dma_state.expect_half
                                       ? MUX_DMA_HALF_HALFWORDS
                                       : MUX_DMA_FRAME_HALFWORDS;
#endif
      uint32_t dma1_flags = 0u;
      if (dma_interrupt_flag_get(DMA1_HDT1_FLAG) == SET) {
        dma1_flags |= MUX_DMA_FLAGBIT_HT;
      }
      if (dma_interrupt_flag_get(DMA1_FDT1_FLAG) == SET) {
        dma1_flags |= MUX_DMA_FLAGBIT_TC;
      }
      if (dma_interrupt_flag_get(DMA1_DTERR1_FLAG) == SET) {
        dma1_flags |= MUX_DMA_FLAGBIT_DTERR;
      }
      capture->valid_flags |= MUX_DMA_CAPTURE_VALID_DMA1_FLAGS |
                              MUX_DMA_CAPTURE_VALID_ADC_REMAINING |
                              MUX_DMA_CAPTURE_VALID_ADC_AT_DETECT;
      capture->dma1_flags = dma1_flags;
      const uint32_t adc_remaining = dma_data_number_get(DMA1_CHANNEL1);
      capture->adc_remaining = adc_remaining;
      capture->adc_remaining_at_detect = adc_remaining;
#if HMK_ADC_MUX_TIMER_DMA
      if (analog_mux_active) {
        uint32_t dma2_flags = 0u;
        if (dma_flag_get(DMA2_HDT1_FLAG) == SET) {
          dma2_flags |= MUX_DMA_FLAGBIT_HT;
        }
        if (dma_flag_get(DMA2_FDT1_FLAG) == SET) {
          dma2_flags |= MUX_DMA_FLAGBIT_TC;
        }
        if (dma_flag_get(DMA2_DTERR1_FLAG) == SET) {
          dma2_flags |= MUX_DMA_FLAGBIT_DTERR;
        }
        capture->valid_flags |= MUX_DMA_CAPTURE_VALID_DMA2_FLAGS |
                                MUX_DMA_CAPTURE_VALID_DMA2_AT_DETECT |
                                MUX_DMA_CAPTURE_VALID_ODT_CNT_AT_DETECT;
        capture->dma2_flags = dma2_flags;
        capture->dma2_remaining_at_detect =
            dma_data_number_get(DMA2_CHANNEL1);
        capture->odt_at_detect = (GPIOC->odt >> 1u) & 7u;
        capture->tmr_counter_at_detect = TMR2->cval;
      }
#endif
      mux_dma_fault_capture_pack();
    }
  }
#endif
  const bool was_hw = analog_adc_start_path == 1u;
#if HMK_ADC_MUX_TIMER_DMA
  const bool was_mux = analog_adc_start_path == 3u;
  if (was_hw || was_mux)
    analog_capture_hw_failure();
#elif HMK_ADC_HW_TRIGGER
  if (was_hw)
    analog_capture_hw_failure();
#endif
  if (stalled && !analog_fault_pending) {
#if HMK_MUX_DMA_ENABLED
    mux_dma_note_fault(MUX_DMA_FAULT_TIMEOUT);
#endif
  }
  analog_phase2_stop();
#if HMK_ADC_MUX_TIMER_DMA
  if (was_mux) {
    // Publish stopped above; recover once on the C0 route.
    analog_hw_fallback_count++;
    mux_dma_note_fallback();
    if (!analog_mux_recovery_tried) {
      analog_mux_recovery_tried = true;
      (void)analog_mux_recover_c0(delay_us);
    } else {
      analog_mux_publish_neutral();
    }
  } else if (was_hw && analog_mux_recovery_tried) {
    // C0 recovery route also failed: release keys, centre joystick.
    analog_mux_fault_capture_simple(
        MUX_DMA_FAULT_SOURCE_RECOVERY, MUX_DMA_FAULT_STAGE_BOTH_STOPPED,
        MUX_DMA_FAULT_STARTUP, MUX_DMA_DETAIL_STARTUP, MUX_DMA_FAIL_STARTUP,
        false, true);
    analog_mux_publish_neutral();
  } else
#endif
  if (was_hw) {
    // HW path failed at runtime: fall back to TMR6 and mark the run so
    // performance results from it are excluded.
    analog_hw_fallback_count++;
    analog_adc_start_path = 2u;
    analog_recovery_retries = 0u;
    if (analog_phase2_start_legacy()) {
      analog_set_mux_sample_delay_us(delay_us);
    }
  } else if (analog_recovery_retries < 2u) {
    analog_recovery_retries++;
    if (analog_phase2_start_legacy()) {
      analog_set_mux_sample_delay_us(delay_us);
      analog_recovery_retries = 0u;
    }
  }
  // After the retry limit, leave acquisition stopped; USB/DFU stay alive
  // and the error/fallback counters remain readable.
#endif
}

uint16_t analog_read(uint8_t key) { 
#if defined(JOYSTICK_SW_KEY_INDEX) && defined(JOYSTICK_SW_PIN) && defined(JOYSTICK_SW_PORT)
  if (key == JOYSTICK_SW_KEY_INDEX) {
    return gpio_input_data_bit_read(JOYSTICK_SW_PORT, JOYSTICK_SW_PIN) == RESET ? ADC_MAX_VALUE : 0;
  }
#endif

#if DIGITAL_NUM_INPUTS > 0
  uint16_t digital_value = 0;
  if (analog_read_digital_input(key, &digital_value)) {
    return digital_value;
  }
#endif

  return analog_scan_read_key(key);
}

#if ADC_NUM_RAW_INPUTS > 0
uint16_t analog_read_raw(uint8_t index) { return analog_scan_read_raw(index); }
#endif

const analog_scan_diagnostics_t *analog_get_scan_diagnostics(void) {
#if ADC_NUM_MUX_INPUTS > 0
  analog_refresh_scan_timing_diagnostics();
#endif
#if ANALOG_PHASE2_FAULT_HANDLING
  analog_scan_diagnostics.dma_error_count = analog_dma_error_count;
  analog_scan_diagnostics.hw_fallback_count = analog_hw_fallback_count;
  analog_scan_diagnostics.adc_start_path = analog_adc_start_path;
#endif
  return &analog_scan_diagnostics;
}

#if HMK_MUX_DMA_ENABLED
void analog_mux_dma_snapshot_source(mux_dma_snapshot_source_t *source) {
  source->cctrl_runtime = ADCCOM->cctrl;
#if HMK_ADC_MUX_TIMER_DMA
  source->gpio_dma_remaining =
      analog_mux_active ? dma_data_number_get(DMA2_CHANNEL1) : 0u;
#else
  source->gpio_dma_remaining = 0u;
#endif
  source->adc_dma_remaining = dma_data_number_get(DMA1_CHANNEL1);
  source->full_scan_generation = analog_scan_get_full_scan_generation();
  source->adc_start_path = analog_adc_start_path;
  source->device_cycle_count = board_cycle_count();
#if defined(F_CPU) && F_CPU > 0
  source->clock_hz = (uint32_t)F_CPU;
#else
  source->clock_hz = 0u;
#endif
}
uint32_t analog_mux_get_start_serial(void) {
  return analog_mux_start_serial;
}
#endif

const scan_timing_histogram_t *analog_get_timing_histogram(uint8_t index) {
#if MATRIX_16K_TIMING_HISTOGRAM
  if (index == SCAN_TIMING_HISTOGRAM_DMA_ISR) {
    return &analog_scan_diagnostics.dma_isr_histogram;
  }
  if (index == SCAN_TIMING_HISTOGRAM_TIMER_ISR) {
    return &analog_scan_diagnostics.timer_isr_histogram;
  }
#else
  (void)index;
#endif
  return NULL;
}

void analog_reset_scan_diagnostics(void) {
  memset(&analog_scan_diagnostics, 0, sizeof(analog_scan_diagnostics));
#if MATRIX_16K_TIMING_HISTOGRAM
  analog_dma_isr_thin_counter = 0u;
  analog_timer_isr_thin_counter = 0u;
#endif
  analog_update_mux_scan_delay_in_diagnostics();
#if ADC_NUM_MUX_INPUTS > 0
  analog_reset_mux_full_scan_timing();
#endif
}

uint16_t analog_get_mux_sample_delay_us(void) {
#if ADC_NUM_MUX_INPUTS > 0
  return analog_mux_sample_delay_us;
#else
  return 0u;
#endif
}

bool analog_set_mux_sample_delay_us(uint16_t delay_us) {
#if ADC_NUM_MUX_INPUTS > 0
  if (delay_us < ANALOG_MUX_SAMPLE_DELAY_MIN_US ||
      delay_us > ANALOG_MUX_SAMPLE_DELAY_MAX_US) {
    return false;
  }

  analog_mux_sample_delay_us = delay_us;
  analog_mux_delay_reconfigure_pending = true;
  analog_update_mux_scan_delay_in_diagnostics();
  return true;
#else
  (void)delay_us;
  return false;
#endif
}

uint16_t analog_debug_frame_count(void) { return 0u; }

uint16_t analog_read_debug_frame(uint8_t index) {
  (void)index;
  return 0u;
}

//--------------------------------------------------------------------+
// Interrupt Handlers
//--------------------------------------------------------------------+

#if ADC_NUM_MUX_INPUTS > 0
static inline void analog_note_mux_step(void) {
#if HMK_ADC_HW_TRIGGER
  if (current_mux_channel == 0u && !adc_initialized && analog_hw_active) {
    hw_first_end = board_cycle_count();
    hw_first_done = true;
  }
#endif
  adc_initialized |= (current_mux_channel == 0);
}
#endif

#if HMK_ADC_MUX_TIMER_DMA
// DMA2 flag defines carry a controller selector in bit 28; the sts
// register itself uses the low bits (SDK dma_flag_clear masks the
// selector off before writing clr, dma_interrupt_flag_get ANDs the
// raw define against sts).
#define ANALOG_DMA2_STS_BIT(flag) ((flag) & 0x0FFFFFFFu)

// Extension flag packing from one pair of sts reads.
__attribute__((always_inline)) static inline uint32_t
analog_mux_ext_flags(uint32_t dma1_sts,
                                            uint32_t dma2_sts) {
  uint32_t flags = 0u;
  if ((dma1_sts & DMA1_HDT1_FLAG) != 0u) {
    flags |= MUX_DMA_EXT_FLAG_DMA1_HT;
  }
  if ((dma1_sts & DMA1_FDT1_FLAG) != 0u) {
    flags |= MUX_DMA_EXT_FLAG_DMA1_TC;
  }
  if ((dma1_sts & DMA1_DTERR1_FLAG) != 0u) {
    flags |= MUX_DMA_EXT_FLAG_DMA1_DTERR;
  }
  if ((dma2_sts & ANALOG_DMA2_STS_BIT(DMA2_HDT1_FLAG)) != 0u) {
    flags |= MUX_DMA_EXT_FLAG_DMA2_HT;
  }
  if ((dma2_sts & ANALOG_DMA2_STS_BIT(DMA2_FDT1_FLAG)) != 0u) {
    flags |= MUX_DMA_EXT_FLAG_DMA2_TC;
  }
  if ((dma2_sts & ANALOG_DMA2_STS_BIT(DMA2_DTERR1_FLAG)) != 0u) {
    flags |= MUX_DMA_EXT_FLAG_DMA2_DTERR;
  }
  return flags;
}

// Synchronised-observation scratch.  Static RAM, written only by the
// DMA1 ISR (same priority as DMA2, so no preemption between them and
// no re-entry); the fault capture copies it before deferring pack.
static mux_dma_ext_attempt_t analog_mux_ext_scratch[3];

// Fill the raw capture from one DMA1 judgement.  Raw attempt values
// are stored exactly as read; nothing is re-read or overwritten
// after the verdict except the explicitly separate at-detect group.
// Hardware state for the extension is re-read here (fault path only,
// so the normal path pays nothing); the entry sts values are the
// pre-clear reads from ISR entry.
static void analog_mux_fault_fill_observation(
    mux_dma_fault_capture_t *capture,
    const mux_dma_observation_t *observation,
    const mux_dma_verdict_t *verdict, uint32_t dma1_flags,
    uint32_t dma2_flags, uint32_t entry_cycle,
    uint32_t first_gpio_pre_cycle, uint32_t dma1_sts_entry,
    uint32_t dma2_sts_entry) {
  capture->valid_flags |= MUX_DMA_CAPTURE_VALID_EXPECT |
                          MUX_DMA_CAPTURE_VALID_DMA1_FLAGS |
                          MUX_DMA_CAPTURE_VALID_ADC_REMAINING |
                          MUX_DMA_CAPTURE_VALID_DMA2_FLAGS |
                          MUX_DMA_CAPTURE_VALID_ATTEMPTS |
                          MUX_DMA_CAPTURE_VALID_GPIO_NORMALIZED |
                          MUX_DMA_CAPTURE_VALID_PERIOD |
                          MUX_DMA_CAPTURE_VALID_EXT_ATTEMPTS |
                          MUX_DMA_CAPTURE_VALID_HW_JUDGEMENT |
                          MUX_DMA_CAPTURE_VALID_NEW_VERDICT;
  capture->expect_half = observation->expected_half ? 1u : 0u;
  capture->expected_boundary =
      (observation->half_flag && !observation->full_flag)
          ? MUX_DMA_HALF_HALFWORDS
          : ((observation->full_flag && !observation->half_flag)
                 ? MUX_DMA_FRAME_HALFWORDS
                 : (observation->expected_half ? MUX_DMA_HALF_HALFWORDS
                                               : MUX_DMA_FRAME_HALFWORDS));
  capture->dma1_flags = dma1_flags;
  capture->adc_remaining = observation->adc_remaining;
  capture->dma2_flags = dma2_flags;
  capture->attempt_count = observation->attempt_count;
  for (uint32_t i = 0u; i < observation->attempt_count && i < 3u; i++) {
    capture->attempts[i] = observation->attempts[i];
    capture->ext_attempts[i] = analog_mux_ext_scratch[i];
  }
  if (observation->attempt_count > 0u) {
    const mux_dma_attempt_t *last =
        &observation->attempts[observation->attempt_count - 1u];
    capture->valid_flags |= MUX_DMA_CAPTURE_VALID_GPIO_RAW |
                            MUX_DMA_CAPTURE_VALID_ODT_FINAL |
                            MUX_DMA_CAPTURE_VALID_CNT_FINAL |
                            MUX_DMA_CAPTURE_VALID_DMA2_AT_DETECT |
                            MUX_DMA_CAPTURE_VALID_ODT_CNT_AT_DETECT;
    // Raw final remaining before the legacy normalisation to 0.
    capture->gpio_remaining_raw = last->after;
    capture->odt_final = last->odt;
    capture->timer_count_final = last->cnt;
    capture->dma2_remaining_at_detect = last->after;
    capture->odt_at_detect = last->odt;
    capture->tmr_counter_at_detect = last->cnt;
  }
  capture->gpio_remaining_normalized = verdict->gpio_normalized;
  capture->old_fault_reason = verdict->fault_reason;
  capture->old_detail_reason = verdict->detail_reason;
  capture->old_fail_mask = verdict->fail_mask;
  capture->old_verdict_valid = true;
  capture->period_n = analog_mux_period_n;
  capture->compare_k = analog_mux_compare_k;
  capture->entry_to_first_gpio_cycles =
      first_gpio_pre_cycle - entry_cycle;
  // Record-only comparison judgement; publication already followed
  // the legacy verdict before this capture was taken.
  mux_dma_evaluate_ext(observation, analog_mux_ext_scratch,
                       analog_mux_period_n, &capture->new_verdict);
  capture->dma1_sts_entry = dma1_sts_entry;
  capture->dma2_sts_entry = dma2_sts_entry;
  capture->dma1_sts_at_judgement = DMA1->sts;
  capture->dma2_sts_at_judgement = DMA2->sts;
  capture->adc_sts_at_judgement = ADC1->sts;
  capture->tmr_iden_at_judgement = TMR2->iden;
  capture->tmr_ists_at_judgement = TMR2->ists;
  capture->tmr_ctrl1_at_judgement = TMR2->ctrl1;
  capture->adc_ctrl2_at_judgement = ADC1->ctrl2;
  // TMR2 overflow DMA request enable is iden.ovfden (bit 8, SDK
  // tmr_dma_request_enable); ADC ordinary trigger enable is
  // ctrl2.octen (bit 20) with the source in octesel.
  capture->tmr_dma_request_enabled =
      (capture->tmr_iden_at_judgement & (1u << 8u)) != 0u ? 1u : 0u;
  capture->adc_trigger_enabled =
      (capture->adc_ctrl2_at_judgement & (1u << 20u)) != 0u ? 1u : 0u;
}

// Previous-good frame preparation shared by the held and
// published paths (B1.3 Fix1 F2): everything except the ISR time
// is prepared before profile aggregation; the exit-sampled
// isr_elapsed_cycles is stored afterwards by
// analog_mux_prev_good_set_isr_cycles, so prev_good_isr_cycles
// uses the same exit definition as every other ISR-time record.
static void analog_mux_prev_good_prepare(uint32_t entry_cycle,
                                         bool half_flag, bool progressed,
                                         uint32_t adc_remaining,
                                         uint32_t gpio_normalized,
                                         uint32_t pins,
                                         uint32_t timer_count,
                                         uint32_t attempt_count) {
  analog_prev_good_valid = true;
  analog_prev_good_entry_cycle = entry_cycle;
  analog_prev_good_isr_cycles = 0u;
  analog_prev_good_flags =
      MUX_DMA_PREV_GOOD_VALID |
      (half_flag ? MUX_DMA_PREV_GOOD_HALF : 0u) |
      (mux_dma_state.expect_half ? MUX_DMA_PREV_GOOD_EXPECT_HALF_AFTER
                                 : 0u) |
      (progressed ? MUX_DMA_PREV_GOOD_PROGRESSED : 0u);
  analog_prev_good_adc_remaining = adc_remaining;
  analog_prev_good_gpio_remaining = gpio_normalized;
  analog_prev_good_odt = pins;
  analog_prev_good_timer_count = timer_count;
  analog_prev_good_published = mux_dma_state.published_generations;
  analog_prev_good_t0_cycle =
      entry_cycle + analog_mux_ext_scratch[0].t0_delta;
  const mux_dma_ext_attempt_t *last =
      &analog_mux_ext_scratch[attempt_count - 1u];
  analog_prev_good_adc_after = last->adc_after;
  analog_prev_good_gpio_after = last->gpio_after;
  analog_prev_good_cnt_after = last->cnt_after;
  analog_prev_good_start_serial = analog_mux_start_serial;
}

static void analog_mux_prev_good_set_isr_cycles(uint32_t elapsed) {
  analog_prev_good_isr_cycles = elapsed;
}

// Unit B phase scratch.  Static RAM, DMA1 ISR only (same priority as
// DMA2, no re-entry), so the ISR stack frame stays bounded.
static mux_dma_phase_attempt_t analog_mux_phase_scratch[3];
static mux_dma_phase_context_t analog_mux_phase_context;
static mux_dma_phase_selection_t analog_mux_phase_selection;
static mux_dma_phase_selection_t analog_mux_phase_pre_selection;

static void analog_mux_phase_context_build(
    bool half_flag, bool full_flag, bool expected_half, bool progressed,
    bool dma1_error, bool dma2_error, bool fault_pending_entry,
    uint32_t start_serial_entry) {
  mux_dma_phase_context_t *context = &analog_mux_phase_context;
  // B1.3: fieldwise initialisation (no memset); every field is
  // assigned here or overwritten by the ISR before selection.
  context->attempt_count = 0u;
  context->route_stopped_or_reconfigured = false;
  context->start_serial_changed = false;
  context->additional_observation_possible = false;
  context->config = &analog_mux_phase_config;
  context->half_flag = half_flag;
  context->full_flag = full_flag;
  context->expected_half = expected_half;
  context->progressed = progressed;
  context->dma1_error = dma1_error;
  context->dma2_error = dma2_error;
  context->fault_pending = fault_pending_entry;
  context->initialized = adc_initialized;
  context->allow_step0_complete = HMK_MUX_DMA_ALLOW_STEP0_COMPLETE != 0;
  context->start_serial = start_serial_entry;
  context->prev_valid = analog_prev_phase_valid;
  context->prev_published_normal = analog_prev_phase_published_normal;
  context->prev_was_one_step = analog_prev_phase_was_one_step;
  context->prev_half_flag = analog_prev_phase_half;
  context->prev_position_valid = analog_prev_phase_position_valid;
  context->prev_time_valid = analog_prev_phase_time_valid;
  context->prev_position = analog_prev_phase_position;
  context->prev_start_serial = analog_prev_phase_start_serial;
  context->prev_t0_cycle = analog_prev_phase_t0_cycle;
  context->prev_t1_cycle = analog_prev_phase_t1_cycle;
  context->prev_cnt_after = analog_prev_phase_cnt_after;
  context->prev_attempt_index = analog_prev_phase_attempt_index;
}

// Previous published frame for the next interrupt's one-step checks.
// A B1 legacy publication the phase judgement did not accept leaves
// the previous phase unconfirmed, so a following one-step candidate
// is rejected rather than assumed continuous.
static void analog_mux_prev_phase_update(bool half_flag) {
  const mux_dma_phase_selection_t *selection = &analog_mux_phase_selection;
  analog_prev_phase_valid = true;
  analog_prev_phase_half = half_flag;
  analog_prev_phase_start_serial = analog_mux_start_serial;
  if (selection->accepted && selection->selected_valid) {
    const mux_dma_phase_attempt_t *attempt =
        &analog_mux_phase_scratch[selection->selected_attempt];
    analog_prev_phase_published_normal =
        selection->classification == MUX_DMA_PHASE_CLASS_NORMAL_PRE ||
        selection->classification == MUX_DMA_PHASE_CLASS_NORMAL_POST;
    // Either candidate kind blocks a consecutive candidate.
    analog_prev_phase_was_one_step =
        selection->classification == MUX_DMA_PHASE_CLASS_ONE_STEP ||
        selection->classification == MUX_DMA_PHASE_CLASS_STEP0_COMPLETE;
    analog_prev_phase_position_valid = true;
    analog_prev_phase_position = selection->position;
    analog_prev_phase_time_valid = true;
    analog_prev_phase_t0_cycle = attempt->t0_cycle;
    analog_prev_phase_t1_cycle = attempt->t1_cycle;
    analog_prev_phase_cnt_after = attempt->cnt_after;
    analog_prev_phase_attempt_index = selection->selected_attempt;
  } else {
    analog_prev_phase_published_normal = false;
    analog_prev_phase_was_one_step = false;
    analog_prev_phase_position_valid = false;
    analog_prev_phase_time_valid = false;
  }
}

static void analog_mux_store_staged_frame(
    void *ctx, const uint16_t frame[MUX_DMA_STEPS][MUX_DMA_LANES]) {
  (void)ctx;
  for (uint32_t step = 0u; step < MUX_DMA_STEPS; step++) {
    analog_scan_store_samples(frame[step], (uint8_t)step);
  }
  analog_record_full_scan_cycle(board_cycle_count());
  analog_scan_record_full_scan_generation();
}

// Publication guard, run after the staging copy and (B2) again
// immediately before publishing: no new HT/TC, neither DTERR, no
// fault_pending, route and start_serial unchanged.  Returns the
// phase reject reason, or MUX_DMA_PHASE_REJECT_NONE when clean.
static uint32_t analog_mux_publish_guard(uint32_t start_serial_entry,
                                         uint32_t *post_flags_out) {
  const uint32_t dma2_sts = DMA2->sts;
  const uint32_t dma1_sts = DMA1->sts;
  const bool gpio_error =
      (dma2_sts & ANALOG_DMA2_STS_BIT(DMA2_DTERR1_FLAG)) != 0u;
  const bool adc_error = (dma1_sts & DMA1_DTERR1_FLAG) != 0u;
  const bool post_ht = (dma1_sts & DMA1_HDT1_FLAG) != 0u;
  const bool post_tc = (dma1_sts & DMA1_FDT1_FLAG) != 0u;
  if (post_flags_out != NULL) {
    *post_flags_out = (post_ht ? MUX_DMA_FLAGBIT_HT : 0u) |
                      (post_tc ? MUX_DMA_FLAGBIT_TC : 0u) |
                      (adc_error ? MUX_DMA_FLAGBIT_DTERR : 0u) |
                      (gpio_error ? MUX_DMA_FLAGBIT_GPIO_DTERR : 0u);
  }
  if (gpio_error) {
    return MUX_DMA_PHASE_REJECT_DMA2_ERROR;
  }
  if (adc_error) {
    return MUX_DMA_PHASE_REJECT_DMA1_ERROR;
  }
  if (post_ht || post_tc) {
    return MUX_DMA_PHASE_REJECT_NEW_COMPLETION;
  }
#if HMK_MUX_DMA_ALLOW_ONE_STEP
  if (analog_fault_pending) {
    return MUX_DMA_PHASE_REJECT_FAULT_PENDING;
  }
  if (!analog_mux_active || analog_mux_stopped ||
      analog_mux_start_serial != start_serial_entry) {
    return MUX_DMA_PHASE_REJECT_ROUTE_STOPPED;
  }
#else
  (void)start_serial_entry;
#endif
  return MUX_DMA_PHASE_REJECT_NONE;
}

// C1 block ISR: exclusive branch, the per-step MUX write / TMR2
// restart / 7-sample copy below never runs on this route.  Each
// half/full completion is one full 8-step frame; only validated
// frames are published.
//
// C1.2 unit A (observation first, judgement unchanged): entry cycle
// and one sts read per DMA controller come first, only the observed
// DMA1 HT/TC/DTERR and DMA2 HDT flags are cleared (a next completion
// or error is never acknowledged unseen; DMA2 FDT/DTERR are left for
// the DMA2 ISR and FDT residue is not progress evidence), then each
// attempt reads t0 -> ADC -> CNT -> GPIO -> ODT -> GPIO -> CNT ->
// ADC -> t1 -> flag recheck as one synchronised set.  The legacy
// judgement keeps its exact inputs (ADC remaining from attempt 0's
// adc_before, attempt cnt = cnt_after, max 3 attempts, same break
// condition) and alone controls publication; the new judgement is
// recorded in the extension only.

// B1.3 detailed ISR profile (MUX_DMA_PHASE_PROFILE_ENABLED only;
// the normal comparison build carries no timestamp cost here).
// B1.3 Fix1 F1: segments are exclusive intervals on one timeline
// (full definitions in mux_dma.h): T0 entry->first t0, T1 legacy
// observation, T2 legacy end->first decision sampling, T3 each
// decision sampling->extra start or decision end, T4 extra
// observations, T5 early-processing end->comparison data built
// (never from the final t1, so T2/T3 cannot overlap T5 when no
// extra attempt runs), T6 legacy evaluate, T7 pre select, T8
// post select extra work, T9 diagnostics aggregation, T10
// staging/guard/commit, T11 residual to profile_total_cycles
// (entry -> just before profile aggregation).  Over-accounted
// samples are anomalies: excluded and counted, T11 not clamped.
#if MUX_DMA_PHASE_PROFILE_ENABLED
static mux_dma_phase_profile_sample_t analog_mux_profile_sample;
static uint32_t analog_mux_profile_mark;

static void analog_mux_profile_begin(void) {
  analog_mux_profile_sample.segment_valid_mask = 0u;
  analog_mux_profile_sample.extra_attempt_count = 0u;
  analog_mux_profile_sample.extra_attempt_max_cycles = UINT32_MAX;
  analog_mux_profile_sample.total_cycles = 0u;
  analog_mux_profile_sample.accounted_cycles = 0u;
  analog_mux_profile_sample.over_accounted = false;
  for (uint32_t i = 0u; i < MUX_DMA_PROFILE_SEGMENT_COUNT; i++) {
    analog_mux_profile_sample.segments[i] = 0u;
  }
}

static void analog_mux_profile_set(uint32_t segment, uint32_t cycles) {
  analog_mux_profile_sample.segments[segment] = cycles;
  analog_mux_profile_sample.segment_valid_mask |= 1u << segment;
}

static void analog_mux_profile_add(uint32_t segment, uint32_t cycles) {
  if ((analog_mux_profile_sample.segment_valid_mask &
       (1u << segment)) != 0u) {
    analog_mux_profile_sample.segments[segment] += cycles;
  } else {
    analog_mux_profile_set(segment, cycles);
  }
}

static void analog_mux_profile_finish(uint32_t entry_cycle) {
  // profile_total_cycles ends here, just before aggregation.
  const uint32_t profile_total = board_cycle_count() - entry_cycle;
  (void)mux_dma_phase_profile_finalize(&analog_mux_profile_sample,
                                       profile_total);
  mux_dma_phase_note_profile(&analog_mux_profile_sample);
}

#define ANALOG_MUX_PROFILE_BEGIN() analog_mux_profile_begin()
#define ANALOG_MUX_PROFILE_MARK()                                              \
  (analog_mux_profile_mark = board_cycle_count())
#define ANALOG_MUX_PROFILE_ELAPSED(segment)                                    \
  analog_mux_profile_add((segment),                                            \
                         board_cycle_count() - analog_mux_profile_mark)
#define ANALOG_MUX_PROFILE_SET(segment, cycles)                                \
  analog_mux_profile_set((segment), (cycles))
#define ANALOG_MUX_PROFILE_ADD(segment, cycles)                                \
  analog_mux_profile_add((segment), (cycles))
#define ANALOG_MUX_PROFILE_EXTRA_ATTEMPT(cycles)                               \
  do {                                                                         \
    analog_mux_profile_sample.extra_attempt_count++;                           \
    if (analog_mux_profile_sample.extra_attempt_max_cycles == UINT32_MAX ||    \
        (cycles) > analog_mux_profile_sample.extra_attempt_max_cycles) {       \
      analog_mux_profile_sample.extra_attempt_max_cycles = (cycles);           \
    }                                                                          \
  } while (0)
#define ANALOG_MUX_NOTE_COMPARISON(note)                                       \
  do {                                                                         \
    const uint32_t profile_note_start = board_cycle_count();                   \
    mux_dma_phase_note_comparison(note);                                       \
    analog_mux_profile_add(MUX_DMA_PROFILE_T9_DIAGNOSTICS,                     \
                           board_cycle_count() - profile_note_start);          \
  } while (0)
#define ANALOG_MUX_PROFILE_FINISH(entry_cycle)                                 \
  analog_mux_profile_finish(entry_cycle)
#else
#define ANALOG_MUX_PROFILE_BEGIN() ((void)0)
#define ANALOG_MUX_PROFILE_MARK() ((void)0)
#define ANALOG_MUX_PROFILE_ELAPSED(segment) ((void)0)
#define ANALOG_MUX_PROFILE_SET(segment, cycles) ((void)0)
#define ANALOG_MUX_PROFILE_ADD(segment, cycles) ((void)0)
#define ANALOG_MUX_PROFILE_EXTRA_ATTEMPT(cycles) ((void)0)
#define ANALOG_MUX_NOTE_COMPARISON(note) mux_dma_phase_note_comparison(note)
#define ANALOG_MUX_PROFILE_FINISH(entry_cycle) ((void)0)
#endif

#if HMK_MUX_DMA_USB_DIAG
// Diag1 D01 pending correlation input for the current ADC
// ISR.  Static RAM, DMA1 ISR only.  Filled once after all
// observations (at the comparison-note build point, never
// between the final publish guard and commit); the outcome
// path completes publish_outcome / first_fault_relation;
// analog_mux_isr_exit() finalizes exactly once on every
// route.  Nothing is added between ISR entry and the first
// observation: USB events from that window are recovered
// from the USB ring history at finalize time.
static mux_diag1_adc_input_t analog_diag1_pending;
static bool analog_diag1_pending_valid;
static uint32_t analog_diag1_judgement_end_cycle;
static bool analog_diag1_judgement_end_valid;
static bool analog_diag1_deadline_next_start;

static void analog_diag1_fill_detail(mux_diag1_adc_input_t *dst) {
  for (uint32_t i = 0u; i < dst->total_count && i < 3u; i++) {
    const mux_dma_ext_attempt_t *attempt = &analog_mux_ext_scratch[i];
    mux_diag1_attempt_t *out = &dst->attempts[i];
    out->t0_delta = attempt->t0_delta;
    out->t1_delta = attempt->t1_delta;
    out->adc_before = attempt->adc_before;
    out->adc_after = attempt->adc_after;
    out->gpio_before = attempt->gpio_before;
    out->gpio_after = attempt->gpio_after;
    out->odt = attempt->odt;
    out->cnt_before = attempt->cnt_before;
    out->cnt_after = attempt->cnt_after;
    out->flags_before = attempt->flags_before;
    out->flags_after = attempt->flags_after;
    out->tail_cnt = analog_mux_phase_scratch[i].tail_cnt;
    out->tail_gpio = analog_mux_phase_scratch[i].tail_gpio;
    out->tail_valid = analog_mux_phase_scratch[i].tail_valid;
    out->phase_classification =
        analog_mux_phase_selection.attempt_classifications[i];
    out->phase_reject_reason =
        analog_mux_phase_selection.attempt_reject_reasons[i];
    out->valid_mask = MUX_DIAG1_ATTEMPT_VALID_ALL;
  }
}

static void analog_diag1_fill_pending(
    uint32_t entry_cycle, uint32_t first_gpio_pre_cycle, bool half_flag,
    uint32_t legacy_count, uint32_t total_count,
    const mux_dma_verdict_t *verdict, uint32_t early_action,
    uint32_t early_cause_bits, uint32_t decision_delta_cycles,
    uint32_t extra_start_delta_cycles, uint32_t start_serial_entry) {
  mux_diag1_adc_input_t *input = &analog_diag1_pending;
  input->entry_cycle = entry_cycle;
  input->first_t0_cycle =
      entry_cycle + analog_mux_ext_scratch[0].t0_delta;
  input->first_gpio_pre_cycle = first_gpio_pre_cycle;
  input->exit_cycle = entry_cycle; // sampled in isr_exit
  input->judgement_end_cycle = analog_diag1_judgement_end_cycle;
  input->judgement_end_valid = analog_diag1_judgement_end_valid;
  input->deadline_next_start = analog_diag1_deadline_next_start;
  input->uptime_ms = timer_read();
  input->uptime_valid = true;
  input->reset_id = mux_dma_state.reset_id;
  input->start_serial = start_serial_entry;
  input->boundary =
      half_flag ? MUX_DMA_HALF_HALFWORDS : MUX_DMA_FRAME_HALFWORDS;
  input->half_flag = half_flag;
  input->legacy_count = legacy_count;
  input->total_count = total_count;
  // Fix6 F6-1: attempts are not transcribed here (before
  // a1).  finalize calls fill_detail only when a save
  // slot is owned, writing valid attempts directly into
  // that slot; FAST_NO creates no detailed array.  The
  // scratch sources are ISR-static and unchanged between
  // here and finalize in the same ISR.
  input->fill_detail = analog_diag1_fill_detail;
  input->old_fault_reason = verdict->fault_reason;
  input->old_detail_reason = verdict->detail_reason;
  input->old_fail_mask = verdict->fail_mask;
  input->phase_classification = analog_mux_phase_selection.classification;
  input->phase_reject_reason = analog_mux_phase_selection.reject_reason;
  input->publish_outcome = MUX_DIAG1_OUTCOME_UNKNOWN;
  input->first_fault_relation =
      mux_dma_fault_record_state() == MUX_DMA_FAULT_STATE_VALID
          ? MUX_DIAG1_FIRST_FAULT_AFTER
          : MUX_DIAG1_FIRST_FAULT_NONE;
  input->early_action = early_action;
  input->early_cause_bits = early_cause_bits;
  input->decision_delta_cycles = decision_delta_cycles;
  input->decision_valid = decision_delta_cycles != UINT32_MAX;
  input->extra_start_delta_cycles = extra_start_delta_cycles;
  input->extra_start_valid = extra_start_delta_cycles != UINT32_MAX;
  input->prev_good_valid = analog_prev_good_valid &&
                           analog_prev_good_start_serial ==
                               start_serial_entry;
  input->prev_good_entry_cycle = analog_prev_good_entry_cycle;
  input->prev_good_isr_cycles = analog_prev_good_isr_cycles;
  input->prev_good_cnt = analog_prev_good_timer_count;
  analog_diag1_pending_valid = true;
}
#endif

// B1.3 Fix1 F2: the single ISR exit measurement for every route
// (normal publish, retry normal publish, initial HT held, first
// fault, secondary fault, publish-guard fault, commit failure).
// Callers finish judgement/publish/fault work, comparison
// aggregation and previous-state preparation first; this then
// aggregates the profile (profile build), samples the exit time
// and only then updates the ISR-time statistics.  Returns
// isr_elapsed_cycles for prev-good / max-ISR storage.  Outside
// the sampled range remain that statistics update, storing the
// returned value, and the CPU interrupt return.
static uint32_t analog_mux_isr_exit(uint32_t entry_cycle,
                                    uint32_t entry_to_first_gpio_cycles,
                                    uint32_t route,
                                    bool comparison_retry) {
  ANALOG_MUX_PROFILE_FINISH(entry_cycle);
#if HMK_MUX_DMA_USB_DIAG
  // Diag1 Fix1 F2 / Fix4: a1 is the existing exit sample
  // and fixes the correlation window [a0,a1); only the
  // lightweight raw capture runs after it (detailed
  // correlation/evidence is deferred to the main loop),
  // then the existing ISR-time statistics, then a2 is
  // sampled just before return and finish() derives
  // core/post_core/inclusive for this same ISR.  USB after
  // a1 is inside inclusive but is never added to the T0
  // cause and the ring is not rescanned.
  const uint32_t diag1_exit_cycle = board_cycle_count();
  mux_diag1_adc_result_t diag1_result;
  uint32_t diag1_finalize_cycles = 0u;
  const bool diag1_pending =
      analog_diag1_pending_valid &&
      analog_diag1_pending.entry_cycle == entry_cycle;
  if (diag1_pending) {
    analog_diag1_pending.exit_cycle = diag1_exit_cycle;
    mux_diag1_adc_finalize(&analog_diag1_pending, &diag1_result);
    diag1_finalize_cycles = board_cycle_count() - diag1_exit_cycle;
  }
  const uint32_t elapsed = mux_dma_phase_isr_elapsed_cycles(
      entry_cycle, diag1_exit_cycle);
#else
  const uint32_t elapsed = mux_dma_phase_isr_elapsed_cycles(
      entry_cycle, board_cycle_count());
#endif
  mux_dma_phase_note_isr_time(elapsed, entry_to_first_gpio_cycles,
                              route, comparison_retry);
#if HMK_MUX_DMA_USB_DIAG
  if (diag1_pending) {
    // Fix2 F2-3: clear the pending flag before sampling a2
    // (diag1_pending already captured it); after a2 only
    // finish() stores/adds, the caller's prev-good store
    // and the exception return remain.  Fix7 F7-5: in the
    // post-a2 build a2 is read exactly once and the same
    // value feeds finish and the post-a2 pending record.
    analog_diag1_pending_valid = false;
#if HMK_MUX_DIAG1_POST_A2
    const uint32_t diag1_a2_cycle = board_cycle_count();
    mux_diag1_adc_finish(&analog_diag1_pending, &diag1_result,
                         diag1_a2_cycle, diag1_finalize_cycles);
#else
    mux_diag1_adc_finish(&analog_diag1_pending, &diag1_result,
                         board_cycle_count(), diag1_finalize_cycles);
#endif
  }
#endif
  return elapsed;
}

static void analog_mux_dma_isr(void) {
  const uint32_t entry_cycle = board_cycle_count();
  ANALOG_MUX_PROFILE_BEGIN();
#if HMK_MUX_DMA_USB_DIAG
  // One flag store only: no sampling or aggregation is added
  // between entry and the first observation.
  analog_diag1_judgement_end_valid = false;
  analog_diag1_deadline_next_start = false;
#endif
  const uint32_t dma1_sts_entry = DMA1->sts;
  const uint32_t dma2_sts_entry = DMA2->sts;
  const bool error_flag = (dma1_sts_entry & DMA1_DTERR1_FLAG) != 0u;
  const bool half_flag = (dma1_sts_entry & DMA1_HDT1_FLAG) != 0u;
  const bool full_flag = (dma1_sts_entry & DMA1_FDT1_FLAG) != 0u;
  // DMA2 HDT is sticky even with its interrupt disabled.  Require a
  // new midpoint crossing per frame; the same remaining count can
  // recur.  Consumed exactly once, here, before the attempts.
  const bool progressed =
      (dma2_sts_entry & ANALOG_DMA2_STS_BIT(DMA2_HDT1_FLAG)) != 0u;
  const bool gpio_fdt =
      (dma2_sts_entry & ANALOG_DMA2_STS_BIT(DMA2_FDT1_FLAG)) != 0u;
  const bool gpio_error_at_judgement =
      (dma2_sts_entry & ANALOG_DMA2_STS_BIT(DMA2_DTERR1_FLAG)) != 0u;
  const bool expected_half_entry = mux_dma_state.expect_half;
  const bool fault_pending_entry = analog_fault_pending;
  const uint32_t start_serial_entry = analog_mux_start_serial;
  DMA1->clr = dma1_sts_entry &
              (DMA1_HDT1_FLAG | DMA1_FDT1_FLAG | DMA1_DTERR1_FLAG);
  if (progressed) {
    DMA2->clr = ANALOG_DMA2_STS_BIT(DMA2_HDT1_FLAG);
  }
  // B1.1 P0-1: first register observation has priority.  Entry
  // interval aggregation, phase-context construction (struct init +
  // prev-state copy), flag packing and phase-attempt filling all run
  // after the attempts; only the vanishing entry values above are
  // saved first.  Attempt order: t0 -> ADC -> CNT -> GPIO-pre cycle
  // (first attempt only) -> GPIO -> ODT -> GPIO -> CNT -> ADC -> t1
  // -> both DMA status.  A tail CNT/GPIO confirmation is read after
  // the status reads only when CNT_after is near the boundary.
  static uint32_t attempt_dma1_sts_after[3];
  static uint32_t attempt_dma2_sts_after[3];
  static uint32_t attempt_tail_cnt[3];
  static uint32_t attempt_tail_gpio[3];
  static bool attempt_tail_valid[3];
  uint32_t first_gpio_pre_cycle = entry_cycle;
  uint32_t attempt_count = 0u;
  uint32_t pins = 0u;
  uint32_t timer_count = 0u;
  // B1.2 early re-observation outcome (comparison build only; the
  // defaults keep the B2 note fields inert).
  uint32_t total_count = 0u;
  uint32_t analog_mux_additional_observation_attempts = 0u;
  uint32_t analog_mux_additional_observation_cycles = 0u;
  bool analog_mux_additional_observation_recovered = false;
  uint32_t early_action = MUX_DMA_EARLY_STOP_STABLE;
  uint32_t early_primary_cause = MUX_DMA_EARLY_CAUSE_NONE;
  uint32_t early_cause_bits = 0u;
  uint32_t early_detail_reason = MUX_DMA_PHASE_REJECT_NONE;
  uint32_t decision_delta_cycles = UINT32_MAX;
  uint32_t extra_start_delta_cycles = UINT32_MAX;
  uint32_t first_t1_to_decision_cycles = UINT32_MAX;
  for (uint32_t retry = 0u; retry < 3u; retry++) {
    mux_dma_ext_attempt_t *attempt = &analog_mux_ext_scratch[retry];
    attempt->t0_delta = board_cycle_count() - entry_cycle;
    attempt->adc_before = dma_data_number_get(DMA1_CHANNEL1);
    attempt->cnt_before = TMR2->cval;
    if (retry == 0u) {
      first_gpio_pre_cycle = board_cycle_count();
    }
    attempt->gpio_before = dma_data_number_get(DMA2_CHANNEL1);
    attempt->odt = (GPIOC->odt >> 1u) & 7u;
    attempt->gpio_after = dma_data_number_get(DMA2_CHANNEL1);
    attempt->cnt_after = TMR2->cval;
    attempt->adc_after = dma_data_number_get(DMA1_CHANNEL1);
    attempt->t1_delta = board_cycle_count() - entry_cycle;
    attempt_dma1_sts_after[retry] = DMA1->sts;
    attempt_dma2_sts_after[retry] = DMA2->sts;
    attempt_tail_valid[retry] = false;
    if (analog_mux_period_n > 128u &&
        attempt->cnt_after >= analog_mux_period_n - 128u) {
      attempt_tail_cnt[retry] = TMR2->cval;
      attempt_tail_gpio[retry] = dma_data_number_get(DMA2_CHANNEL1);
      attempt_tail_valid[retry] = true;
    }
    attempt_count = retry + 1u;
    pins = attempt->odt;
    timer_count = attempt->cnt_after;
#if HMK_MUX_DMA_ALLOW_ONE_STEP
    // B2 break decision from classification only (no context build
    // or selection between attempts): a coherent attempt, a
    // candidate, or a global error decides; only an incoherent
    // retryable attempt is re-observed.
    {
      mux_dma_phase_attempt_t probe;
      probe.flags_before = 0u;
      probe.tail_cnt = 0u;
      probe.tail_gpio = 0u;
      probe.tail_valid = false;
      probe.t0_cycle = entry_cycle + analog_mux_ext_scratch[0].t0_delta;
      probe.t1_cycle = entry_cycle + attempt->t1_delta;
      probe.adc_before = attempt->adc_before;
      probe.adc_after = attempt->adc_after;
      probe.cnt_before = attempt->cnt_before;
      probe.cnt_after = attempt->cnt_after;
      probe.gpio_before = attempt->gpio_before;
      probe.gpio_after = attempt->gpio_after;
      probe.odt = attempt->odt;
      probe.flags_after = analog_mux_ext_flags(
          attempt_dma1_sts_after[retry], attempt_dma2_sts_after[retry]);
      mux_dma_phase_attempt_result_t attempt_result;
      mux_dma_phase_classify_attempt(
          &analog_mux_phase_config,
          half_flag ? MUX_DMA_HALF_HALFWORDS : MUX_DMA_FRAME_HALFWORDS,
          probe.t0_cycle, &probe, &attempt_result);
      if (attempt_result.coherent || attempt_result.global_reject ||
          !attempt_result.retryable) {
        break;
      }
    }
#else
    // B1: the legacy break condition is unchanged so the comparison
    // observes exactly what the legacy judgement observed.  The
    // legacy attempt list is frozen here; B1.1 additional
    // observation (below) only appends comparison attempts.
    if (attempt->gpio_before == attempt->gpio_after &&
        mux_dma_phase_ok(progressed, attempt->gpio_after, pins,
                         timer_count, analog_mux_compare_k)) {
      break;
    }
#endif
  }
  const uint32_t legacy_count = attempt_count;
  total_count = legacy_count;
  ANALOG_MUX_PROFILE_SET(MUX_DMA_PROFILE_T0_ENTRY_TO_FIRST_OBS,
                         analog_mux_ext_scratch[0].t0_delta);
  ANALOG_MUX_PROFILE_SET(
      MUX_DMA_PROFILE_T1_LEGACY_OBS,
      analog_mux_ext_scratch[legacy_count - 1u].t1_delta -
          analog_mux_ext_scratch[0].t0_delta);
  // B1.3 Fix1 F1: T5 starts at the early-processing end, never
  // at the final observation t1.  Builds without the early loop
  // (B2) keep the legacy t1 as that boundary (no extra sampling,
  // no uninitialised value); the comparison build overwrites it
  // when its early loop exits, on every exit reason.  Only the
  // profile build samples/uses it, so the normal build gains no
  // timestamp cost.
  uint32_t observation_processing_end_cycle =
      entry_cycle + analog_mux_ext_scratch[legacy_count - 1u].t1_delta;
#if !HMK_MUX_DMA_ALLOW_ONE_STEP
  // B1.2 P0: early re-observation, immediately after the legacy loop
  // stops and before entry-interval aggregation, context build,
  // array initialisation, packing and every judgement.  The legacy
  // attempt list, last pins/CNT and first ADC_before are frozen
  // above; extra attempts only append to the comparison scratch
  // (total legacy + extra <= 3), read in the same order
  // t0 -> ADC -> CNT -> GPIO -> ODT -> GPIO -> CNT -> ADC -> t1 ->
  // both DMA status, with no flag re-clearing and the first t0 as
  // the only deadline origin.  A comparison recovery never changes
  // publish permission.
  {
    static uint32_t early_flags_after[3];
    static mux_dma_early_decision_t early_decision;
    for (uint32_t i = 0u; i < legacy_count; i++) {
      early_flags_after[i] = analog_mux_ext_flags(
          attempt_dma1_sts_after[i], attempt_dma2_sts_after[i]);
    }
    const uint32_t first_t0_cycle =
        entry_cycle + analog_mux_ext_scratch[0].t0_delta;
    uint32_t decision_cycle = board_cycle_count();
    decision_delta_cycles = decision_cycle - first_t0_cycle;
    first_t1_to_decision_cycles =
        decision_cycle -
        (entry_cycle + analog_mux_ext_scratch[0].t1_delta);
    ANALOG_MUX_PROFILE_SET(
        MUX_DMA_PROFILE_T2_OBS_END_TO_DECISION,
        decision_cycle -
            (entry_cycle +
             analog_mux_ext_scratch[legacy_count - 1u].t1_delta));
    // B1.3: invariant early-decision state is built once here;
    // each iteration updates only the attempt count, the decision
    // time and the route/serial premise (rechecked per decision).
    // Static scratch (DMA1 ISR only, no re-entry) keeps the ISR
    // frame from growing.
    static mux_dma_early_state_t early_state;
    mux_dma_early_state_init(
        &early_state, &analog_mux_phase_config,
        half_flag ? MUX_DMA_HALF_HALFWORDS : MUX_DMA_FRAME_HALFWORDS,
        half_flag, full_flag, expected_half_entry, progressed, error_flag,
        gpio_error_at_judgement, fault_pending_entry);
    for (;;) {
      mux_dma_early_decide_fast(
          &early_state, analog_mux_ext_scratch, early_flags_after,
          total_count,
          (!analog_mux_active || analog_mux_stopped) ||
              (analog_mux_start_serial != start_serial_entry),
          decision_cycle - first_t0_cycle, &early_decision);
      early_action = early_decision.action;
      early_primary_cause = early_decision.primary_cause;
      early_cause_bits = early_decision.cause_bits;
      early_detail_reason = early_decision.detail_reason;
      if (early_decision.action != MUX_DMA_EARLY_REOBSERVE ||
          total_count >= 3u) {
        // Stable / not re-observable / global / cap: T3 runs to
        // the decision end, which is also the T5 boundary.
#if MUX_DMA_PHASE_PROFILE_ENABLED
        observation_processing_end_cycle = board_cycle_count();
        ANALOG_MUX_PROFILE_ADD(
            MUX_DMA_PROFILE_T3_DECISION_TO_EXTRA,
            observation_processing_end_cycle - decision_cycle);
#endif
#if HMK_MUX_DMA_USB_DIAG
        analog_diag1_judgement_end_cycle = board_cycle_count();
        analog_diag1_judgement_end_valid = true;
        // F3 early-decide-internal next-start expiry after an
        // extra attempt (stable/global/cap never set this).
        analog_diag1_deadline_next_start =
            early_decision.action ==
                MUX_DMA_EARLY_DEADLINE_BEFORE_START &&
            total_count > legacy_count;
#endif
        break;
      }
      const uint32_t index = total_count;
      // B1.3 Fix1 F3: prepare the attempt slot before sampling,
      // so nothing but the deadline gate stands between the
      // start sample and the first ADC read.
      mux_dma_ext_attempt_t *extra = &analog_mux_ext_scratch[index];
      // Fix1 P1: re-sample immediately before the first ADC read
      // of this extra attempt and gate on that same sample (it
      // becomes extra->t0_delta; no second clock read).  The
      // deadline origin stays the first t0 (unsigned difference,
      // 1943 in / 1944 out at the proven configuration).  On
      // expiry nothing is read, no attempt is counted and the
      // unstarted slot is not activated; extra_start_delta keeps
      // the first extra start, or stays unacquired with no extra.
      // Evidence keeps decision_delta_cycles as the first decision
      // time and extra_start_delta_cycles as the actual first
      // extra start; the expired re-sample itself is not stored.
      const uint32_t extra_start_cycle = board_cycle_count();
      if (!mux_dma_phase_additional_observation_allowed(
              &analog_mux_phase_config, first_t0_cycle, extra_start_cycle)) {
        early_action = MUX_DMA_EARLY_DEADLINE_BEFORE_START;
        early_detail_reason = MUX_DMA_PHASE_REJECT_TIME_LIMIT;
        early_cause_bits |= MUX_DMA_EARLY_BIT_DEADLINE_BEFORE_START;
#if MUX_DMA_PHASE_PROFILE_ENABLED
        // Decision end = the gate sample; T4 stays unacquired
        // for the unstarted attempt and the slot stays inactive.
        observation_processing_end_cycle = extra_start_cycle;
        ANALOG_MUX_PROFILE_ADD(MUX_DMA_PROFILE_T3_DECISION_TO_EXTRA,
                               extra_start_cycle - decision_cycle);
#endif
#if HMK_MUX_DMA_USB_DIAG
        analog_diag1_judgement_end_cycle = extra_start_cycle;
        analog_diag1_judgement_end_valid = true;
        // F3 re-sample-gate next-start expiry after an extra
        // attempt; the unstarted attempt stays inactive.
        analog_diag1_deadline_next_start = total_count > legacy_count;
#endif
        break;
      }
      // Deadline passed: read immediately.  No profile
      // aggregation, counter update, struct initialisation or
      // extra sampling between the gate and this ADC read
      // (B1.3 Fix1 F3); T3/T4 aggregation happens after the
      // observation below, from the retained start sample.
      extra->adc_before = dma_data_number_get(DMA1_CHANNEL1);
      extra->cnt_before = TMR2->cval;
      extra->gpio_before = dma_data_number_get(DMA2_CHANNEL1);
      extra->odt = (GPIOC->odt >> 1u) & 7u;
      extra->gpio_after = dma_data_number_get(DMA2_CHANNEL1);
      extra->cnt_after = TMR2->cval;
      extra->adc_after = dma_data_number_get(DMA1_CHANNEL1);
      extra->t1_delta = board_cycle_count() - entry_cycle;
      attempt_dma1_sts_after[index] = DMA1->sts;
      attempt_dma2_sts_after[index] = DMA2->sts;
      early_flags_after[index] = analog_mux_ext_flags(
          attempt_dma1_sts_after[index], attempt_dma2_sts_after[index]);
      attempt_tail_valid[index] = false;
      if (analog_mux_period_n > 128u &&
          extra->cnt_after >= analog_mux_period_n - 128u) {
        attempt_tail_cnt[index] = TMR2->cval;
        attempt_tail_gpio[index] = dma_data_number_get(DMA2_CHANNEL1);
        attempt_tail_valid[index] = true;
      }
      // Observation complete (t1, DMA flags, tail): now finalise
      // the attempt timing and aggregate T3/T4.
      extra->t0_delta = extra_start_cycle - entry_cycle;
      if (analog_mux_additional_observation_attempts == 0u) {
        extra_start_delta_cycles = extra_start_cycle - first_t0_cycle;
      }
      total_count = index + 1u;
      analog_mux_additional_observation_attempts++;
      ANALOG_MUX_PROFILE_ADD(MUX_DMA_PROFILE_T3_DECISION_TO_EXTRA,
                             extra_start_cycle - decision_cycle);
      ANALOG_MUX_PROFILE_ADD(MUX_DMA_PROFILE_T4_EXTRA_OBS,
                             extra->t1_delta - extra->t0_delta);
      ANALOG_MUX_PROFILE_EXTRA_ATTEMPT(extra->t1_delta - extra->t0_delta);
      decision_cycle = board_cycle_count();
    }
    if (analog_mux_additional_observation_attempts > 0u) {
      analog_mux_additional_observation_cycles =
          analog_mux_ext_scratch[total_count - 1u].t1_delta -
          analog_mux_ext_scratch[legacy_count].t0_delta;
    }
  }
#endif
  // Observation done: now aggregation, context and packing.
  if (analog_mux_prev_entry_valid) {
    const uint32_t interval = entry_cycle - analog_mux_prev_entry_cycle;
    mux_dma_phase_note_entry_interval(
        interval,
        mux_dma_phase_interval_bucket(&analog_mux_phase_config, interval));
  }
  analog_mux_prev_entry_cycle = entry_cycle;
  analog_mux_prev_entry_valid = true;
  analog_mux_phase_context_build(half_flag, full_flag, expected_half_entry,
                                 progressed, error_flag,
                                 gpio_error_at_judgement,
                                 fault_pending_entry, start_serial_entry);
  {
    uint32_t flags_before =
        analog_mux_ext_flags(dma1_sts_entry, dma2_sts_entry);
    for (uint32_t i = 0u; i < total_count; i++) {
      mux_dma_ext_attempt_t *attempt = &analog_mux_ext_scratch[i];
      attempt->flags_before = flags_before;
      attempt->flags_after = analog_mux_ext_flags(
          attempt_dma1_sts_after[i], attempt_dma2_sts_after[i]);
      flags_before = attempt->flags_after;
      mux_dma_phase_attempt_t *phase_attempt =
          &analog_mux_phase_scratch[i];
      phase_attempt->t0_cycle = entry_cycle + attempt->t0_delta;
      phase_attempt->t1_cycle = entry_cycle + attempt->t1_delta;
      phase_attempt->adc_before = attempt->adc_before;
      phase_attempt->adc_after = attempt->adc_after;
      phase_attempt->cnt_before = attempt->cnt_before;
      phase_attempt->cnt_after = attempt->cnt_after;
      phase_attempt->gpio_before = attempt->gpio_before;
      phase_attempt->gpio_after = attempt->gpio_after;
      phase_attempt->odt = attempt->odt;
      phase_attempt->flags_before = attempt->flags_before;
      phase_attempt->flags_after = attempt->flags_after;
      phase_attempt->tail_cnt = attempt_tail_cnt[i];
      phase_attempt->tail_gpio = attempt_tail_gpio[i];
      phase_attempt->tail_valid = attempt_tail_valid[i];
    }
  }
  mux_dma_state.irq_entries++;
  const uint32_t entry_to_first_gpio_cycles =
      first_gpio_pre_cycle - entry_cycle;
  // Static ISR scratch (no re-entry): keeps the ISR frame small.
  static mux_dma_observation_t observation;
  observation.error_flag = error_flag;
  observation.half_flag = half_flag;
  observation.full_flag = full_flag;
  observation.expected_half = expected_half_entry;
  observation.progressed = progressed;
  observation.gpio_error = gpio_error_at_judgement;
  observation.adc_remaining = analog_mux_ext_scratch[0].adc_before;
  observation.compare_k = analog_mux_compare_k;
  observation.attempt_count = attempt_count;
  for (uint32_t i = 0u; i < 3u; i++) {
    if (i < attempt_count) {
      observation.attempts[i].before =
          analog_mux_ext_scratch[i].gpio_before;
      observation.attempts[i].after =
          analog_mux_ext_scratch[i].gpio_after;
      observation.attempts[i].odt = analog_mux_ext_scratch[i].odt;
      observation.attempts[i].cnt = analog_mux_ext_scratch[i].cnt_after;
    } else {
      observation.attempts[i].before = 0u;
      observation.attempts[i].after = 0u;
      observation.attempts[i].odt = 0u;
      observation.attempts[i].cnt = 0u;
    }
  }
  const uint32_t adc_remaining = observation.adc_remaining;
  const uint32_t dma1_flags =
      (half_flag ? MUX_DMA_FLAGBIT_HT : 0u) |
      (full_flag ? MUX_DMA_FLAGBIT_TC : 0u) |
      (error_flag ? MUX_DMA_FLAGBIT_DTERR : 0u);
  const uint32_t dma2_flags =
      (progressed ? MUX_DMA_FLAGBIT_HT : 0u) |
      (gpio_fdt ? MUX_DMA_FLAGBIT_TC : 0u) |
      (gpio_error_at_judgement ? MUX_DMA_FLAGBIT_DTERR : 0u);

  ANALOG_MUX_PROFILE_SET(MUX_DMA_PROFILE_T5_BUILD,
                         board_cycle_count() -
                             observation_processing_end_cycle);
  (void)observation_processing_end_cycle;
  // Whole-interrupt premises that can only be checked after the
  // attempts: route still running, start_serial unchanged.
  analog_mux_phase_context.attempt_count = legacy_count;
  analog_mux_phase_context.route_stopped_or_reconfigured =
      !analog_mux_active || analog_mux_stopped;
  analog_mux_phase_context.start_serial_changed =
      analog_mux_start_serial != start_serial_entry;
  static mux_dma_verdict_t verdict;
  // Same zero the memset produced (the B2 success path reads
  // gpio_normalized / fault fields without an evaluate).
  verdict.phase_ok = false;
  verdict.fault_reason = MUX_DMA_FAULT_NONE;
  verdict.detail_reason = MUX_DMA_DETAIL_NONE;
  verdict.fail_mask = 0u;
  verdict.gpio_normalized = 0u;
#if HMK_MUX_DMA_ALLOW_ONE_STEP
  ANALOG_MUX_PROFILE_MARK();
  mux_dma_phase_select(&analog_mux_phase_context,
                       analog_mux_phase_scratch,
                       &analog_mux_phase_selection);
  ANALOG_MUX_PROFILE_ELAPSED(MUX_DMA_PROFILE_T7_PRE_SELECT);
  analog_mux_phase_pre_selection = analog_mux_phase_selection;
  // B1.1: a STEP0_COMPLETE candidate accepted by the comparison
  // judgement never publishes through the B2 one-step route; only
  // the independent HMK_MUX_DMA_ALLOW_STEP0_COMPLETE flag (default
  // OFF) could allow it.  The route decision is the same function
  // the native tests exercise.
  const bool phase_publishable =
      mux_dma_publish_route_decide(
          false, &analog_mux_phase_selection,
          HMK_MUX_DMA_ALLOW_ONE_STEP != 0,
          HMK_MUX_DMA_ALLOW_STEP0_COMPLETE != 0) !=
      MUX_DMA_PUBLISH_ROUTE_INVALID;
  const bool judgement_fault =
      !phase_publishable || analog_fault_pending;
  if (judgement_fault) {
    // Legacy verdict on the fault path only (capture + comparison);
    // the B2 success path carries no double judgement.
    ANALOG_MUX_PROFILE_MARK();
    mux_dma_evaluate(&observation, &verdict);
    ANALOG_MUX_PROFILE_ELAPSED(MUX_DMA_PROFILE_T6_LEGACY_JUDGE);
  }
#else
  ANALOG_MUX_PROFILE_MARK();
  mux_dma_evaluate(&observation, &verdict);
  ANALOG_MUX_PROFILE_ELAPSED(MUX_DMA_PROFILE_T6_LEGACY_JUDGE);
  analog_mux_phase_context.additional_observation_possible =
      verdict.fault_reason == MUX_DMA_FAULT_NONE && legacy_count < 3u;
  // B1.2: one context, same previous state, two evaluations.  The
  // pre-extra selection sees only the frozen legacy attempts; the
  // post-extra selection sees legacy + extra.  With no extra
  // attempt the post result reuses the pre result.  Aggregation,
  // previous-state update and publish still happen at most once.
  // B1.3: pre/post share one select cache; per-attempt
  // classification, ADC-sequence validation and candidate
  // continuity are computed once (equivalence with the reference
  // mux_dma_phase_select is host-tested).
  static mux_dma_phase_select_cache_t select_cache;
  mux_dma_phase_select_cache_init(&select_cache);
  analog_mux_phase_context.attempt_count = legacy_count;
  ANALOG_MUX_PROFILE_MARK();
  mux_dma_phase_select_cached(&analog_mux_phase_context,
                              analog_mux_phase_scratch, &select_cache,
                              &analog_mux_phase_pre_selection);
  ANALOG_MUX_PROFILE_ELAPSED(MUX_DMA_PROFILE_T7_PRE_SELECT);
  if (analog_mux_additional_observation_attempts > 0u) {
    analog_mux_phase_context.attempt_count = total_count;
    ANALOG_MUX_PROFILE_MARK();
    mux_dma_phase_select_cached(&analog_mux_phase_context,
                                analog_mux_phase_scratch, &select_cache,
                                &analog_mux_phase_selection);
    ANALOG_MUX_PROFILE_ELAPSED(MUX_DMA_PROFILE_T8_POST_SELECT);
    analog_mux_additional_observation_recovered =
        !analog_mux_phase_pre_selection.accepted &&
        analog_mux_phase_selection.accepted &&
        analog_mux_phase_selection.selected_valid &&
        analog_mux_phase_selection.selected_attempt >= legacy_count &&
        !analog_mux_phase_selection.global_reject;
  } else {
    analog_mux_phase_selection = analog_mux_phase_pre_selection;
  }
  const bool judgement_fault =
      verdict.fault_reason != MUX_DMA_FAULT_NONE || analog_fault_pending;
#endif
  // B1.3: the comparison note is built once here; each outcome
  // path adjusts only legacy_known / legacy_accepted /
  // outcome_fault / legacy_verdict instead of rebuilding (and
  // copying) the whole struct per path.
  static mux_dma_phase_note_t note;
  note.legacy_known = !HMK_MUX_DMA_ALLOW_ONE_STEP;
  note.legacy_accepted = true;
  note.outcome_fault = false;
  note.legacy_verdict = &verdict;
  note.context = &analog_mux_phase_context;
  note.attempts = analog_mux_phase_scratch;
  note.selection = &analog_mux_phase_selection;
  note.entry_cycle = entry_cycle;
  note.additional_observation_attempts =
      analog_mux_additional_observation_attempts;
  note.additional_observation_cycles =
      analog_mux_additional_observation_cycles;
  note.additional_observation_recovered =
      analog_mux_additional_observation_recovered;
  note.comparison_retry_enabled = !HMK_MUX_DMA_ALLOW_ONE_STEP;
  note.pre_selection = &analog_mux_phase_pre_selection;
  note.legacy_count = legacy_count;
  note.early_action = early_action;
  note.early_primary_cause = early_primary_cause;
  note.early_cause_bits = early_cause_bits;
  note.early_detail_reason = early_detail_reason;
  note.entry_to_t0_cycles = analog_mux_ext_scratch[0].t0_delta;
  note.t0_to_first_gpio_cycles =
      entry_to_first_gpio_cycles - analog_mux_ext_scratch[0].t0_delta;
  note.first_t1_to_decision_cycles = first_t1_to_decision_cycles;
  note.decision_delta_cycles = decision_delta_cycles;
  note.extra_start_delta_cycles = extra_start_delta_cycles;
#if HMK_MUX_DMA_USB_DIAG
  analog_diag1_fill_pending(entry_cycle, first_gpio_pre_cycle, half_flag,
                            legacy_count, total_count, &verdict,
                            early_action, early_cause_bits,
                            decision_delta_cycles,
                            extra_start_delta_cycles,
                            start_serial_entry);
#endif
  if (judgement_fault) {
    uint32_t fault;
    uint32_t detail;
    uint32_t fail_mask;
#if HMK_MUX_DMA_ALLOW_ONE_STEP
    if (!phase_publishable) {
      // Includes a STEP0_COMPLETE candidate accepted by comparison
      // but not publishable while its independent flag is off: it
      // faults/falls back and is never counted as adopted.
      mux_dma_phase_fault_mapping(&analog_mux_phase_selection, &fault,
                                  &detail, &fail_mask);
    } else {
      fault = mux_dma_state.fault_reason;
      detail = MUX_DMA_DETAIL_FAULT_PENDING;
      fail_mask = MUX_DMA_FAIL_FAULT_PENDING;
    }
#else
    fault = verdict.fault_reason != MUX_DMA_FAULT_NONE
                ? verdict.fault_reason
                : mux_dma_state.fault_reason;
    detail = verdict.fault_reason != MUX_DMA_FAULT_NONE
                 ? verdict.detail_reason
                 : MUX_DMA_DETAIL_FAULT_PENDING;
    fail_mask = verdict.fail_mask;
    if (analog_fault_pending) {
      fail_mask |= MUX_DMA_FAIL_FAULT_PENDING;
    }
#endif
    note.legacy_known = true;
    note.legacy_accepted = verdict.fault_reason == MUX_DMA_FAULT_NONE &&
                           !analog_fault_pending;
    note.outcome_fault = true;
#if HMK_MUX_DMA_USB_DIAG
    analog_diag1_pending.publish_outcome = MUX_DIAG1_OUTCOME_FAULT;
#endif
    ANALOG_MUX_NOTE_COMPARISON(&note);
    const bool pending_only =
#if HMK_MUX_DMA_ALLOW_ONE_STEP
        phase_publishable;
#else
        verdict.fault_reason == MUX_DMA_FAULT_NONE;
#endif
    mux_dma_fault_capture_t *capture = analog_mux_fault_begin(
        MUX_DMA_FAULT_SOURCE_DMA1_ISR,
        pending_only ? MUX_DMA_FAULT_STAGE_PENDING
                     : MUX_DMA_FAULT_STAGE_JUDGEMENT,
        fault, detail, fail_mask, true, entry_cycle, board_cycle_count(),
        true);
#if HMK_MUX_DMA_USB_DIAG
    analog_diag1_pending.first_fault_relation =
        capture != NULL ? MUX_DIAG1_FIRST_FAULT_THIS
                        : MUX_DIAG1_FIRST_FAULT_AFTER;
#endif
    if (capture != NULL) {
      analog_mux_fault_fill_observation(
          capture, &observation, &verdict, dma1_flags, dma2_flags,
          entry_cycle, first_gpio_pre_cycle, dma1_sts_entry,
          dma2_sts_entry);
      mux_dma_fault_capture_defer();
    }
    mux_dma_state.rejected_frames++;
#if HMK_MUX_DMA_ALLOW_ONE_STEP
    if (!analog_mux_phase_selection.accepted) {
      mux_dma_note_fault(fault);
    }
#else
    if (verdict.fault_reason != MUX_DMA_FAULT_NONE) {
      mux_dma_note_fault(fault);
    }
#endif
    analog_dma_error_count++;
    analog_fault_pending = true;
    (void)analog_mux_isr_exit(
        entry_cycle, entry_to_first_gpio_cycles,
        fault_pending_entry ? MUX_DMA_PHASE_PATH_SECONDARY_FAULT
                            : MUX_DMA_PHASE_PATH_FIRST_FAULT,
        analog_mux_additional_observation_attempts > 0u);
    return;
  }

  if (half_flag) {
    mux_dma_state.half_count++;
  } else {
    mux_dma_state.full_count++;
  }
  const volatile uint16_t *completed =
      &analog_mux_frames[half_flag ? 0u : 1u][0][0];
  ANALOG_MUX_PROFILE_MARK();
  mux_dma_stage_completed_half(completed);
  uint32_t post_flags = 0u;
  uint32_t guard_reason =
      analog_mux_publish_guard(start_serial_entry, &post_flags);
  const bool can_publish = mux_dma_can_publish(adc_initialized, half_flag);
  ANALOG_MUX_PROFILE_ELAPSED(MUX_DMA_PROFILE_T10_STAGE_PUBLISH);
  // B1.1 P1: first guard right after the staging copy (above); the
  // second guard runs at the commit point below, with no heavy
  // aggregation between it and the commit.  Aggregation is recorded
  // after the final outcome so counters match publish/fault.
publish_guard_fault:
  if (guard_reason != MUX_DMA_PHASE_REJECT_NONE) {
    // Discard the staging; nothing the reader references was touched.
    mux_dma_discard_staged();
    observation.post_copy = true;
    observation.post_ht = (post_flags & MUX_DMA_FLAGBIT_HT) != 0u;
    observation.post_tc = (post_flags & MUX_DMA_FLAGBIT_TC) != 0u;
    observation.post_adc_error =
        (post_flags & MUX_DMA_FLAGBIT_DTERR) != 0u;
    observation.post_gpio_error =
        (post_flags & MUX_DMA_FLAGBIT_GPIO_DTERR) != 0u;
    static mux_dma_verdict_t post_verdict;
    mux_dma_evaluate(&observation, &post_verdict);
    analog_mux_phase_selection.accepted = false;
    analog_mux_phase_selection.reject_reason = guard_reason;
    analog_mux_phase_selection.global_reject = true;
    note.legacy_known = true;
    note.legacy_accepted = false;
    note.outcome_fault = true;
    note.legacy_verdict = &post_verdict;
#if HMK_MUX_DMA_USB_DIAG
    analog_diag1_pending.publish_outcome =
        MUX_DIAG1_OUTCOME_GUARD_FAULT;
    // The guard verdict replaces the legacy verdict for this
    // ISR's evidence.
    analog_diag1_pending.old_fault_reason = post_verdict.fault_reason;
    analog_diag1_pending.old_detail_reason = post_verdict.detail_reason;
    analog_diag1_pending.old_fail_mask = post_verdict.fail_mask;
#endif
    ANALOG_MUX_NOTE_COMPARISON(&note);
    uint32_t fault;
    uint32_t detail;
    uint32_t fail_mask;
#if HMK_MUX_DMA_ALLOW_ONE_STEP
    mux_dma_phase_fault_mapping(&analog_mux_phase_selection, &fault,
                                &detail, &fail_mask);
    if (post_verdict.fault_reason == MUX_DMA_FAULT_NONE &&
        guard_reason == MUX_DMA_PHASE_REJECT_ROUTE_STOPPED) {
      // Route/serial change has no legacy post-copy equivalent.
      fault = MUX_DMA_FAULT_BOTH_FLAGS;
    }
#else
    fault = post_verdict.fault_reason;
    detail = post_verdict.detail_reason;
    fail_mask = post_verdict.fail_mask;
#endif
    mux_dma_fault_capture_t *capture = analog_mux_fault_begin(
        MUX_DMA_FAULT_SOURCE_DMA1_ISR, MUX_DMA_FAULT_STAGE_COPY, fault,
        detail, fail_mask, true, entry_cycle, board_cycle_count(), true);
#if HMK_MUX_DMA_USB_DIAG
    analog_diag1_pending.first_fault_relation =
        capture != NULL ? MUX_DIAG1_FIRST_FAULT_THIS
                        : MUX_DIAG1_FIRST_FAULT_AFTER;
#endif
    if (capture != NULL) {
      analog_mux_fault_fill_observation(
          capture, &observation, &post_verdict, dma1_flags, dma2_flags,
          entry_cycle, first_gpio_pre_cycle, dma1_sts_entry,
          dma2_sts_entry);
      capture->valid_flags |= MUX_DMA_CAPTURE_VALID_POST_COPY_FLAGS |
                              MUX_DMA_CAPTURE_VALID_AT_DETECT |
                              MUX_DMA_CAPTURE_VALID_DMA2_AT_DETECT;
      capture->post_copy_flags = post_flags;
      capture->adc_remaining_at_detect =
          dma_data_number_get(DMA1_CHANNEL1);
      capture->dma2_remaining_at_detect =
          dma_data_number_get(DMA2_CHANNEL1);
      capture->odt_at_detect = (GPIOC->odt >> 1u) & 7u;
      capture->tmr_counter_at_detect = TMR2->cval;
      mux_dma_fault_capture_defer();
    }
    mux_dma_state.rejected_frames++;
    mux_dma_note_fault(fault);
    analog_dma_error_count++;
    analog_fault_pending = true;
    (void)analog_mux_isr_exit(
        entry_cycle, entry_to_first_gpio_cycles,
        MUX_DMA_PHASE_PATH_SECONDARY_FAULT,
        analog_mux_additional_observation_attempts > 0u);
    return;
  }

  // Prev-good values from the selected attempt in B2, from the legacy
  // judgement inputs in B1 (unchanged semantics there).
  uint32_t publish_adc_remaining = adc_remaining;
  uint32_t publish_gpio_normalized = verdict.gpio_normalized;
#if HMK_MUX_DMA_ALLOW_ONE_STEP
  if (analog_mux_phase_selection.selected_valid) {
    const mux_dma_phase_attempt_t *selected =
        &analog_mux_phase_scratch
             [analog_mux_phase_selection.selected_attempt];
    publish_adc_remaining = selected->adc_after;
    publish_gpio_normalized = selected->gpio_after;
    pins = selected->odt;
    timer_count = selected->cnt_after;
  }
#endif
  if (can_publish) {
    guard_reason = analog_mux_publish_guard(start_serial_entry, &post_flags);
    if (guard_reason != MUX_DMA_PHASE_REJECT_NONE) {
      goto publish_guard_fault;
    }
  }
  mux_dma_state.expect_half = !half_flag;
  // On startup the first valid half only primes the order check.
  // The first full completion proves both halves have been checked.
  if (!can_publish) {
    mux_dma_discard_staged();
#if HMK_MUX_DMA_USB_DIAG
    analog_diag1_pending.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
#endif
    analog_mux_initial_ht_held_count++;
    analog_mux_initial_ht_held = true;
    analog_mux_prev_good_prepare(entry_cycle, half_flag, progressed,
                                 publish_adc_remaining,
                                 publish_gpio_normalized, pins,
                                 timer_count, attempt_count);
    ANALOG_MUX_NOTE_COMPARISON(&note);
    analog_mux_prev_good_set_isr_cycles(analog_mux_isr_exit(
        entry_cycle, entry_to_first_gpio_cycles,
        MUX_DMA_PHASE_PATH_INITIAL_HT_HELD,
        analog_mux_additional_observation_attempts > 0u));
    return;
  }
  // Actual publish ground, distinct from the comparison
  // classification: B1.1 publishes on the legacy judgement
  // (LEGACY) even when the comparison selected a candidate, so
  // no adopted counter moves there.  B2 derives the route from
  // the accepted selection under the independent allow flags; an
  // invalid route is refused here into the existing fault path.
  const mux_dma_publish_route_t publish_route =
      mux_dma_publish_route_decide(
          !HMK_MUX_DMA_ALLOW_ONE_STEP, &analog_mux_phase_selection,
          HMK_MUX_DMA_ALLOW_ONE_STEP != 0,
          HMK_MUX_DMA_ALLOW_STEP0_COMPLETE != 0);
  ANALOG_MUX_PROFILE_MARK();
  const bool committed = mux_dma_commit_staged(
      publish_route, analog_mux_store_staged_frame, NULL);
  ANALOG_MUX_PROFILE_ELAPSED(MUX_DMA_PROFILE_T10_STAGE_PUBLISH);
  if (!committed) {
    // Staging was lost between guard and commit: fault, no partial
    // reader update, no generation or published increment.
    mux_dma_state.rejected_frames++;
    mux_dma_note_fault(MUX_DMA_FAULT_BOTH_FLAGS);
    analog_dma_error_count++;
    analog_fault_pending = true;
    note.outcome_fault = true;
    note.legacy_accepted = false;
#if HMK_MUX_DMA_USB_DIAG
    analog_diag1_pending.publish_outcome =
        MUX_DIAG1_OUTCOME_COMMIT_FAIL;
#endif
    ANALOG_MUX_NOTE_COMPARISON(&note);
    (void)analog_mux_isr_exit(
        entry_cycle, entry_to_first_gpio_cycles,
        MUX_DMA_PHASE_PATH_SECONDARY_FAULT,
        analog_mux_additional_observation_attempts > 0u);
    return;
  }
#if HMK_MUX_DMA_USB_DIAG
  analog_diag1_pending.publish_outcome = MUX_DIAG1_OUTCOME_PUBLISHED;
#endif
  ANALOG_MUX_NOTE_COMPARISON(&note);
  adc_initialized = true;
  analog_mux_initial_ht_held = false;
  // Previous-state preparation before profile aggregation/exit
  // sampling (Fix1 F2); only storing the exit time remains after.
  analog_mux_prev_good_prepare(entry_cycle, half_flag, progressed,
                               publish_adc_remaining,
                               publish_gpio_normalized, pins, timer_count,
                               attempt_count);
  analog_mux_prev_phase_update(half_flag);
  const uint32_t elapsed = analog_mux_isr_exit(
      entry_cycle, entry_to_first_gpio_cycles,
      MUX_DMA_PHASE_PATH_NORMAL_PUBLISH,
      analog_mux_additional_observation_attempts > 0u);
  if (elapsed > mux_dma_state.max_isr_cycles) {
    mux_dma_state.max_isr_cycles = elapsed;
  }
  analog_mux_prev_good_set_isr_cycles(elapsed);
}

void DMA2_Channel1_IRQHandler(void) {
  const uint32_t entry_cycle = board_cycle_count();
  // Capture every flag and counter before clearing anything: one sts
  // read per controller.
  const uint32_t dma2_sts_entry = DMA2->sts;
  const bool dterr =
      (dma2_sts_entry & ANALOG_DMA2_STS_BIT(DMA2_DTERR1_FLAG)) != 0u;
  if (dterr) {
    const bool hdt =
        (dma2_sts_entry & ANALOG_DMA2_STS_BIT(DMA2_HDT1_FLAG)) != 0u;
    const bool fdt =
        (dma2_sts_entry & ANALOG_DMA2_STS_BIT(DMA2_FDT1_FLAG)) != 0u;
    const uint32_t dma2_remaining = dma_data_number_get(DMA2_CHANNEL1);
    const uint32_t dma1_sts_entry = DMA1->sts;
    const bool dma1_ht = (dma1_sts_entry & DMA1_HDT1_FLAG) != 0u;
    const bool dma1_tc = (dma1_sts_entry & DMA1_FDT1_FLAG) != 0u;
    const bool dma1_dterr = (dma1_sts_entry & DMA1_DTERR1_FLAG) != 0u;
    const uint32_t adc_remaining = dma_data_number_get(DMA1_CHANNEL1);
    const uint32_t odt = (GPIOC->odt >> 1u) & 7u;
    const uint32_t timer_count = TMR2->cval;
    mux_dma_fault_capture_t *capture = analog_mux_fault_begin(
        MUX_DMA_FAULT_SOURCE_DMA2_ISR, MUX_DMA_FAULT_STAGE_DMA2_ERROR,
        MUX_DMA_FAULT_GPIO_DMA_ERROR, MUX_DMA_DETAIL_DMA2_ERROR,
        MUX_DMA_FAIL_DMA2_DTERR |
            (dma1_dterr ? MUX_DMA_FAIL_DMA1_DTERR : 0u),
        true, entry_cycle, board_cycle_count(), true);
    if (capture != NULL) {
      capture->valid_flags |= MUX_DMA_CAPTURE_VALID_EXPECT |
                              MUX_DMA_CAPTURE_VALID_DMA1_FLAGS |
                              MUX_DMA_CAPTURE_VALID_ADC_REMAINING |
                              MUX_DMA_CAPTURE_VALID_ADC_AT_DETECT |
                              MUX_DMA_CAPTURE_VALID_DMA2_FLAGS |
                              MUX_DMA_CAPTURE_VALID_ATTEMPTS |
                              MUX_DMA_CAPTURE_VALID_GPIO_RAW |
                              MUX_DMA_CAPTURE_VALID_ODT_FINAL |
                              MUX_DMA_CAPTURE_VALID_CNT_FINAL |
                              MUX_DMA_CAPTURE_VALID_PERIOD |
                              MUX_DMA_CAPTURE_VALID_DMA2_AT_DETECT |
                              MUX_DMA_CAPTURE_VALID_ODT_CNT_AT_DETECT |
                              MUX_DMA_CAPTURE_VALID_HW_JUDGEMENT;
      capture->expect_half = mux_dma_state.expect_half ? 1u : 0u;
      capture->expected_boundary = mux_dma_state.expect_half
                                       ? MUX_DMA_HALF_HALFWORDS
                                       : MUX_DMA_FRAME_HALFWORDS;
      capture->dma1_flags = (dma1_ht ? MUX_DMA_FLAGBIT_HT : 0u) |
                            (dma1_tc ? MUX_DMA_FLAGBIT_TC : 0u) |
                            (dma1_dterr ? MUX_DMA_FLAGBIT_DTERR : 0u);
      capture->adc_remaining = adc_remaining;
      capture->adc_remaining_at_detect = adc_remaining;
      capture->dma2_flags = (hdt ? MUX_DMA_FLAGBIT_HT : 0u) |
                            (fdt ? MUX_DMA_FLAGBIT_TC : 0u) |
                            MUX_DMA_FLAGBIT_DTERR;
      capture->attempt_count = 0u;
      capture->gpio_remaining_raw = dma2_remaining;
      capture->dma2_remaining_at_detect = dma2_remaining;
      capture->odt_final = odt;
      capture->odt_at_detect = odt;
      capture->timer_count_final = timer_count;
      capture->tmr_counter_at_detect = timer_count;
      capture->period_n = analog_mux_period_n;
      capture->compare_k = analog_mux_compare_k;
      capture->dma1_sts_entry = dma1_sts_entry;
      capture->dma2_sts_entry = dma2_sts_entry;
      capture->dma1_sts_at_judgement = DMA1->sts;
      capture->dma2_sts_at_judgement = DMA2->sts;
      capture->adc_sts_at_judgement = ADC1->sts;
      capture->tmr_iden_at_judgement = TMR2->iden;
      capture->tmr_ists_at_judgement = TMR2->ists;
      capture->tmr_ctrl1_at_judgement = TMR2->ctrl1;
      capture->adc_ctrl2_at_judgement = ADC1->ctrl2;
      capture->tmr_dma_request_enabled =
          (capture->tmr_iden_at_judgement & (1u << 8u)) != 0u ? 1u : 0u;
      capture->adc_trigger_enabled =
          (capture->adc_ctrl2_at_judgement & (1u << 20u)) != 0u ? 1u : 0u;
      mux_dma_fault_capture_defer();
    }
    dma_flag_clear(DMA2_DTERR1_FLAG);
    dma_flag_clear(DMA2_FDT1_FLAG);
    dma_flag_clear(DMA2_HDT1_FLAG);
    dma_flag_clear(DMA2_GL1_FLAG);
    mux_dma_state.gpio_dma_error_count++;
    mux_dma_note_fault(MUX_DMA_FAULT_GPIO_DMA_ERROR);
    analog_dma_error_count++;
    analog_fault_pending = true;
  }
}
#endif // HMK_ADC_MUX_TIMER_DMA


void DMA1_Channel1_IRQHandler(void) {
#if HMK_ADC_CLOCK_AUDIT
  // C0 has one ADC DMA interrupt per step. Count actual entries.
  mux_dma_state.irq_entries++;
#endif
#if HMK_ADC_MUX_TIMER_DMA
  if (analog_mux_active) {
    analog_mux_dma_isr();
#if HMK_MUX_DIAG1_POST_A2
    // Fix7 F7-5 a3: common point after every
    // analog_mux_dma_isr return path (judgement fault,
    // guard fault, HT held, commit fail, normal publish)
    // and its caller-tail stores, as close to the handler
    // return as a common point allows.  Post-a3 save /
    // epilogue / hardware exception return stay unmeasured.
    mux_diag1_post_a2_finish(board_cycle_count());
#endif
    return;
  }
#endif
#if HMK_SCAN_PROFILE
  const uint32_t profile_start_cycle = scan_profile_isr_enter();
#endif
#if ANALOG_PHASE2_FAULT_HANDLING
  if (dma_interrupt_flag_get(DMA1_DTERR1_FLAG) == SET) {
    dma_flag_clear(DMA1_DTERR1_FLAG);
    dma_flag_clear(DMA1_FDT1_FLAG);
    analog_dma_error_count++;
    analog_fault_pending = true;
#if HMK_SCAN_LITE_IRQ
    scan_lite_dma_anomaly();
#endif
#if HMK_SCAN_PROFILE
    scan_profile_dma_isr_exit(profile_start_cycle,
                              SCAN_PROFILE_DMA_IRQ_ERROR);
#endif
    return;
  }
#endif
  if (dma_interrupt_flag_get(DMA1_FDT1_FLAG) == SET) {
    // Clear the DMA transfer complete flag
    dma_flag_clear(DMA1_FDT1_FLAG);

#if MATRIX_16K_TIMING_HISTOGRAM
    // 63 is coprime with the 8 mux steps, so thinning rotates across all
    // channels instead of aliasing every sample onto one phase.  The Lite
    // build shares this exact decision and start timestamp; the measured
    // interval runs from here (after the FDT flag clear) to the histogram
    // record below, so it excludes exception entry/exit and the flag check.
#if HMK_SCAN_LITE_IRQ
    const bool measure =
        scan_lite_dma_sample_due(&analog_dma_isr_thin_counter);
#else
    const bool measure = ((++analog_dma_isr_thin_counter % 63u) == 0u);
#endif
    const uint32_t start = measure ? board_cycle_count() : 0u;
#endif

    uint8_t mux_channel = 0;
#if ADC_NUM_MUX_INPUTS > 0
    mux_channel = current_mux_channel;
#endif
#if ADC_NUM_MUX_INPUTS > 0 && ANALOG_MUX_OVERLAP_STORE
    // Snapshot all seven samples before arming the next conversion.
    // Unlike the TMR6 ISR, TMR2 can trigger ADC while this ISR is running.
    const uint8_t completed_channel = mux_channel;
    uint16_t samples_copy[ADC_NUM_MUX_INPUTS + ADC_NUM_RAW_INPUTS];
    for (uint32_t i = 0;
         i < (uint32_t)(ADC_NUM_MUX_INPUTS + ADC_NUM_RAW_INPUTS); i++) {
      samples_copy[i] = adc_buffer[i];
    }

    current_mux_channel =
        (current_mux_channel + 1) & ((1 << ADC_NUM_MUX_SELECT_PINS) - 1);
    const bool full_scan_wrapped = (current_mux_channel == 0u);
    uint32_t completion_cycle = 0u;
    if (full_scan_wrapped) {
      completion_cycle = board_cycle_count();
    }

    analog_mux_select_channel(current_mux_channel);
    analog_apply_pending_mux_delay();
#if HMK_ADC_HW_TRIGGER
    if (analog_hw_active) {
      if (!analog_fault_pending) {
        tmr_counter_value_set(TMR2, 0u);
        tmr_counter_enable(TMR2, TRUE);
      }
    } else
#endif
    {
      tmr_counter_enable(TMR6, TRUE);
    }

    analog_scan_store_samples(samples_copy, completed_channel);
    analog_note_mux_step();
    if (full_scan_wrapped) {
      analog_record_full_scan_cycle(completion_cycle);
      analog_scan_record_full_scan_generation();
#if HMK_ADC_CLOCK_AUDIT
      mux_dma_note_published();
#endif
    }
#else
    analog_scan_store_samples(adc_buffer, mux_channel);
#if ADC_NUM_MUX_INPUTS > 0
    current_mux_channel =
        (current_mux_channel + 1) & ((1 << ADC_NUM_MUX_SELECT_PINS) - 1);
    // We initialize all the ADC values when we have gone through all the
    // multiplexer input channels.
    analog_note_mux_step();
    if (current_mux_channel == 0u) {
      analog_record_full_scan_cycle(board_cycle_count());
      analog_scan_record_full_scan_generation();
    }

    // Set the multiplexer select pins
    analog_mux_select_channel(current_mux_channel);

    // Delay to allow the multiplexer outputs to settle
    analog_apply_pending_mux_delay();
#if HMK_ADC_HW_TRIGGER
    if (analog_hw_active) {
      if (!analog_fault_pending) {
        tmr_counter_value_set(TMR2, 0u);
        tmr_counter_enable(TMR2, TRUE);
      }
    } else
#endif
    {
      tmr_counter_enable(TMR6, TRUE);
    }
#else
    // We initialize all the ADC values when we have read all the raw input.
    adc_initialized = true;
    analog_scan_record_full_scan_generation();
    // Immediately start the next conversion
    adc_ordinary_software_trigger_enable(ADC1, TRUE);
#endif
#endif

#if MATRIX_16K_TIMING_HISTOGRAM
    if (measure) {
      const uint32_t elapsed_cycles = board_cycle_count() - start;
      scan_timing_histogram_record(&analog_scan_diagnostics.dma_isr_histogram,
                                   elapsed_cycles);
#if HMK_SCAN_LITE_IRQ
      // mux_channel is the step that just completed (captured before the
      // channel advanced).  Only sampled completions reach this call; the
      // non-sampled path gains no clock read, call or 64-bit add.
      scan_lite_dma_sample(mux_channel, elapsed_cycles);
#endif
    }
#endif
#if HMK_SCAN_PROFILE
    scan_profile_dma_isr_exit(profile_start_cycle,
                              SCAN_PROFILE_DMA_IRQ_NORMAL);
#endif
  }
#if HMK_SCAN_PROFILE
  else {
    scan_profile_dma_isr_exit(profile_start_cycle,
                              SCAN_PROFILE_DMA_IRQ_OTHER);
  }
#endif
}

#if ADC_NUM_MUX_INPUTS > 0
void TMR6_GLOBAL_IRQHandler(void) {
#if HMK_SCAN_PROFILE
  const uint32_t profile_start_cycle = scan_profile_isr_enter();
#endif
  if (tmr_interrupt_flag_get(TMR6, TMR_OVF_INT) == SET) {
    // Clear the timer overflow flag
    tmr_flag_clear(TMR6, TMR_OVF_INT);
#if MATRIX_16K_TIMING_HISTOGRAM
    const bool measure = ((++analog_timer_isr_thin_counter & 63u) == 0u);
    const uint32_t start = measure ? board_cycle_count() : 0u;
#endif
    // Disable the timer to stop the delay
    tmr_counter_enable(TMR6, FALSE);
    // Start the next conversion
    adc_ordinary_software_trigger_enable(ADC1, TRUE);
#if MATRIX_16K_TIMING_HISTOGRAM
    if (measure) {
      scan_timing_histogram_record(&analog_scan_diagnostics.timer_isr_histogram,
                                   board_cycle_count() - start);
    }
#endif
  }
#if HMK_SCAN_PROFILE
  scan_profile_timer_isr_exit(profile_start_cycle);
#endif
}
#endif

#endif
