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
static uint16_t analog_mux_staging[MUX_DMA_STEPS][MUX_DMA_LANES];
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
#endif
static analog_scan_diagnostics_t analog_scan_diagnostics;
static volatile uint16_t analog_mux_sample_delay_us = ADC_SAMPLE_DELAY_DEFAULT;
#if MATRIX_16K_TIMING_HISTOGRAM
static uint32_t analog_dma_isr_thin_counter;
static uint32_t analog_timer_isr_thin_counter;
#endif

#if ADC_NUM_MUX_INPUTS > 0
static volatile bool analog_mux_delay_reconfigure_pending = false;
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
    return;
  }
#endif
  analog_program_mux_delay_timer();
  analog_mux_delay_reconfigure_pending = false;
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
static uint32_t *analog_mux_fault_begin(uint32_t source, uint32_t stage,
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
// Begin the first-fault record with the common context.  Returns NULL
// when a record already exists; count_secondary distinguishes a new
// fault episode (counted) from a consequence of the recorded fault
// such as the fallback that follows it (not counted again).
static uint32_t *analog_mux_fault_begin(uint32_t source, uint32_t stage,
                                        uint32_t reason, uint32_t detail,
                                        uint32_t fail_mask, bool entry_valid,
                                        uint32_t entry_cycle,
                                        uint32_t detect_cycle,
                                        bool count_secondary) {
  if (!count_secondary &&
      mux_dma_fault_record_state() != MUX_DMA_FAULT_STATE_EMPTY) {
    return NULL;
  }
  uint32_t *fields = mux_dma_fault_reserve();
  if (fields == NULL) {
    return NULL;
  }
  mux_dma_fault_set(fields, MUX_DMA_FF_SOURCE, source);
  mux_dma_fault_set(fields, MUX_DMA_FF_STAGE, stage);
  mux_dma_fault_set(fields, MUX_DMA_FF_FAULT_REASON, reason);
  mux_dma_fault_set(fields, MUX_DMA_FF_DETAIL_REASON, detail);
  mux_dma_fault_set(fields, MUX_DMA_FF_FAIL_MASK, fail_mask);
  mux_dma_fault_set(fields, MUX_DMA_FF_UPTIME_MS, timer_read());
  if (entry_valid) {
    mux_dma_fault_set(fields, MUX_DMA_FF_ISR_ENTRY_CYCLE, entry_cycle);
  }
  mux_dma_fault_set(fields, MUX_DMA_FF_DETECT_CYCLE, detect_cycle);
  if (analog_prev_good_valid) {
    mux_dma_fault_set(fields, MUX_DMA_FF_PREV_GOOD_ENTRY_CYCLE,
                      analog_prev_good_entry_cycle);
    if (entry_valid) {
      // Unsigned subtraction: correct across one 32-bit cycle wrap.
      mux_dma_fault_set(fields, MUX_DMA_FF_ENTRY_DELTA_CYCLES,
                        entry_cycle - analog_prev_good_entry_cycle);
    }
    mux_dma_fault_set(fields, MUX_DMA_FF_PREV_GOOD_ISR_CYCLES,
                      analog_prev_good_isr_cycles);
    mux_dma_fault_set(fields, MUX_DMA_FF_PREV_GOOD_FLAGS,
                      analog_prev_good_flags);
    mux_dma_fault_set(fields, MUX_DMA_FF_PREV_GOOD_ADC_REMAINING,
                      analog_prev_good_adc_remaining);
    mux_dma_fault_set(fields, MUX_DMA_FF_PREV_GOOD_GPIO_REMAINING,
                      analog_prev_good_gpio_remaining);
    mux_dma_fault_set(fields, MUX_DMA_FF_PREV_GOOD_ODT,
                      analog_prev_good_odt);
    mux_dma_fault_set(fields, MUX_DMA_FF_PREV_GOOD_TIMER_COUNT,
                      analog_prev_good_timer_count);
    mux_dma_fault_set(fields, MUX_DMA_FF_PREV_GOOD_PUBLISHED,
                      analog_prev_good_published);
  }
  mux_dma_fault_set(fields, MUX_DMA_FF_ADC_START_PATH_AT_FAULT,
                    analog_adc_start_path);
  mux_dma_fault_set(fields, MUX_DMA_FF_START_SERIAL,
                    analog_mux_start_serial);
  mux_dma_fault_set(fields, MUX_DMA_FF_DELAY_RECONFIG_COUNT,
                    analog_mux_delay_reconfig_count);
  mux_dma_fault_set(fields, MUX_DMA_FF_INITIAL_HT_HELD_COUNT,
                    analog_mux_initial_ht_held_count);
  mux_dma_fault_set(fields, MUX_DMA_FF_DELAY_RECONFIG_PENDING,
                    analog_mux_delay_reconfigure_pending ? 1u : 0u);
  mux_dma_fault_set(fields, MUX_DMA_FF_FAULT_PENDING_AT_DETECT,
                    analog_fault_pending ? 1u : 0u);
  mux_dma_fault_set(fields, MUX_DMA_FF_ADC_INITIALIZED_AT_FAULT,
                    adc_initialized ? 1u : 0u);
#if HMK_ADC_MUX_TIMER_DMA
  mux_dma_fault_set(fields, MUX_DMA_FF_MUX_ACTIVE_AT_FAULT,
                    analog_mux_active ? 1u : 0u);
  mux_dma_fault_set(fields, MUX_DMA_FF_FIRST_HT_PENDING,
                    adc_initialized ? 0u : 1u);
#else
  mux_dma_fault_set(fields, MUX_DMA_FF_MUX_ACTIVE_AT_FAULT, 0u);
#endif
  mux_dma_fault_set(fields, MUX_DMA_FF_FULL_SCAN_GENERATION,
                    analog_scan_get_full_scan_generation());
  mux_dma_fault_set(fields, MUX_DMA_FF_REQUESTED_DELAY_US,
                    analog_mux_sample_delay_us);
  mux_dma_fault_set(fields, MUX_DMA_FF_CCTRL_AT_FAULT, ADCCOM->cctrl);
  return fields;
}

// Capture a fault outside the DMA ISRs.  read_hw must only be true while
// the DMA/timer registers still hold the fault-time state (i.e. before
// analog_phase2_stop() or any flag clear); the values are stored raw.
static void analog_mux_fault_capture_simple(uint32_t source, uint32_t stage,
                                            uint32_t reason, uint32_t detail,
                                            uint32_t fail_mask, bool read_hw,
                                            bool count_secondary) {
  uint32_t *fields = analog_mux_fault_begin(
      source, stage, reason, detail, fail_mask, false, 0u,
      board_cycle_count(), count_secondary);
  if (fields == NULL) {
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
    mux_dma_fault_set(fields, MUX_DMA_FF_DMA1_FLAGS, dma1_flags);
    const uint32_t adc_remaining = dma_data_number_get(DMA1_CHANNEL1);
    mux_dma_fault_set(fields, MUX_DMA_FF_ADC_DMA_REMAINING, adc_remaining);
    mux_dma_fault_set(fields, MUX_DMA_FF_ADC_REMAINING_AT_DETECT,
                      adc_remaining);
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
      mux_dma_fault_set(fields, MUX_DMA_FF_DMA2_FLAGS, dma2_flags);
      mux_dma_fault_set(fields, MUX_DMA_FF_DMA2_REMAINING_AT_DETECT,
                        dma_data_number_get(DMA2_CHANNEL1));
      mux_dma_fault_set(fields, MUX_DMA_FF_ODT_AT_DETECT,
                        (GPIOC->odt >> 1u) & 7u);
      mux_dma_fault_set(fields, MUX_DMA_FF_TMR_COUNTER_AT_DETECT,
                        TMR2->cval);
    }
#endif
  }
  mux_dma_fault_publish(fields);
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
  analog_mux_start_serial++;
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
        uint32_t *fault_fields = analog_mux_fault_begin(
            MUX_DMA_FAULT_SOURCE_STARTUP, MUX_DMA_FAULT_STAGE_STARTUP_TIMING,
            MUX_DMA_FAULT_STARTUP, MUX_DMA_DETAIL_STARTUP,
            MUX_DMA_FAIL_STARTUP, false, 0u, board_cycle_count(), true);
        if (fault_fields != NULL) {
          mux_dma_fault_set(fault_fields, MUX_DMA_FF_TMR_PERIOD_N, 0u);
          mux_dma_fault_set(fault_fields, MUX_DMA_FF_TMR_COMPARE_K, 0u);
          mux_dma_fault_publish(fault_fields);
        }
        mux_dma_note_fault(MUX_DMA_FAULT_STARTUP);
        return false;
      }
      analog_mux_period_n = period_n;
      analog_mux_compare_k = compare_k;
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
    analog_mux_delay_reconfig_count++;
    analog_phase2_stop();
    analog_mux_sample_delay_us = delay_us;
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
    uint32_t *fault_fields = analog_mux_fault_begin(
        MUX_DMA_FAULT_SOURCE_ANALOG_TASK, MUX_DMA_FAULT_STAGE_TIMEOUT,
        MUX_DMA_FAULT_TIMEOUT, MUX_DMA_DETAIL_TIMEOUT_STALL,
        MUX_DMA_FAIL_TIMEOUT, false, 0u, board_cycle_count(), true);
    if (fault_fields != NULL) {
      mux_dma_fault_set(fault_fields, MUX_DMA_FF_STALL_THRESHOLD_MS, 50u);
      mux_dma_fault_set(fault_fields, MUX_DMA_FF_GENERATION_AGE_MS,
                        (uint32_t)(now - analog_last_generation_ms));
#if HMK_ADC_MUX_TIMER_DMA
      mux_dma_fault_set(fault_fields, MUX_DMA_FF_EXPECT_HALF,
                        mux_dma_state.expect_half ? 1u : 0u);
      mux_dma_fault_set(fault_fields, MUX_DMA_FF_EXPECTED_BOUNDARY,
                        mux_dma_state.expect_half
                            ? MUX_DMA_HALF_HALFWORDS
                            : MUX_DMA_FRAME_HALFWORDS);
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
      mux_dma_fault_set(fault_fields, MUX_DMA_FF_DMA1_FLAGS, dma1_flags);
      const uint32_t adc_remaining = dma_data_number_get(DMA1_CHANNEL1);
      mux_dma_fault_set(fault_fields, MUX_DMA_FF_ADC_DMA_REMAINING,
                        adc_remaining);
      mux_dma_fault_set(fault_fields, MUX_DMA_FF_ADC_REMAINING_AT_DETECT,
                        adc_remaining);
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
        mux_dma_fault_set(fault_fields, MUX_DMA_FF_DMA2_FLAGS, dma2_flags);
        mux_dma_fault_set(fault_fields, MUX_DMA_FF_DMA2_REMAINING_AT_DETECT,
                          dma_data_number_get(DMA2_CHANNEL1));
        mux_dma_fault_set(fault_fields, MUX_DMA_FF_ODT_AT_DETECT,
                          (GPIOC->odt >> 1u) & 7u);
        mux_dma_fault_set(fault_fields, MUX_DMA_FF_TMR_COUNTER_AT_DETECT,
                          TMR2->cval);
      }
