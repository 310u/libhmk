#pragma once

#include <stdbool.h>
#include <stdint.h>

// Phase 3-C diagnostics and MUX timer-DMA experiment.
//
// HMK_ADC_CLOCK_AUDIT (C0, _hw_dma_audit): existing per-step TMR2 HW-trigger
// route, but the ADC divider is set after adc_reset, read back and validated
// (<= 28 MHz and <= PCLK2) before any conversion starts, and the audit values
// are exposed on command 172.
// HMK_ADC_MUX_TIMER_DMA (C1, _hw_dma_mux): TMR2 overflow -> DMA2 CH1 writes
// GPIOC SCR ring words, TMR2 CH1 compare -> TRGOUT starts the ADC, ADC DMA
// collects 112 halfwords with half/full interrupts.  Raw 32 kHz / Actual
// 16 kHz are NOT guaranteed by this build; the initial period is the safe
// N=1944/K=540 at 216 MHz (Raw ~13.9 kHz).  C2 (_mux_fast) is not included.

#ifndef HMK_ADC_CLOCK_AUDIT
#define HMK_ADC_CLOCK_AUDIT 0
#endif
#ifndef HMK_ADC_MUX_TIMER_DMA
#define HMK_ADC_MUX_TIMER_DMA 0
#endif

#define HMK_MUX_DMA_ENABLED (HMK_ADC_CLOCK_AUDIT || HMK_ADC_MUX_TIMER_DMA)

#if HMK_ADC_MUX_TIMER_DMA && HMK_ADC_CLOCK_AUDIT
#error "C0 audit and C1 mux-dma are separate builds"
#endif
#if HMK_MUX_DMA_ENABLED && !defined(HMK_16K_EXPERIMENT_BOARD)
#error "Phase 3-C builds are mochiko40he experiment only"
#endif

#define MUX_DMA_MODE_AUDIT 0u
#define MUX_DMA_MODE_MUX 1u
#if HMK_ADC_MUX_TIMER_DMA
#define MUX_DMA_MODE MUX_DMA_MODE_MUX
#else
#define MUX_DMA_MODE MUX_DMA_MODE_AUDIT
#endif

#define MUX_DMA_STEPS 8u
#define MUX_DMA_LANES 7u
#define MUX_DMA_HALF_HALFWORDS 56u
#define MUX_DMA_FRAME_HALFWORDS 112u

// Fault reasons (also reported in the snapshot).
#define MUX_DMA_FAULT_NONE 0u
#define MUX_DMA_FAULT_CLOCK_REJECTED 1u
#define MUX_DMA_FAULT_DMA_ERROR 2u
#define MUX_DMA_FAULT_GPIO_DMA_ERROR 3u
#define MUX_DMA_FAULT_BOTH_FLAGS 4u
#define MUX_DMA_FAULT_ORDER 5u
#define MUX_DMA_FAULT_REMAINING 6u
#define MUX_DMA_FAULT_TIMEOUT 7u
#define MUX_DMA_FAULT_PIN_CONFIG 8u
#define MUX_DMA_FAULT_STARTUP 9u

// Snapshot state flags.
#define MUX_DMA_FLAG_SNAPSHOT_VALID (1u << 0)
#define MUX_DMA_FLAG_CLOCK_VALID (1u << 1)
#define MUX_DMA_FLAG_READ_FAILED (1u << 2)
#define MUX_DMA_FLAG_DMA_ERROR (1u << 3)
#define MUX_DMA_FLAG_HW_FALLBACK (1u << 4)
#define MUX_DMA_FLAG_FAULT_LATCHED (1u << 5)
#define MUX_DMA_FLAG_CLOCK_REJECTED (1u << 6)

// Command 172 wire format (mirrors the 171 framing).
#define MUX_DMA_FORMAT_VERSION 1u
#define MUX_DMA_PAYLOAD_BYTES 63u
#define MUX_DMA_PAGE_HEADER_BYTES 16u
#define MUX_DMA_PAGE_DATA_BYTES (MUX_DMA_PAYLOAD_BYTES - MUX_DMA_PAGE_HEADER_BYTES)
#define MUX_DMA_SNAPSHOT_FIELDS 48u
#define MUX_DMA_SNAPSHOT_BYTES (MUX_DMA_SNAPSHOT_FIELDS * 4u)
#define MUX_DMA_MAX_PAGES                                                      \
  ((MUX_DMA_SNAPSHOT_BYTES + MUX_DMA_PAGE_DATA_BYTES - 1u) /                   \
   MUX_DMA_PAGE_DATA_BYTES)