#endif
      mux_dma_fault_publish(fault_fields);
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
// Fill the observation fields of a reserved fault record from one DMA1
// judgement.  Raw attempt values are stored exactly as read; nothing is
// re-read or overwritten after the verdict.
static void analog_mux_fault_fill_observation(
    uint32_t *fields, const mux_dma_observation_t *observation,
    const mux_dma_verdict_t *verdict, uint32_t dma1_flags,
    uint32_t dma2_flags) {
  mux_dma_fault_set(fields, MUX_DMA_FF_EXPECT_HALF,
                    observation->expected_half ? 1u : 0u);
  mux_dma_fault_set(fields, MUX_DMA_FF_EXPECTED_BOUNDARY,
                    (observation->half_flag && !observation->full_flag)
                        ? MUX_DMA_HALF_HALFWORDS
                        : ((observation->full_flag && !observation->half_flag)
                               ? MUX_DMA_FRAME_HALFWORDS
                               : (observation->expected_half
                                      ? MUX_DMA_HALF_HALFWORDS
                                      : MUX_DMA_FRAME_HALFWORDS)));
  mux_dma_fault_set(fields, MUX_DMA_FF_DMA1_FLAGS, dma1_flags);
  mux_dma_fault_set(fields, MUX_DMA_FF_ADC_DMA_REMAINING,
                    observation->adc_remaining);
  mux_dma_fault_set(fields, MUX_DMA_FF_DMA2_FLAGS, dma2_flags);
  mux_dma_fault_set(fields, MUX_DMA_FF_GPIO_ATTEMPT_COUNT,
                    observation->attempt_count);
  for (uint32_t i = 0u; i < observation->attempt_count && i < 3u; i++) {
    const mux_dma_attempt_t *attempt = &observation->attempts[i];
    const uint32_t base = MUX_DMA_FF_ATTEMPT0_BEFORE + i * 4u;
    mux_dma_fault_set(fields, base + 0u, attempt->before);
    mux_dma_fault_set(fields, base + 1u, attempt->after);
    mux_dma_fault_set(fields, base + 2u, attempt->odt);
    mux_dma_fault_set(fields, base + 3u, attempt->cnt);
  }
  if (observation->attempt_count > 0u) {
    const mux_dma_attempt_t *last =
        &observation->attempts[observation->attempt_count - 1u];
    // Raw final remaining before the legacy normalisation to 0.
    mux_dma_fault_set(fields, MUX_DMA_FF_GPIO_REMAINING_RAW, last->after);
    mux_dma_fault_set(fields, MUX_DMA_FF_ODT_FINAL, last->odt);
    mux_dma_fault_set(fields, MUX_DMA_FF_TIMER_COUNT_FINAL, last->cnt);
    mux_dma_fault_set(fields, MUX_DMA_FF_DMA2_REMAINING_AT_DETECT,
                      last->after);
    mux_dma_fault_set(fields, MUX_DMA_FF_ODT_AT_DETECT, last->odt);
    mux_dma_fault_set(fields, MUX_DMA_FF_TMR_COUNTER_AT_DETECT, last->cnt);
  }
  mux_dma_fault_set(fields, MUX_DMA_FF_GPIO_REMAINING_NORMALIZED,
                    verdict->gpio_normalized);
  mux_dma_fault_set(fields, MUX_DMA_FF_TMR_PERIOD_N, analog_mux_period_n);
  mux_dma_fault_set(fields, MUX_DMA_FF_TMR_COMPARE_K, analog_mux_compare_k);
}