#define MUX_DMA_OP_QUERY 0u
#define MUX_DMA_OP_RESET 1u
#define MUX_DMA_OP_COMMIT 2u
#define MUX_DMA_OP_PAGE 3u
#define MUX_DMA_FEATURE_SUPPORTED (1u << 0)
#define MUX_DMA_FEATURE_SNAPSHOT (1u << 1)
#define MUX_DMA_FEATURE_RESET (1u << 2)
#define MUX_DMA_FEATURE_AUDIT (1u << 3)
#define MUX_DMA_FEATURE_MUX_DMA (1u << 4)

// Snapshot field indices (u32 LE each).  Frozen with the CLI.
enum {
  MUX_DMA_F_VERSION = 0,
  MUX_DMA_F_MODE,
  MUX_DMA_F_STATE_FLAGS,
  MUX_DMA_F_RESET_ID,
  MUX_DMA_F_SNAPSHOT_ID,
  MUX_DMA_F_CLOCK_HZ,
  MUX_DMA_F_HCLK_HZ,
  MUX_DMA_F_PCLK1_HZ,
  MUX_DMA_F_PCLK2_HZ,
  MUX_DMA_F_TMR2_HZ,
  MUX_DMA_F_ADC_HZ,
  MUX_DMA_F_ADC_DIV_FIELD,
  MUX_DMA_F_CCTRL_AFTER_DIV_SET,
  MUX_DMA_F_CCTRL_AFTER_RESET,
  MUX_DMA_F_CCTRL_AFTER_REAPPLY,
  MUX_DMA_F_CCTRL_AFTER_CAL,
  MUX_DMA_F_CCTRL_RUNTIME,
  MUX_DMA_F_SPT1_RAW,
  MUX_DMA_F_SPT2_RAW,
  MUX_DMA_F_OSQ1_RAW,
  MUX_DMA_F_OSQ2_RAW,
  MUX_DMA_F_OSQ3_RAW,
  MUX_DMA_F_SEQ_LEN,
  MUX_DMA_F_SAMPLE_TIME_CODE,
  MUX_DMA_F_TMR_PERIOD_N,
  MUX_DMA_F_TMR_COMPARE_K,
  MUX_DMA_F_REQUESTED_DELAY_US,
  MUX_DMA_F_COMPUTED_WAIT_CYCLES,
  MUX_DMA_F_OBSERVED_WAIT_CYCLES,
  MUX_DMA_F_GPIO_DMA_REMAINING,
  MUX_DMA_F_ADC_DMA_REMAINING,
  MUX_DMA_F_HALF_COUNT,
  MUX_DMA_F_FULL_COUNT,
  MUX_DMA_F_IRQ_ENTRIES,
  MUX_DMA_F_PUBLISHED_GENERATIONS,
  MUX_DMA_F_REJECTED_FRAMES,
  MUX_DMA_F_ERROR_COUNT,
  MUX_DMA_F_FALLBACK_COUNT,
  MUX_DMA_F_FAULT_REASON,
  MUX_DMA_F_MAX_ISR_CYCLES,
  MUX_DMA_F_FULL_SCAN_GENERATION,
  MUX_DMA_F_ADC_START_PATH,
  MUX_DMA_F_MATRIX_SCAN_COUNT,
  MUX_DMA_F_MISSED_GENERATION_COUNT,
  MUX_DMA_F_DEVICE_CYCLE_COUNT,
  MUX_DMA_F_GPIO_DMA_ERROR_COUNT,
  MUX_DMA_F_RECOVERY_COUNT,
  MUX_DMA_F_RESERVED,
};

// Audit values captured during analog init (C0 and C1 both fill these).
typedef struct {
  uint32_t hclk_hz;
  uint32_t pclk1_hz;
  uint32_t pclk2_hz;
  uint32_t tmr2_hz;
  uint32_t adc_hz;
  uint32_t adc_div_field;
  uint32_t cctrl_after_div_set;
  uint32_t cctrl_after_reset;
  uint32_t cctrl_after_reapply;
  uint32_t cctrl_after_cal;
  uint32_t spt1_raw;
  uint32_t spt2_raw;
  uint32_t osq1_raw;
  uint32_t osq2_raw;
  uint32_t osq3_raw;
  uint32_t seq_len;
  uint32_t sample_time_code;
  uint32_t tmr_period_n;
  uint32_t tmr_compare_k;
  uint32_t requested_delay_us;
  uint32_t computed_wait_cycles;
  bool clock_valid;
  bool clock_rejected;
} mux_dma_audit_t;

// Runtime values the caller supplies at commit time.
typedef struct {
  uint32_t cctrl_runtime;
  uint32_t gpio_dma_remaining;
  uint32_t adc_dma_remaining;
  uint32_t full_scan_generation;
  uint32_t adc_start_path;
  uint32_t matrix_scan_count;
  uint32_t missed_generation_count;
  uint32_t device_cycle_count;
  uint32_t clock_hz;
} mux_dma_snapshot_source_t;

typedef struct {
  mux_dma_audit_t audit;
  volatile uint32_t half_count;
  volatile uint32_t full_count;
  volatile uint32_t irq_entries;
  volatile uint32_t published_generations;
  volatile uint32_t rejected_frames;
  volatile uint32_t max_isr_cycles;
  // Fault history: survives diagnostic reset.
  volatile uint32_t error_count;
  volatile uint32_t gpio_dma_error_count;
  volatile uint32_t fallback_count;
  volatile uint32_t recovery_count;
  volatile uint32_t fault_reason;
  volatile bool fault_latched;
  volatile bool expect_half;
  uint32_t reset_id;
  uint32_t snapshot_id;
  bool snapshot_valid;
  bool read_failed;
  uint8_t snapshot_data[MUX_DMA_SNAPSHOT_BYTES];
} mux_dma_state_t;

extern mux_dma_state_t mux_dma_state;

// --- Pure helpers (native tested) -------------------------------------------

// SCR word for one mux step: set bits in the low half, clear bits in the
// high half; pins outside the select set are untouched.
uint32_t mux_dma_scr_word(const uint16_t *pins, uint32_t pin_count,
                          uint32_t step);
// Ring order written by GPIO DMA: CPU pre-sets step 0, DMA then advances
// 1,2,...,7,0,... so the first compare acquires step 0.
void mux_dma_ring_order(uint8_t order[MUX_DMA_STEPS]);

// ADCCLK = HCLK / (field + 2).  Rejects unknown/over-spec clocks:
// adc_hz must be non-zero, <= 28 MHz and <= PCLK2.
bool mux_dma_adc_clock_validate(uint32_t hclk_hz, uint32_t pclk2_hz,
                                uint32_t div_field, uint32_t *adc_hz_out);

// Safe-side C1 timing.  At 216 MHz with delay <= 2 us this yields exactly
// N=1944 (9 us), K=540 (2.5 us).  Larger requested delays extend K (and N),
// and N-K always covers the 7-rank conversion plus margin.  Returns false
// on unknown clocks.  computed_wait_cycles receives K (timer ticks).
bool mux_dma_timing(uint32_t timer_hz, uint32_t requested_delay_us,
                    uint32_t adc_hz, uint32_t sample_time_code,
                    uint32_t *period_n_out, uint32_t *compare_k_out);

// Validate one ADC DMA interrupt.  expected_half is the state machine's
// expectation; adc_remaining/gpio_remaining are the DMA counters read in
// the ISR.  Returns MUX_DMA_FAULT_NONE or a fault reason.  Error flag has
// priority; simultaneous half+full is a fault (a half was overrun).
uint32_t mux_dma_validate_irq(bool error_flag, bool half_flag, bool full_flag,
                              bool expected_half, uint32_t adc_remaining,
                              uint32_t gpio_remaining);

bool mux_dma_phase_ok(bool progressed, uint32_t remaining, uint32_t pins,
                      uint32_t timer_count, uint32_t compare_k);
bool mux_dma_can_publish(bool initialized, bool half_flag);

// Copy one completed half (56 halfwords = one full 8-step frame) into the
// staging frame [8][7].  Rank order within a step is preserved.
void mux_dma_stage_frame(uint16_t frame[MUX_DMA_STEPS][MUX_DMA_LANES],
                         const volatile uint16_t *half);

// --- State / command handling ------------------------------------------------

void mux_dma_init(void);
// Diagnostic reset: clears window counters, keeps fault history.
void mux_dma_reset_diagnostics(void);
void mux_dma_note_fault(uint32_t reason);
void mux_dma_note_fallback(void);
void mux_dma_note_recovery(void);

bool mux_dma_command_query(uint8_t *payload);
bool mux_dma_command_reset_response(uint8_t *payload);
bool mux_dma_command_commit(const mux_dma_snapshot_source_t *source,
                            uint8_t *payload);
bool mux_dma_command_read_page(uint16_t page_index,
                               uint32_t expected_snapshot_id,
                               uint8_t *payload);