// C1 block ISR: exclusive branch, the per-step MUX write / TMR2 restart /
// 7-sample copy below never runs on this route.  Each half/full completion
// is one full 8-step frame; only validated frames are published.
// C1.1 adds observation capture on the fault path only; the acceptance
// conditions, retry count and recovery are unchanged.
static void analog_mux_dma_isr(void) {
  const uint32_t start_cycle = board_cycle_count();
  mux_dma_state.irq_entries++;
  const bool error_flag = dma_interrupt_flag_get(DMA1_DTERR1_FLAG) == SET;
  const bool half_flag = dma_interrupt_flag_get(DMA1_HDT1_FLAG) == SET;
  const bool full_flag = dma_interrupt_flag_get(DMA1_FDT1_FLAG) == SET;
  const uint32_t adc_remaining = dma_data_number_get(DMA1_CHANNEL1);
  // DMA2 HDT is sticky even with its interrupt disabled. Require a new
  // midpoint crossing per frame; the same remaining count can recur.
  const bool progressed = dma_flag_get(DMA2_HDT1_FLAG) == SET;
  // Observation only: DMA2 FDT/DTERR are read (not cleared) so the fault
  // record can distinguish them; the DMA2 ISR still owns DTERR handling.
  // FDT is sticky and is not cleared per frame, so its recorded bit is
  // the flag state at judgement, not per-frame progress evidence.
  const bool gpio_fdt = dma_flag_get(DMA2_FDT1_FLAG) == SET;
  const bool gpio_error_at_judgement =
      dma_flag_get(DMA2_DTERR1_FLAG) == SET;
  dma_flag_clear(DMA2_HDT1_FLAG);
  mux_dma_observation_t observation;
  memset(&observation, 0, sizeof(observation));
  observation.error_flag = error_flag;
  observation.half_flag = half_flag;
  observation.full_flag = full_flag;
  observation.expected_half = mux_dma_state.expect_half;
  observation.progressed = progressed;
  observation.gpio_error = gpio_error_at_judgement;
  observation.adc_remaining = adc_remaining;
  observation.compare_k = analog_mux_compare_k;
  uint32_t pins = 0u;
  uint32_t timer_count = 0u;
  for (uint32_t retry = 0u; retry < 3u; retry++) {
    mux_dma_attempt_t *attempt = &observation.attempts[retry];
    attempt->before = dma_data_number_get(DMA2_CHANNEL1);
    pins = (GPIOC->odt >> 1u) & 7u;
    timer_count = TMR2->cval;
    attempt->after = dma_data_number_get(DMA2_CHANNEL1);
    attempt->odt = pins;
    attempt->cnt = timer_count;
    observation.attempt_count = retry + 1u;
    if (attempt->before == attempt->after &&
        mux_dma_phase_ok(progressed, attempt->after, pins, timer_count,
                         analog_mux_compare_k))
      break;
  }
  // Never acknowledge a new completion that arrived after the flag reads.
  if (error_flag)
    dma_flag_clear(DMA1_DTERR1_FLAG);
  if (half_flag)
    dma_flag_clear(DMA1_HDT1_FLAG);
  if (full_flag)
    dma_flag_clear(DMA1_FDT1_FLAG);

  mux_dma_verdict_t verdict;
  mux_dma_evaluate(&observation, &verdict);
  const uint32_t fault = verdict.fault_reason;
  if (fault != MUX_DMA_FAULT_NONE || analog_fault_pending) {
    // Capture before the fault counters move and before any stop/clear
    // in the main loop.  A pending-only rejection keeps the latched
    // reason; if no record exists yet this is still the first anomaly.
    const uint32_t dma1_flags =
        (half_flag ? MUX_DMA_FLAGBIT_HT : 0u) |
        (full_flag ? MUX_DMA_FLAGBIT_TC : 0u) |
        (error_flag ? MUX_DMA_FLAGBIT_DTERR : 0u);
    const uint32_t dma2_flags =
        (progressed ? MUX_DMA_FLAGBIT_HT : 0u) |
        (gpio_fdt ? MUX_DMA_FLAGBIT_TC : 0u) |
        (gpio_error_at_judgement ? MUX_DMA_FLAGBIT_DTERR : 0u);
    uint32_t fail_mask = verdict.fail_mask;
    if (analog_fault_pending) {
      fail_mask |= MUX_DMA_FAIL_FAULT_PENDING;
    }
    uint32_t *fields = analog_mux_fault_begin(
        MUX_DMA_FAULT_SOURCE_DMA1_ISR,
        fault != MUX_DMA_FAULT_NONE ? MUX_DMA_FAULT_STAGE_JUDGEMENT
                                    : MUX_DMA_FAULT_STAGE_PENDING,
        fault != MUX_DMA_FAULT_NONE ? fault : mux_dma_state.fault_reason,
        fault != MUX_DMA_FAULT_NONE ? verdict.detail_reason
                                    : MUX_DMA_DETAIL_FAULT_PENDING,
        fail_mask, true, start_cycle, board_cycle_count(), true);
    if (fields != NULL) {
      analog_mux_fault_fill_observation(fields, &observation, &verdict,
                                        dma1_flags, dma2_flags);
      mux_dma_fault_publish(fields);
    }
    mux_dma_state.rejected_frames++;
    if (fault != MUX_DMA_FAULT_NONE) {
      mux_dma_note_fault(fault);
    }
    analog_dma_error_count++;
    analog_fault_pending = true;
    return;
  }
  mux_dma_state.expect_half = !half_flag;
  if (half_flag) {
    mux_dma_state.half_count++;
  } else {
    mux_dma_state.full_count++;
  }
  const volatile uint16_t *completed =
      &analog_mux_frames[half_flag ? 0u : 1u][0][0];
  mux_dma_stage_frame(analog_mux_staging, completed);
  // Overwrite guard: if the next completion already landed while copying,
  // the staged frame may be torn; reject instead of publishing.
  const bool gpio_error = dma_flag_get(DMA2_DTERR1_FLAG) == SET;
  const bool adc_error = dma_interrupt_flag_get(DMA1_DTERR1_FLAG) == SET;
  const bool post_ht = dma_interrupt_flag_get(DMA1_HDT1_FLAG) == SET;
  const bool post_tc = dma_interrupt_flag_get(DMA1_FDT1_FLAG) == SET;
  if (gpio_error || adc_error || post_ht || post_tc) {
    observation.post_copy = true;
    observation.post_ht = post_ht;
    observation.post_tc = post_tc;
    observation.post_adc_error = adc_error;
    observation.post_gpio_error = gpio_error;
    mux_dma_verdict_t post_verdict;
    mux_dma_evaluate(&observation, &post_verdict);
    const uint32_t dma1_flags =
        (half_flag ? MUX_DMA_FLAGBIT_HT : 0u) |
        (full_flag ? MUX_DMA_FLAGBIT_TC : 0u) |
        (error_flag ? MUX_DMA_FLAGBIT_DTERR : 0u);
    const uint32_t dma2_flags =
        (progressed ? MUX_DMA_FLAGBIT_HT : 0u) |
        (gpio_fdt ? MUX_DMA_FLAGBIT_TC : 0u) |
        (gpio_error_at_judgement ? MUX_DMA_FLAGBIT_DTERR : 0u);
    uint32_t *fields = analog_mux_fault_begin(
        MUX_DMA_FAULT_SOURCE_DMA1_ISR, MUX_DMA_FAULT_STAGE_COPY,
        post_verdict.fault_reason, post_verdict.detail_reason,
        post_verdict.fail_mask, true, start_cycle, board_cycle_count(),
        true);
    if (fields != NULL) {
      analog_mux_fault_fill_observation(fields, &observation, &post_verdict,
                                        dma1_flags, dma2_flags);
      const uint32_t post_flags =
          (post_ht ? MUX_DMA_FLAGBIT_HT : 0u) |
          (post_tc ? MUX_DMA_FLAGBIT_TC : 0u) |
          (adc_error ? MUX_DMA_FLAGBIT_DTERR : 0u) |
          (gpio_error ? MUX_DMA_FLAGBIT_GPIO_DTERR : 0u);
      mux_dma_fault_set(fields, MUX_DMA_FF_POST_COPY_FLAGS, post_flags);
      // At-detect re-reads are separate fields; they never overwrite the
      // judgement values above.
      mux_dma_fault_set(fields, MUX_DMA_FF_ADC_REMAINING_AT_DETECT,
                        dma_data_number_get(DMA1_CHANNEL1));
      mux_dma_fault_set(fields, MUX_DMA_FF_DMA2_REMAINING_AT_DETECT,
                        dma_data_number_get(DMA2_CHANNEL1));
      mux_dma_fault_set(fields, MUX_DMA_FF_ODT_AT_DETECT,
                        (GPIOC->odt >> 1u) & 7u);
      mux_dma_fault_set(fields, MUX_DMA_FF_TMR_COUNTER_AT_DETECT,
                        TMR2->cval);
      mux_dma_fault_publish(fields);
    }
    mux_dma_state.rejected_frames++;
    mux_dma_note_fault(post_verdict.fault_reason);
    analog_dma_error_count++;
    analog_fault_pending = true;
    return;
  }
  // On startup the first valid half only primes the order check.
  // The first full completion proves both halves have been checked.
  if (!mux_dma_can_publish(adc_initialized, half_flag)) {
    analog_mux_initial_ht_held_count++;
    analog_prev_good_valid = true;
    analog_prev_good_entry_cycle = start_cycle;
    analog_prev_good_isr_cycles = board_cycle_count() - start_cycle;
    analog_prev_good_flags = MUX_DMA_PREV_GOOD_VALID |
                             (half_flag ? MUX_DMA_PREV_GOOD_HALF : 0u) |
                             (mux_dma_state.expect_half
                                  ? MUX_DMA_PREV_GOOD_EXPECT_HALF_AFTER
                                  : 0u) |
                             (progressed ? MUX_DMA_PREV_GOOD_PROGRESSED : 0u);
    analog_prev_good_adc_remaining = adc_remaining;
    analog_prev_good_gpio_remaining = verdict.gpio_normalized;
    analog_prev_good_odt = pins;
    analog_prev_good_timer_count = timer_count;
    analog_prev_good_published = mux_dma_state.published_generations;
    return;
  }
  for (uint32_t step = 0u; step < MUX_DMA_STEPS; step++) {
    analog_scan_store_samples(analog_mux_staging[step], (uint8_t)step);
  }
  analog_record_full_scan_cycle(board_cycle_count());
  analog_scan_record_full_scan_generation();
  mux_dma_state.published_generations++;
  adc_initialized = true;
  const uint32_t elapsed = board_cycle_count() - start_cycle;
  if (elapsed > mux_dma_state.max_isr_cycles) {
    mux_dma_state.max_isr_cycles = elapsed;
  }
  analog_prev_good_valid = true;
  analog_prev_good_entry_cycle = start_cycle;
  analog_prev_good_isr_cycles = elapsed;
  analog_prev_good_flags = MUX_DMA_PREV_GOOD_VALID |
                           (half_flag ? MUX_DMA_PREV_GOOD_HALF : 0u) |
                           (mux_dma_state.expect_half
                                ? MUX_DMA_PREV_GOOD_EXPECT_HALF_AFTER
                                : 0u) |
                           (progressed ? MUX_DMA_PREV_GOOD_PROGRESSED : 0u);
  analog_prev_good_adc_remaining = adc_remaining;
  analog_prev_good_gpio_remaining = verdict.gpio_normalized;
  analog_prev_good_odt = pins;
  analog_prev_good_timer_count = timer_count;
  analog_prev_good_published = mux_dma_state.published_generations;
}

void DMA2_Channel1_IRQHandler(void) {
  const uint32_t entry_cycle = board_cycle_count();
  // Capture every flag and counter before clearing anything.
  const bool dterr = dma_interrupt_flag_get(DMA2_DTERR1_FLAG) == SET;
  if (dterr) {
    const bool hdt = dma_flag_get(DMA2_HDT1_FLAG) == SET;
    const bool fdt = dma_flag_get(DMA2_FDT1_FLAG) == SET;
    const uint32_t dma2_remaining = dma_data_number_get(DMA2_CHANNEL1);
    const bool dma1_ht = dma_interrupt_flag_get(DMA1_HDT1_FLAG) == SET;
    const bool dma1_tc = dma_interrupt_flag_get(DMA1_FDT1_FLAG) == SET;
    const bool dma1_dterr =
        dma_interrupt_flag_get(DMA1_DTERR1_FLAG) == SET;
    const uint32_t adc_remaining = dma_data_number_get(DMA1_CHANNEL1);
    const uint32_t odt = (GPIOC->odt >> 1u) & 7u;
    const uint32_t timer_count = TMR2->cval;
    uint32_t *fields = analog_mux_fault_begin(
        MUX_DMA_FAULT_SOURCE_DMA2_ISR, MUX_DMA_FAULT_STAGE_DMA2_ERROR,
        MUX_DMA_FAULT_GPIO_DMA_ERROR, MUX_DMA_DETAIL_DMA2_ERROR,
        MUX_DMA_FAIL_DMA2_DTERR |
            (dma1_dterr ? MUX_DMA_FAIL_DMA1_DTERR : 0u),
        true, entry_cycle, board_cycle_count(), true);
    if (fields != NULL) {
      mux_dma_fault_set(fields, MUX_DMA_FF_EXPECT_HALF,
                        mux_dma_state.expect_half ? 1u : 0u);
      mux_dma_fault_set(fields, MUX_DMA_FF_EXPECTED_BOUNDARY,
                        mux_dma_state.expect_half
                            ? MUX_DMA_HALF_HALFWORDS
                            : MUX_DMA_FRAME_HALFWORDS);
      mux_dma_fault_set(fields, MUX_DMA_FF_DMA1_FLAGS,
                        (dma1_ht ? MUX_DMA_FLAGBIT_HT : 0u) |
                            (dma1_tc ? MUX_DMA_FLAGBIT_TC : 0u) |
                            (dma1_dterr ? MUX_DMA_FLAGBIT_DTERR : 0u));
      mux_dma_fault_set(fields, MUX_DMA_FF_ADC_DMA_REMAINING,
                        adc_remaining);
      mux_dma_fault_set(fields, MUX_DMA_FF_ADC_REMAINING_AT_DETECT,
                        adc_remaining);
      mux_dma_fault_set(fields, MUX_DMA_FF_DMA2_FLAGS,
                        (hdt ? MUX_DMA_FLAGBIT_HT : 0u) |
                            (fdt ? MUX_DMA_FLAGBIT_TC : 0u) |
                            MUX_DMA_FLAGBIT_DTERR);
      mux_dma_fault_set(fields, MUX_DMA_FF_GPIO_ATTEMPT_COUNT, 0u);
      mux_dma_fault_set(fields, MUX_DMA_FF_GPIO_REMAINING_RAW,
                        dma2_remaining);
      mux_dma_fault_set(fields, MUX_DMA_FF_DMA2_REMAINING_AT_DETECT,
                        dma2_remaining);
      mux_dma_fault_set(fields, MUX_DMA_FF_ODT_FINAL, odt);
      mux_dma_fault_set(fields, MUX_DMA_FF_ODT_AT_DETECT, odt);
      mux_dma_fault_set(fields, MUX_DMA_FF_TIMER_COUNT_FINAL, timer_count);
      mux_dma_fault_set(fields, MUX_DMA_FF_TMR_COUNTER_AT_DETECT,
                        timer_count);
      mux_dma_fault_set(fields, MUX_DMA_FF_TMR_PERIOD_N,
                        analog_mux_period_n);
      mux_dma_fault_set(fields, MUX_DMA_FF_TMR_COMPARE_K,
                        analog_mux_compare_k);
      mux_dma_fault_publish(fields);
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
      mux_dma_state.published_generations++;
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
