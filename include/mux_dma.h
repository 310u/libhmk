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
// Phase 3-C1.2 unit B2: conditional one-step publication.  Default 0
// (B1 comparison only); only the dedicated experiment env sets it to 1.
#ifndef HMK_MUX_DMA_ALLOW_ONE_STEP
#define HMK_MUX_DMA_ALLOW_ONE_STEP 0
#endif
#if HMK_MUX_DMA_ALLOW_ONE_STEP && !HMK_ADC_MUX_TIMER_DMA
#error "HMK_MUX_DMA_ALLOW_ONE_STEP requires the C1 mux timer DMA build"
#endif
// Phase 3-C1.2 unit B1.1: STEP0_COMPLETE is comparison-only.  This
// independent experiment flag (default OFF, no env sets it in B1.1)
// is the only route by which that candidate could ever publish; the
// existing B2 one-step env must not implicitly adopt the new shape.
#ifndef HMK_MUX_DMA_ALLOW_STEP0_COMPLETE
#define HMK_MUX_DMA_ALLOW_STEP0_COMPLETE 0
#endif
#if HMK_MUX_DMA_ALLOW_STEP0_COMPLETE && !HMK_ADC_MUX_TIMER_DMA
#error "HMK_MUX_DMA_ALLOW_STEP0_COMPLETE requires the C1 mux timer DMA build"
#endif

// Phase 3-C1.2 unit B1.3: detailed ISR segment profiling.  Default
// OFF; only the dedicated _hw_dma_mux_profile env sets it to 1, so
// the normal comparison build carries no profiling timestamps and
// its segment fields stay unmeasured (valid-mask clear, never zero).
#ifndef MUX_DMA_PHASE_PROFILE_ENABLED
#define MUX_DMA_PHASE_PROFILE_ENABLED 0
#endif
#if MUX_DMA_PHASE_PROFILE_ENABLED && !HMK_ADC_MUX_TIMER_DMA
#error "MUX_DMA_PHASE_PROFILE_ENABLED requires the C1 mux timer DMA build"
#endif

// Phase 3-C1.2 unit B1.3-Diag1 (D01): USB-interrupt correlation
// diagnostic.  Default OFF; only the dedicated
// _hw_dma_mux_diag1 env sets it to 1, inheriting the normal C1
// comparison build with the T0-T11 profile OFF.  Normal C1, C0,
// C1-P, onestep and other boards carry no USB sampling, no
// aggregation and no diagnostic buffers from this unit.
#ifndef HMK_MUX_DMA_USB_DIAG
#define HMK_MUX_DMA_USB_DIAG 0
#endif
#if HMK_MUX_DMA_USB_DIAG && !HMK_ADC_MUX_TIMER_DMA
#error "HMK_MUX_DMA_USB_DIAG requires the C1 mux timer DMA build"
#endif
#if HMK_MUX_DMA_USB_DIAG && MUX_DMA_PHASE_PROFILE_ENABLED
#error "Diag1 D01 keeps the T0-T11 profile OFF"
#endif
#if HMK_MUX_DMA_USB_DIAG && HMK_MUX_DMA_ALLOW_ONE_STEP
#error "Diag1 D01 is a comparison build (allow flags stay 0)"
#endif
// Phase 3-C1.2 unit B1.3-Diag1 Fix7 F7-5: optional post-a2
// (finish + caller tail) measurement.  Default OFF; only the
// dedicated _hw_dma_mux_diag1_post_a2 env sets it, together
// with HMK_MUX_DMA_USB_DIAG.  OFF and normal builds carry no
// a3 read, post-a2 state or branch.
#ifndef HMK_MUX_DIAG1_POST_A2
#define HMK_MUX_DIAG1_POST_A2 0
#endif
#if HMK_MUX_DIAG1_POST_A2 && !HMK_MUX_DMA_USB_DIAG
#error "Diag1 post-a2 measurement requires the D01 build"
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
// Phase 3-C1.1: first-fault record readout.  QUERY feature bits are
// deliberately unchanged so the old CLI keeps accepting QUERY responses;
// a firmware without these ops answers COMMAND_UNKNOWN (255) to
// FAULT_INFO, which the new CLI treats as unsupported.
#define MUX_DMA_OP_FAULT_INFO 4u
#define MUX_DMA_OP_FAULT_PAGE 5u
// Phase 3-C1.2 unit A: extension record readout (observation only).
// Ops 6/7 were unused; ops 0-5 and the v1 record are unchanged, so an
// old CLI keeps working against new firmware and a new CLI treats a
// 255 answer to op 6 as "extension unsupported" (old firmware).
#define MUX_DMA_OP_FAULT_EXT_INFO 6u
#define MUX_DMA_OP_FAULT_EXT_PAGE 7u
// Phase 3-C1.2 unit B1: phase-judgement aggregate readout.  Ops 8/9
// were unused; ops 0-7, the v1 record and the extension are unchanged.
// A firmware without these ops answers COMMAND_UNKNOWN (255) to op 8,
// which the CLI reports as unsupported (never as zero counters).
#define MUX_DMA_OP_PHASE_SNAPSHOT 8u
#define MUX_DMA_OP_PHASE_PAGE 9u
// Phase 3-C1.2 unit B1.1: versioned phase-aggregate extension.
// Ops 10/11 were unused; ops 0-9, the v1 fault record and the
// 596-byte phase aggregate are unchanged.  A firmware without these
// ops answers COMMAND_UNKNOWN (255) to op 10.
#define MUX_DMA_OP_PHASE_EXT_SNAPSHOT 10u
#define MUX_DMA_OP_PHASE_EXT_PAGE 11u
// Phase 3-C1.2 unit B1.2: early re-observation retry record.
// Ops 12/13 were unused; ops 0-11 and the 596/296-byte aggregates
// are unchanged.  A firmware without these ops answers
// COMMAND_UNKNOWN (255) to op 12, which the CLI reports as
// unsupported (never as zero counters).
#define MUX_DMA_OP_PHASE_RETRY_SNAPSHOT 12u
#define MUX_DMA_OP_PHASE_RETRY_PAGE 13u
// Phase 3-C1.2 unit B1.3: ISR segment profile + retry-follow record.
// Ops 14/15 were unused; ops 0-13 and every earlier record layout
// are unchanged.  A firmware without these ops answers
// COMMAND_UNKNOWN (255) to op 14, which the CLI reports as
// unsupported (never as zero counters).
#define MUX_DMA_OP_PHASE_B13_SNAPSHOT 14u
#define MUX_DMA_OP_PHASE_B13_PAGE 15u
// Phase 3-C1.2 unit B1.3-Diag1: USB correlation record.  Ops
// 16/17 were unused (verified against the op table above: 0-15
// assigned, feature bits 0-7 assigned); ops 0-15 and every
// earlier record layout are unchanged.  Only the D01 build
// implements them; other firmware answers COMMAND_UNKNOWN
// (255) to op 16, which the CLI reports as unsupported.  The
// CLI must not send op 16/17 unless QUERY advertises
// MUX_DMA_FEATURE_PHASE_DIAG1.
#define MUX_DMA_OP_PHASE_DIAG1_SNAPSHOT 16u
#define MUX_DMA_OP_PHASE_DIAG1_PAGE 17u
#define MUX_DMA_FEATURE_SUPPORTED (1u << 0)
#define MUX_DMA_FEATURE_SNAPSHOT (1u << 1)
#define MUX_DMA_FEATURE_RESET (1u << 2)
#define MUX_DMA_FEATURE_AUDIT (1u << 3)
#define MUX_DMA_FEATURE_MUX_DMA (1u << 4)
// Ops 10/11 (B1.1 phase extension) are implemented.  Lets the CLI
// tell a reset-invalidated snapshot apart from old firmware that
// answers 255 to op 10 because it has no extension at all.
#define MUX_DMA_FEATURE_PHASE_EXT (1u << 5)
// Ops 12/13 (B1.2 retry record) are implemented.  The CLI checks
// this bit with a read-only QUERY after ops 8-11 and only then
// fetches the retry record; old firmware without the bit is
// reported as unsupported, never as zero counters.
#define MUX_DMA_FEATURE_PHASE_RETRY (1u << 6)
// Ops 14/15 (B1.3 profile + retry-follow record) are implemented.
// The CLI checks this bit with the same read-only QUERY it already
// makes for the retry record; old firmware without the bit is
// reported as unsupported, never as zero counters.  Whether the
// segment profile itself was compiled in is a record field
// (profile_enabled), not a feature bit.
#define MUX_DMA_FEATURE_PHASE_B13 (1u << 7)
// Ops 16/17 (Diag1 USB correlation record) are implemented.
// Advertised only by the D01 build (HMK_MUX_DMA_USB_DIAG=1);
// the feature word is u32 so bit 8 fits without a layout change.
#define MUX_DMA_FEATURE_PHASE_DIAG1 (1u << 8)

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

// ---------------------------------------------------------------------------
// Phase 3-C1.1 first-fault record v1 (observation only).
//
// The first fault after boot is kept in static RAM until power loss:
// diagnostic RESET, delay reconfiguration, C0 fallback and re-reads never
// clear it.  State moves EMPTY -> WRITING -> VALID exactly once (atomic
// compare-exchange on reserve, release store on publish); later faults
// only increment the secondary counter.  The wire form is a fixed table
// of u32LE fields (never a raw struct), paged like the snapshot but from
// a separate buffer.  valid_mask_0/1/2 carry one bit per field index;
// fields whose bit is clear were not observed and must be read as null,
// not as the stored zero.  Counter convention: counters are captured
// before the fault's own increments, except irq_entries, which the ISR
// has already incremented on entry.
// ---------------------------------------------------------------------------

#define MUX_DMA_FAULT_RECORD_VERSION 1u
#define MUX_DMA_FAULT_RECORD_FIELDS 96u
#define MUX_DMA_FAULT_RECORD_BYTES (MUX_DMA_FAULT_RECORD_FIELDS * 4u)
#define MUX_DMA_FAULT_RECORD_PAGES                                             \
  ((MUX_DMA_FAULT_RECORD_BYTES + MUX_DMA_PAGE_DATA_BYTES - 1u) /               \
   MUX_DMA_PAGE_DATA_BYTES)
#define MUX_DMA_FAULT_INFO_BYTES 40u

#define MUX_DMA_FAULT_STATE_EMPTY 0u
#define MUX_DMA_FAULT_STATE_WRITING 1u
#define MUX_DMA_FAULT_STATE_VALID 2u

// Where the fault was detected.
#define MUX_DMA_FAULT_SOURCE_UNKNOWN 0u
#define MUX_DMA_FAULT_SOURCE_DMA1_ISR 1u
#define MUX_DMA_FAULT_SOURCE_DMA2_ISR 2u
#define MUX_DMA_FAULT_SOURCE_ANALOG_TASK 3u
#define MUX_DMA_FAULT_SOURCE_STARTUP 4u
#define MUX_DMA_FAULT_SOURCE_DELAY_RECONFIG 5u
#define MUX_DMA_FAULT_SOURCE_RECOVERY 6u

// Processing stage at detection.
#define MUX_DMA_FAULT_STAGE_UNKNOWN 0u
#define MUX_DMA_FAULT_STAGE_JUDGEMENT 1u
#define MUX_DMA_FAULT_STAGE_COPY 2u
#define MUX_DMA_FAULT_STAGE_STARTUP_CLOCK 3u
#define MUX_DMA_FAULT_STAGE_STARTUP_PIN 4u
#define MUX_DMA_FAULT_STAGE_STARTUP_TIMING 5u
#define MUX_DMA_FAULT_STAGE_FIRST_SCAN 6u
#define MUX_DMA_FAULT_STAGE_TIMEOUT 7u
#define MUX_DMA_FAULT_STAGE_RECONFIG 8u
#define MUX_DMA_FAULT_STAGE_RECOVERY_C0 9u
#define MUX_DMA_FAULT_STAGE_BOTH_STOPPED 10u
#define MUX_DMA_FAULT_STAGE_DMA2_ERROR 11u
#define MUX_DMA_FAULT_STAGE_PENDING 12u

// Detail reason: subdivision of the existing fault reason (whose numbers
// and priority are unchanged).  fail_mask carries every condition that
// held; detail_reason is the single primary cause.
#define MUX_DMA_DETAIL_NONE 0u
#define MUX_DMA_DETAIL_ADC_RANGE 1u
#define MUX_DMA_DETAIL_GPIO_NO_HDT 2u
#define MUX_DMA_DETAIL_GPIO_UNSTABLE 3u
#define MUX_DMA_DETAIL_GPIO_RANGE 4u
#define MUX_DMA_DETAIL_PIN_MISMATCH 5u
#define MUX_DMA_DETAIL_TIMER_PHASE 6u
#define MUX_DMA_DETAIL_ADC_GPIO_SKEW 7u
#define MUX_DMA_DETAIL_DMA1_ERROR 8u
#define MUX_DMA_DETAIL_DMA2_ERROR 9u
#define MUX_DMA_DETAIL_HT_TC_BOTH 10u
#define MUX_DMA_DETAIL_HT_TC_MISSING 11u
#define MUX_DMA_DETAIL_HT_TC_ORDER 12u
#define MUX_DMA_DETAIL_NEXT_DURING_COPY 13u
#define MUX_DMA_DETAIL_TIMEOUT_STALL 14u
#define MUX_DMA_DETAIL_CLOCK_REJECTED 15u
#define MUX_DMA_DETAIL_PIN_CONFIG 16u
#define MUX_DMA_DETAIL_STARTUP 17u
#define MUX_DMA_DETAIL_FAULT_PENDING 18u
#define MUX_DMA_DETAIL_UNKNOWN 19u
// Unit B phase-judgement details (B2 fault path; B1 keeps the legacy
// detail in the v1 record and reports these via the phase aggregate).
#define MUX_DMA_DETAIL_PHASE_CONTINUITY_UNKNOWN 20u
#define MUX_DMA_DETAIL_PHASE_CONTINUITY_MISMATCH 21u
#define MUX_DMA_DETAIL_PHASE_CONSECUTIVE_ONE_STEP 22u
#define MUX_DMA_DETAIL_PHASE_NO_PREV_GOOD 23u
#define MUX_DMA_DETAIL_PHASE_CONFIG 24u
#define MUX_DMA_DETAIL_PHASE_TIME_LIMIT 25u
#define MUX_DMA_DETAIL_PHASE_GLOBAL 26u
#define MUX_DMA_DETAIL_PHASE_CANDIDATE_REJECTED 27u

// Failure-condition bits (fail_mask).  Bits 0..6 subdivide reason 6.
#define MUX_DMA_FAIL_ADC_RANGE (1u << 0)
#define MUX_DMA_FAIL_GPIO_NO_HDT (1u << 1)
#define MUX_DMA_FAIL_GPIO_UNSTABLE (1u << 2)
#define MUX_DMA_FAIL_GPIO_RANGE (1u << 3)
#define MUX_DMA_FAIL_PIN_MISMATCH (1u << 4)
#define MUX_DMA_FAIL_TIMER_PHASE (1u << 5)
#define MUX_DMA_FAIL_ADC_GPIO_SKEW (1u << 6)
#define MUX_DMA_FAIL_DMA1_DTERR (1u << 7)
#define MUX_DMA_FAIL_DMA2_DTERR (1u << 8)
#define MUX_DMA_FAIL_HT_TC_BOTH (1u << 9)
#define MUX_DMA_FAIL_HT_TC_MISSING (1u << 10)
#define MUX_DMA_FAIL_HT_TC_ORDER (1u << 11)
#define MUX_DMA_FAIL_NEXT_HT_DURING_COPY (1u << 12)
#define MUX_DMA_FAIL_NEXT_TC_DURING_COPY (1u << 13)
#define MUX_DMA_FAIL_TIMEOUT (1u << 14)
#define MUX_DMA_FAIL_CLOCK (1u << 15)
#define MUX_DMA_FAIL_PIN_CONFIG (1u << 16)
#define MUX_DMA_FAIL_STARTUP (1u << 17)
#define MUX_DMA_FAIL_FAULT_PENDING (1u << 18)
#define MUX_DMA_FAIL_PHASE_ONE_STEP_CANDIDATE (1u << 19)
#define MUX_DMA_FAIL_PHASE_CONTINUITY (1u << 20)
#define MUX_DMA_FAIL_PHASE_CONSECUTIVE_ONE_STEP (1u << 21)
#define MUX_DMA_FAIL_PHASE_NO_PREV_GOOD (1u << 22)
#define MUX_DMA_FAIL_PHASE_CONFIG (1u << 23)
#define MUX_DMA_FAIL_PHASE_TIME_LIMIT (1u << 24)
#define MUX_DMA_FAIL_PHASE_NEW_COMPLETION (1u << 25)

// DMA flag packing used by the dma1_flags / dma2_flags / post-copy fields.
#define MUX_DMA_FLAGBIT_HT (1u << 0)
#define MUX_DMA_FLAGBIT_TC (1u << 1)
#define MUX_DMA_FLAGBIT_DTERR (1u << 2)
#define MUX_DMA_FLAGBIT_GPIO_DTERR (1u << 3)

// Fault record field indices (u32LE each).  Frozen with the CLI; the
// Python table in scripts/scan_rate_diag.py must match name for name.
enum {
  MUX_DMA_FF_VERSION = 0,
  MUX_DMA_FF_BYTE_LENGTH,
  MUX_DMA_FF_RECORD_ID,
  MUX_DMA_FF_VALID_MASK_0,
  MUX_DMA_FF_VALID_MASK_1,
  MUX_DMA_FF_VALID_MASK_2,
  MUX_DMA_FF_RESET_ID_AT_FAULT,
  MUX_DMA_FF_SOURCE,
  MUX_DMA_FF_STAGE,
  MUX_DMA_FF_FAULT_REASON,
  MUX_DMA_FF_DETAIL_REASON,
  MUX_DMA_FF_FAIL_MASK,
  MUX_DMA_FF_SECONDARY_COUNT_AT_CAPTURE,
  MUX_DMA_FF_UPTIME_MS,
  MUX_DMA_FF_ISR_ENTRY_CYCLE,
  MUX_DMA_FF_DETECT_CYCLE,
  MUX_DMA_FF_PREV_GOOD_ENTRY_CYCLE,
  MUX_DMA_FF_ENTRY_DELTA_CYCLES,
  MUX_DMA_FF_HCLK_HZ,
  MUX_DMA_FF_TMR2_HZ,
  MUX_DMA_FF_ADC_HZ,
  MUX_DMA_FF_PREV_GOOD_ISR_CYCLES,
  MUX_DMA_FF_MAX_ISR_CYCLES_AT_FAULT,
  MUX_DMA_FF_ADC_START_PATH_AT_FAULT,
  MUX_DMA_FF_START_SERIAL,
  MUX_DMA_FF_REQUESTED_DELAY_US,
  MUX_DMA_FF_TMR_PERIOD_N,
  MUX_DMA_FF_TMR_COMPARE_K,
  MUX_DMA_FF_EXPECTED_BOUNDARY,
  MUX_DMA_FF_EXPECT_HALF,
  MUX_DMA_FF_FIRST_HT_PENDING,
  MUX_DMA_FF_DMA1_FLAGS,
  MUX_DMA_FF_ADC_DMA_REMAINING,
  MUX_DMA_FF_POST_COPY_FLAGS,
  MUX_DMA_FF_DMA2_FLAGS,
  MUX_DMA_FF_GPIO_ATTEMPT_COUNT,
  MUX_DMA_FF_ATTEMPT0_BEFORE,
  MUX_DMA_FF_ATTEMPT0_AFTER,
  MUX_DMA_FF_ATTEMPT0_ODT,
  MUX_DMA_FF_ATTEMPT0_CNT,
  MUX_DMA_FF_ATTEMPT1_BEFORE,
  MUX_DMA_FF_ATTEMPT1_AFTER,
  MUX_DMA_FF_ATTEMPT1_ODT,
  MUX_DMA_FF_ATTEMPT1_CNT,
  MUX_DMA_FF_ATTEMPT2_BEFORE,
  MUX_DMA_FF_ATTEMPT2_AFTER,
  MUX_DMA_FF_ATTEMPT2_ODT,
  MUX_DMA_FF_ATTEMPT2_CNT,
  MUX_DMA_FF_GPIO_REMAINING_RAW,
  MUX_DMA_FF_GPIO_REMAINING_NORMALIZED,
  MUX_DMA_FF_ODT_FINAL,
  MUX_DMA_FF_TIMER_COUNT_FINAL,
  MUX_DMA_FF_HALF_COUNT,
  MUX_DMA_FF_FULL_COUNT,
  MUX_DMA_FF_IRQ_ENTRIES,
  MUX_DMA_FF_PUBLISHED_GENERATIONS,
  MUX_DMA_FF_REJECTED_FRAMES,
  MUX_DMA_FF_FULL_SCAN_GENERATION,
  MUX_DMA_FF_PREV_GOOD_FLAGS,
  MUX_DMA_FF_PREV_GOOD_ADC_REMAINING,
  MUX_DMA_FF_PREV_GOOD_GPIO_REMAINING,
  MUX_DMA_FF_PREV_GOOD_ODT,
  MUX_DMA_FF_PREV_GOOD_TIMER_COUNT,
  MUX_DMA_FF_PREV_GOOD_PUBLISHED,
  MUX_DMA_FF_ERROR_COUNT_AT_FAULT,
  MUX_DMA_FF_FALLBACK_COUNT_AT_FAULT,
  MUX_DMA_FF_GPIO_DMA_ERROR_COUNT_AT_FAULT,
  MUX_DMA_FF_RECOVERY_COUNT_AT_FAULT,
  MUX_DMA_FF_CMD_LAST_ID,
  MUX_DMA_FF_CMD_LAST_OP,
  MUX_DMA_FF_CMD_LAST_PAGE,
  MUX_DMA_FF_CMD_LAST_START_CYCLE,
  MUX_DMA_FF_CMD_LAST_END_CYCLE,
  MUX_DMA_FF_CMD_LAST_COMMIT_ID,
  MUX_DMA_FF_DELAY_RECONFIG_PENDING,
  MUX_DMA_FF_CMD_IN_PROGRESS,
  MUX_DMA_FF_MODE,
  MUX_DMA_FF_FAULT_PENDING_AT_DETECT,
  MUX_DMA_FF_ADC_INITIALIZED_AT_FAULT,
  MUX_DMA_FF_MUX_ACTIVE_AT_FAULT,
  MUX_DMA_FF_DMA2_REMAINING_AT_DETECT,
  MUX_DMA_FF_ADC_REMAINING_AT_DETECT,
  MUX_DMA_FF_TMR_COUNTER_AT_DETECT,
  MUX_DMA_FF_ODT_AT_DETECT,
  MUX_DMA_FF_STALL_THRESHOLD_MS,
  MUX_DMA_FF_GENERATION_AGE_MS,
  MUX_DMA_FF_DELAY_RECONFIG_COUNT,
  MUX_DMA_FF_INITIAL_HT_HELD_COUNT,
  MUX_DMA_FF_ADC_DIV_FIELD,
  MUX_DMA_FF_PCLK2_HZ,
  MUX_DMA_FF_COMMIT_COUNT_AT_FAULT,
  MUX_DMA_FF_CCTRL_AT_FAULT,
  MUX_DMA_FF_SEQ_LEN,
  MUX_DMA_FF_SAMPLE_TIME_CODE,
  MUX_DMA_FF_RESERVED1,
  MUX_DMA_FF_RESERVED0,
};
_Static_assert(MUX_DMA_FF_RESERVED0 + 1 == MUX_DMA_FAULT_RECORD_FIELDS,
               "fault record field table size");

// prev_good_flags packing.
#define MUX_DMA_PREV_GOOD_VALID (1u << 0)
#define MUX_DMA_PREV_GOOD_HALF (1u << 1)
#define MUX_DMA_PREV_GOOD_EXPECT_HALF_AFTER (1u << 2)
#define MUX_DMA_PREV_GOOD_PROGRESSED (1u << 3)

// ---------------------------------------------------------------------------
// Phase 3-C1.2 unit A extension record (observation only).
//
// Same reservation as the v1 record: both are determined while the
// record state is WRITING and VALID is published last, once.  The raw
// capture is filled in the ISR; packing into both field tables happens
// outside the ISR (analog_task, or immediately for non-ISR faults).
// Diagnostic RESET, C0 fallback and secondary faults never overwrite
// either table.  Match fields (entry/detect cycle, start_serial,
// uptime, record_id) let the CLI prove the extension belongs to the
// same first fault as the v1 record it already fetched; record_id=1
// alone is never treated as identity.  Fields whose valid-mask bit is
// clear were not observed and must be read as null.
// ---------------------------------------------------------------------------

#define MUX_DMA_FAULT_EXT_VERSION 1u
#define MUX_DMA_FAULT_EXT_FIELDS 84u
#define MUX_DMA_FAULT_EXT_BYTES (MUX_DMA_FAULT_EXT_FIELDS * 4u)
#define MUX_DMA_FAULT_EXT_PAGES                                                \
  ((MUX_DMA_FAULT_EXT_BYTES + MUX_DMA_PAGE_DATA_BYTES - 1u) /                   \
   MUX_DMA_PAGE_DATA_BYTES)
#define MUX_DMA_FAULT_EXT_INFO_BYTES 40u

// Extension attempt flag packing: bits 0..2 DMA1 HT/TC/DTERR,
// bits 4..6 DMA2 HT/TC/DTERR (raw sts state at that point).
#define MUX_DMA_EXT_FLAG_DMA1_HT (1u << 0)
#define MUX_DMA_EXT_FLAG_DMA1_TC (1u << 1)
#define MUX_DMA_EXT_FLAG_DMA1_DTERR (1u << 2)
#define MUX_DMA_EXT_FLAG_DMA2_HT (1u << 4)
#define MUX_DMA_EXT_FLAG_DMA2_TC (1u << 5)
#define MUX_DMA_EXT_FLAG_DMA2_DTERR (1u << 6)

// Why an attempt was not the accepted one (record-only analysis).
#define MUX_DMA_RETRY_NONE 0u
#define MUX_DMA_RETRY_GPIO_UNSTABLE 1u
#define MUX_DMA_RETRY_PHASE_MISMATCH 2u
#define MUX_DMA_RETRY_ADC_CHANGED 3u
#define MUX_DMA_RETRY_TIMER_WRAP 4u
#define MUX_DMA_RETRY_TIME_LIMIT 5u

// What started the current acquisition run.
#define MUX_DMA_RECONFIG_SOURCE_UNKNOWN 0u
#define MUX_DMA_RECONFIG_SOURCE_INITIAL 1u
#define MUX_DMA_RECONFIG_SOURCE_DELAY 2u
#define MUX_DMA_RECONFIG_SOURCE_C0_RECOVERY 3u
#define MUX_DMA_RECONFIG_SOURCE_FALLBACK 4u

// Initial-HT state: distinguishes "first HT not seen yet" from
// "initial HT held, waiting for the first TC" and from steady state.
#define MUX_DMA_INITIAL_HT_INITIALIZED 0u
#define MUX_DMA_INITIAL_HT_PENDING 1u
#define MUX_DMA_INITIAL_HT_HELD_WAIT_TC 2u

// Extension field indices (u32LE each).  Frozen with the CLI; the
// Python table in scripts/scan_rate_diag.py must match name for name.
enum {
  MUX_DMA_FE_VERSION = 0,
  MUX_DMA_FE_BYTE_LENGTH,
  MUX_DMA_FE_RECORD_ID,
  MUX_DMA_FE_VALID_MASK_0,
  MUX_DMA_FE_VALID_MASK_1,
  MUX_DMA_FE_VALID_MASK_2,
  MUX_DMA_FE_MATCH_ISR_ENTRY_CYCLE,
  MUX_DMA_FE_MATCH_DETECT_CYCLE,
  MUX_DMA_FE_MATCH_START_SERIAL,
  MUX_DMA_FE_MATCH_UPTIME_MS,
  MUX_DMA_FE_ENTRY_TO_FIRST_GPIO_CYCLES,
  MUX_DMA_FE_ATTEMPT0_T0_DELTA,
  MUX_DMA_FE_ATTEMPT0_T1_DELTA,
  MUX_DMA_FE_ATTEMPT0_ADC_BEFORE,
  MUX_DMA_FE_ATTEMPT0_ADC_AFTER,
  MUX_DMA_FE_ATTEMPT0_CNT_BEFORE,
  MUX_DMA_FE_ATTEMPT0_CNT_AFTER,
  MUX_DMA_FE_ATTEMPT0_GPIO_BEFORE,
  MUX_DMA_FE_ATTEMPT0_GPIO_AFTER,
  MUX_DMA_FE_ATTEMPT0_ODT,
  MUX_DMA_FE_ATTEMPT0_FLAGS_BEFORE,
  MUX_DMA_FE_ATTEMPT0_FLAGS_AFTER,
  MUX_DMA_FE_ATTEMPT1_T0_DELTA,
  MUX_DMA_FE_ATTEMPT1_T1_DELTA,
  MUX_DMA_FE_ATTEMPT1_ADC_BEFORE,
  MUX_DMA_FE_ATTEMPT1_ADC_AFTER,
  MUX_DMA_FE_ATTEMPT1_CNT_BEFORE,
  MUX_DMA_FE_ATTEMPT1_CNT_AFTER,
  MUX_DMA_FE_ATTEMPT1_GPIO_BEFORE,
  MUX_DMA_FE_ATTEMPT1_GPIO_AFTER,
  MUX_DMA_FE_ATTEMPT1_ODT,
  MUX_DMA_FE_ATTEMPT1_FLAGS_BEFORE,
  MUX_DMA_FE_ATTEMPT1_FLAGS_AFTER,
  MUX_DMA_FE_ATTEMPT2_T0_DELTA,
  MUX_DMA_FE_ATTEMPT2_T1_DELTA,
  MUX_DMA_FE_ATTEMPT2_ADC_BEFORE,
  MUX_DMA_FE_ATTEMPT2_ADC_AFTER,
  MUX_DMA_FE_ATTEMPT2_CNT_BEFORE,
  MUX_DMA_FE_ATTEMPT2_CNT_AFTER,
  MUX_DMA_FE_ATTEMPT2_GPIO_BEFORE,
  MUX_DMA_FE_ATTEMPT2_GPIO_AFTER,
  MUX_DMA_FE_ATTEMPT2_ODT,
  MUX_DMA_FE_ATTEMPT2_FLAGS_BEFORE,
  MUX_DMA_FE_ATTEMPT2_FLAGS_AFTER,
  MUX_DMA_FE_RETRY_REASON0,
  MUX_DMA_FE_RETRY_REASON1,
  MUX_DMA_FE_RETRY_REASON2,
  MUX_DMA_FE_TIME_LIMIT_EXCEEDED_COUNT,
  MUX_DMA_FE_OBSERVATION_SPAN_CYCLES,
  MUX_DMA_FE_TIMER_WRAP_SUSPECTED,
  MUX_DMA_FE_ADC_CHANGED_DURING_ATTEMPTS,
  MUX_DMA_FE_OLD_FAULT_REASON,
  MUX_DMA_FE_OLD_DETAIL_REASON,
  MUX_DMA_FE_OLD_FAIL_MASK,
  MUX_DMA_FE_NEW_FAULT_REASON,
  MUX_DMA_FE_NEW_DETAIL_REASON,
  MUX_DMA_FE_NEW_FAIL_MASK,
  MUX_DMA_FE_NEW_GPIO_NORMALIZED,
  MUX_DMA_FE_PREV_GOOD_T0_CYCLE,
  MUX_DMA_FE_PREV_GOOD_ADC_AFTER,
  MUX_DMA_FE_PREV_GOOD_GPIO_AFTER,
  MUX_DMA_FE_PREV_GOOD_CNT_AFTER,
  MUX_DMA_FE_PREV_GOOD_START_SERIAL,
  // The AT32 ADC status register has no overrun flag (SDK sts bits are
  // vmor/cce/pcce/pccs/occs), so adc_overrun is never marked valid and
  // reads as null; adc_sts_at_judgement carries the raw register.
  MUX_DMA_FE_ADC_OVERRUN,
  MUX_DMA_FE_ADC_STS_AT_JUDGEMENT,
  MUX_DMA_FE_DMA1_STS_ENTRY,
  MUX_DMA_FE_DMA1_STS_AT_JUDGEMENT,
  MUX_DMA_FE_DMA2_STS_ENTRY,
  MUX_DMA_FE_DMA2_STS_AT_JUDGEMENT,
  MUX_DMA_FE_TMR_IDEN_AT_JUDGEMENT,
  MUX_DMA_FE_TMR_ISTS_AT_JUDGEMENT,
  MUX_DMA_FE_TMR_CTRL1_AT_JUDGEMENT,
  MUX_DMA_FE_ADC_CTRL2_AT_JUDGEMENT,
  MUX_DMA_FE_TMR_DMA_REQUEST_ENABLED,
  MUX_DMA_FE_ADC_TRIGGER_ENABLED,
  MUX_DMA_FE_INITIAL_HT_STATE,
  MUX_DMA_FE_RECONFIG_SOURCE,
  MUX_DMA_FE_RECONFIG_REQUESTED_DELAY_US,
  MUX_DMA_FE_RECONFIG_OLD_PERIOD_N,
  MUX_DMA_FE_RECONFIG_OLD_COMPARE_K,
  MUX_DMA_FE_RECONFIG_NEW_PERIOD_N,
  MUX_DMA_FE_RECONFIG_NEW_COMPARE_K,
  MUX_DMA_FE_PUBLISHED_SINCE_RESTART,
  MUX_DMA_FE_DELAY_RECONFIG_IN_PROGRESS,
};
_Static_assert(MUX_DMA_FE_DELAY_RECONFIG_IN_PROGRESS + 1 ==
                   MUX_DMA_FAULT_EXT_FIELDS,
               "fault extension field table size");
_Static_assert(MUX_DMA_FE_ATTEMPT1_T0_DELTA - MUX_DMA_FE_ATTEMPT0_T0_DELTA ==
                   11,
               "extension attempt stride");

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

// --- Phase 3-C1.2 pure judgement ---------------------------------------------
// One observation set in, verdict out.  The acceptance conditions are
// exactly the pre-C1.2 ones (HT boundary 56 / TC boundary 112, ADC
// remaining in (B-7, B], GPIO attempts stable with (1, ODT 7, CNT >= K,
// ADC == B) or (8, ODT 0), HDT progress evidence required); C1.2 adds
// the detail reason and fail mask, it does not relax anything.
// mux_dma_validate_irq() and mux_dma_phase_ok() are wrappers over this.

typedef struct {
  uint32_t before; // DMA2 remaining read before ODT/CNT
  uint32_t after;  // DMA2 remaining read after ODT/CNT (raw, pre-normalise)
  uint32_t odt;    // PC1..PC3 output latch extracted to 0..7
  uint32_t cnt;    // TMR2 counter
} mux_dma_attempt_t;

typedef struct {
  // Bools first so the ISR stack frame stays small.
  bool error_flag;    // DMA1 DTERR at judgement
  bool half_flag;     // DMA1 HDT at judgement
  bool full_flag;     // DMA1 FDT at judgement
  bool expected_half; // state machine expectation
  bool progressed;    // DMA2 HDT evidence for this frame
  bool gpio_error;    // DMA2 DTERR observed (recorded; the DMA2 ISR owns
                      // the fault decision for it at judgement time)
  // Legacy validate_irq() callers pass the already-normalised GPIO
  // remaining instead of attempts.
  bool gpio_normalized_valid;
  // Post-copy overwrite guard inputs (stage COPY only).
  bool post_copy;
  bool post_ht;
  bool post_tc;
  bool post_adc_error;
  bool post_gpio_error;
  uint32_t adc_remaining;
  uint32_t compare_k;
  uint32_t attempt_count; // 0..3 executed GPIO attempts
  uint32_t gpio_normalized;
  mux_dma_attempt_t attempts[3];
} mux_dma_observation_t;

typedef struct {
  uint32_t fault_reason;  // existing MUX_DMA_FAULT_* numbering/priority
  uint32_t detail_reason; // MUX_DMA_DETAIL_* primary cause
  uint32_t fail_mask;     // every MUX_DMA_FAIL_* condition that held
  uint32_t gpio_normalized; // remaining value the legacy check used
  bool phase_ok;            // a stable attempt satisfied the phase rule
} mux_dma_verdict_t;

void mux_dma_evaluate(const mux_dma_observation_t *observation,
                      mux_dma_verdict_t *verdict);
// Phase 3-C1.2 unit A: one synchronised observation attempt.  Read
// order in the ISR is t0 -> adc_before -> cnt_before -> gpio_before ->
// odt -> gpio_after -> cnt_after -> adc_after -> t1 -> flag recheck.
// t0/t1 are cycle deltas from ISR entry.  flags_before is the entry
// flag state for attempt 0 and the previous attempt's recheck after
// that; flags_after is this attempt's post-t1 recheck.
typedef struct {
  uint32_t t0_delta;
  uint32_t t1_delta;
  uint32_t adc_before;
  uint32_t adc_after;
  uint32_t cnt_before;
  uint32_t cnt_after;
  uint32_t gpio_before;
  uint32_t gpio_after;
  uint32_t odt;
  uint32_t flags_before;
  uint32_t flags_after;
} mux_dma_ext_attempt_t;

typedef struct {
  mux_dma_verdict_t verdict;
  uint32_t retry_reasons[3];
  uint32_t time_limit_exceeded_count;
  uint32_t span_cycles; // first t0 to last t1, valid when span_valid
  bool span_valid;
  bool timer_wrap_suspected;
  bool adc_changed;
} mux_dma_ext_verdict_t;

// Record-only comparison judgement for unit A.  It never controls
// publication: the legacy mux_dma_evaluate() verdict still decides.
// The new judgement re-evaluates with the last attempt's adc_after
// and additionally rejects (REMAINING / ADC_GPIO_SKEW) when the ADC
// remaining changed inside an attempt, the timer count went backwards
// inside an attempt, or the observation span reached one full period
// N (a single phase can no longer be claimed).  Higher-priority
// legacy faults (DMA error, both/missing/order flags) are kept.
void mux_dma_evaluate_ext(const mux_dma_observation_t *base_observation,
                          const mux_dma_ext_attempt_t attempts[3],
                          uint32_t period_n,
                          mux_dma_ext_verdict_t *verdict);

// ---------------------------------------------------------------------------
// Phase 3-C1.2 unit B: per-attempt phase judgement (B1 comparison, B2
// conditional publication).
//
// One synchronised attempt is classified on its own values only:
//   normal pre-overflow   A=B,     G=1, ODT=7, CNT_before >= K  (pos -1)
//   normal post-overflow  A=B-6..B,G=8, ODT=0                   (pos  0)
//   one-step candidate    A=B-7,   G=7, ODT=1, CNT_after  <  K  (pos +1)
// where B is the HT (56) / TC (112) boundary, A the stable ADC
// remaining and G the stable GPIO remaining.  ADC=56/112 with G=7
// (the past A01/B01/C01 shape) stays rejected.  An incoherent attempt
// (ADC/GPIO changed, CNT backwards or out of range, total observation
// time reaching one step) invalidates only that attempt; a new
// completion, a DMA error, a stopped/reconfigured route or a changed
// start_serial rejects the whole interrupt.  The one-step candidate
// additionally requires the proven configuration (7 lanes x 8 steps,
// N=1944, K=540, ADC 27 MHz), completed initial verification, the
// previous published frame in the same start_serial with alternating
// HT/TC and a normal phase, no consecutive one-step adoption, and
// continuity against the previous selected observation interval:
// expected elapsed ticks (8 + pos - prev_pos) * N + CNT - prev_CNT
// must lie in the converted interval [q0-p1, q1-p0].  Missing
// previous timing is continuity-unknown, never filled in.
// ---------------------------------------------------------------------------

#define MUX_DMA_PHASE_CLASS_INVALID 0u
#define MUX_DMA_PHASE_CLASS_NORMAL_PRE 1u
#define MUX_DMA_PHASE_CLASS_NORMAL_POST 2u
#define MUX_DMA_PHASE_CLASS_ONE_STEP 3u
#define MUX_DMA_PHASE_CLASS_STEP0_COMPLETE 4u

#define MUX_DMA_PHASE_REJECT_NONE 0u
#define MUX_DMA_PHASE_REJECT_ADC_UNSTABLE 1u
#define MUX_DMA_PHASE_REJECT_GPIO_UNSTABLE 2u
#define MUX_DMA_PHASE_REJECT_CNT_INVALID 3u
#define MUX_DMA_PHASE_REJECT_TIME_LIMIT 4u
#define MUX_DMA_PHASE_REJECT_ADC_RANGE 5u
#define MUX_DMA_PHASE_REJECT_GPIO_RANGE 6u
#define MUX_DMA_PHASE_REJECT_ODT_MISMATCH 7u
#define MUX_DMA_PHASE_REJECT_TIMER_PHASE 8u
#define MUX_DMA_PHASE_REJECT_CONFIG 9u
#define MUX_DMA_PHASE_REJECT_NO_HDT 10u
#define MUX_DMA_PHASE_REJECT_HT_TC_BOTH 11u
#define MUX_DMA_PHASE_REJECT_HT_TC_MISSING 12u
#define MUX_DMA_PHASE_REJECT_HT_TC_ORDER 13u
#define MUX_DMA_PHASE_REJECT_DMA1_ERROR 14u
#define MUX_DMA_PHASE_REJECT_DMA2_ERROR 15u
#define MUX_DMA_PHASE_REJECT_FAULT_PENDING 16u
#define MUX_DMA_PHASE_REJECT_NO_PREV_GOOD 17u
#define MUX_DMA_PHASE_REJECT_PREV_NOT_NORMAL 18u
#define MUX_DMA_PHASE_REJECT_START_SERIAL 19u
#define MUX_DMA_PHASE_REJECT_NOT_INITIALIZED 20u
#define MUX_DMA_PHASE_REJECT_CONTINUITY_UNKNOWN 21u
#define MUX_DMA_PHASE_REJECT_CONTINUITY_MISMATCH 22u
#define MUX_DMA_PHASE_REJECT_CONSECUTIVE_ONE_STEP 23u
#define MUX_DMA_PHASE_REJECT_NEW_COMPLETION 24u
#define MUX_DMA_PHASE_REJECT_ROUTE_STOPPED 25u
#define MUX_DMA_PHASE_REJECT_ADDITIONAL_OBSERVATION 26u
#define MUX_DMA_PHASE_REJECT_NOT_ALTERNATING 27u
#define MUX_DMA_PHASE_REJECT_COUNT 28u

#define MUX_DMA_PHASE_CONTINUITY_NA 0u
#define MUX_DMA_PHASE_CONTINUITY_CONFIRMED 1u
#define MUX_DMA_PHASE_CONTINUITY_UNKNOWN 2u
#define MUX_DMA_PHASE_CONTINUITY_MISMATCH 3u

// Proven one-step configuration (separate from the judgement formula
// B - MUX_DMA_LANES so a different geometry cannot silently qualify).
#define MUX_DMA_PHASE_PROVEN_PERIOD_N 1944u
#define MUX_DMA_PHASE_PROVEN_COMPARE_K 540u
#define MUX_DMA_PHASE_PROVEN_ADC_HZ 27000000u
#define MUX_DMA_PHASE_PROVEN_HCLK_HZ 216000000u
#define MUX_DMA_PHASE_PROVEN_TMR2_HZ 216000000u
#define MUX_DMA_PHASE_PROVEN_SAMPLE_TIME_CODE 1u
// K + 7 lanes * (7.5 sample + 12.5 conversion) ADC cycles converted
// to TMR2 ticks at 216/27 MHz: 540 + 1120 = 1660.  A lower bound
// excluding physically-too-early values only; never sufficient alone.
#define MUX_DMA_PHASE_STEP0_EARLIEST_CNT 1660u

typedef struct {
  uint32_t period_n;
  uint32_t compare_k;
  uint32_t adc_hz;
  uint32_t hclk_hz;
  uint32_t tmr2_hz;
  uint32_t sample_time_code;
  uint32_t step0_earliest_cnt; // UINT32_MAX when not proven config
  // Precomputed at start (outside the ISR) so the ISR only compares
  // against safe integer bounds: a total observation delta is within
  // one step iff delta <= one_step_max_cycles (unsigned, wrap-safe).
  uint32_t one_step_max_cycles;
  uint32_t frame_cycles;        // 8 steps, for entry-interval buckets
  uint32_t max_interval_cycles; // continuity interval bound (32 steps)
  bool valid;
  bool proven_config;
  bool step0_proven_config; // proven + HCLK/TMR2/sample-time pinned
} mux_dma_phase_config_t;

bool mux_dma_phase_config_init(mux_dma_phase_config_t *config,
                               uint32_t period_n, uint32_t compare_k,
                               uint32_t adc_hz, uint32_t hclk_hz,
                               uint32_t tmr2_hz, uint32_t sample_time_code,
                               uint32_t lanes, uint32_t steps);

// One synchronised attempt with absolute cycle stamps (wrap-safe
// unsigned differences are taken against the first attempt's t0 and
// against the previous observation interval).
typedef struct {
  uint32_t t0_cycle;
  uint32_t t1_cycle;
  uint32_t adc_before;
  uint32_t adc_after;
  uint32_t cnt_before;
  uint32_t cnt_after;
  uint32_t gpio_before;
  uint32_t gpio_after;
  uint32_t odt;
  uint32_t flags_before; // MUX_DMA_EXT_FLAG_* packing
  uint32_t flags_after;
  // B1.1 tail confirmation, read after t1/flags only when CNT_after
  // is near the period boundary, so it never delays the first
  // observation.  tail_valid false = not read (never fabricated).
  uint32_t tail_cnt;
  uint32_t tail_gpio;
  bool tail_valid;
} mux_dma_phase_attempt_t;

typedef struct {
  uint32_t classification; // MUX_DMA_PHASE_CLASS_*
  int32_t position;        // -1 / 0 / +1 when classified
  uint32_t reject_reason;  // MUX_DMA_PHASE_REJECT_* when not classified
  bool coherent;           // stable values, CNT and time in range
  bool phase_candidate;    // candidate phase shape (extra checks pending)
  bool global_reject;      // new completion / DMA error in flags_after
  bool retryable;          // incoherent attempt a re-observation may resolve
  bool boundary_crossed;   // tail read shows the update was crossed
} mux_dma_phase_attempt_result_t;

// Classify one attempt.  first_t0_cycle is the first attempt's t0 of
// this interrupt (total time first t0 -> this t1 must stay < 1 step).
void mux_dma_phase_classify_attempt(
    const mux_dma_phase_config_t *config, uint32_t boundary,
    uint32_t first_t0_cycle, const mux_dma_phase_attempt_t *attempt,
    mux_dma_phase_attempt_result_t *result);

typedef struct {
  const mux_dma_phase_config_t *config;
  bool half_flag;
  bool full_flag;
  bool expected_half;
  bool progressed; // DMA2 HDT evidence, consumed exactly once at entry
  bool dma1_error;
  bool dma2_error;
  bool fault_pending;
  bool initialized; // initial HT/TC verification completed
  bool route_stopped_or_reconfigured;
  bool start_serial_changed;
  // B1 only: the legacy loop stopped before 3 attempts, so a new-
  // judgement rejection may be observation-limited.
  bool additional_observation_possible;
  bool allow_step0_complete; // independent B1.1 experiment flag, default off
  uint32_t start_serial;
  uint32_t attempt_count; // 0..3
  // Previous published frame (same-run context for one-step checks).
  bool prev_valid;
  bool prev_published_normal;
  bool prev_was_one_step;
  bool prev_half_flag;
  bool prev_position_valid;
  bool prev_time_valid;
  int32_t prev_position;
  uint32_t prev_start_serial;
  uint32_t prev_t0_cycle;
  uint32_t prev_t1_cycle;
  uint32_t prev_cnt_after;
  uint32_t prev_attempt_index;
} mux_dma_phase_context_t;

typedef struct {
  bool accepted;
  uint32_t classification;
  int32_t position;
  bool selected_valid;
  uint32_t selected_attempt;
  uint32_t reject_reason;
  bool global_reject;
  bool phase_candidate;
  bool candidate_valid;
  uint32_t candidate_attempt;
  uint32_t continuity_status;
  bool continuity_values_valid;
  int32_t expected_elapsed_ticks;
  int32_t allowed_lo_ticks;
  int32_t allowed_hi_ticks;
  bool additional_observation_needed;
  // The attempt actually evaluated (first coherent / candidate),
  // kept distinct from selected_attempt on rejection.
  bool observed_valid;
  uint32_t observed_attempt;
  uint32_t candidate_classification;
  bool boundary_crossed;
  uint32_t attempt_classifications[3];
  uint32_t attempt_reject_reasons[3];
} mux_dma_phase_selection_t;

// Select the first valid attempt of one interrupt.  Later attempts are
// still scanned for global errors (a later transfer error or next
// completion discards an earlier candidate); a stable disallowed
// position is never waited out beyond the attempts already taken.
void mux_dma_phase_select(const mux_dma_phase_context_t *context,
                          const mux_dma_phase_attempt_t attempts[3],
                          mux_dma_phase_selection_t *selection);

// B1.3: per-attempt evaluation cache so the post-extra selection
// reuses the pre-extra classification / sequence validation /
// candidate continuity check instead of repeating them (the 64-bit
// continuity conversion included).  The cache is only valid for the
// exact attempts[0..valid_count) and context it was filled with;
// mux_dma_phase_select() above stays the reference implementation
// and host tests prove the cached path equivalent field for field.
typedef struct {
  mux_dma_phase_attempt_result_t results[3];
  uint32_t sequence_reject[3]; // per-attempt ADC sequence reject
  uint32_t valid_count;        // attempts[0..valid_count) evaluated
  // Candidate continuity outcome, keyed by attempt index.
  uint32_t candidate_checked_attempt; // UINT32_MAX = none checked
  uint32_t candidate_extra_reject;
  uint32_t candidate_continuity_status;
  bool candidate_continuity_values_valid;
  int32_t candidate_expected_elapsed_ticks;
  int32_t candidate_allowed_lo_ticks;
  int32_t candidate_allowed_hi_ticks;
} mux_dma_phase_select_cache_t;

void mux_dma_phase_select_cache_init(mux_dma_phase_select_cache_t *cache);
// Like mux_dma_phase_select, but attempts below cache->valid_count
// are not re-classified.  Fills the cache up to the context attempt
// count so a later call with more attempts (same context otherwise)
// only evaluates the new ones.
void mux_dma_phase_select_cached(const mux_dma_phase_context_t *context,
                                 const mux_dma_phase_attempt_t attempts[3],
                                 mux_dma_phase_select_cache_t *cache,
                                 mux_dma_phase_selection_t *selection);

// Entry-interval bucket: 0 <8 steps, 1 [8,9), 2 [9,10), 3 >=10 steps.
uint32_t mux_dma_phase_interval_bucket(const mux_dma_phase_config_t *config,
                                       uint32_t interval_cycles);

// Map a phase selection to the existing fault reason/detail/fail-mask
// vocabulary for the B2 fault path and fault capture.
void mux_dma_phase_fault_mapping(const mux_dma_phase_selection_t *selection,
                                 uint32_t *fault_reason_out,
                                 uint32_t *detail_reason_out,
                                 uint32_t *fail_mask_out);

// --- B1 aggregate ------------------------------------------------------------
// Counters and the first-mismatch / first-phase-fault / last-reject
// blocks are since boot: diagnostic RESET does not clear them, so a
// --mux-phase readout after a measurement window still shows the
// denominator.  Unmeasured values (interrupt-disabled sections) keep
// their valid-mask bit clear and read as null, never as zero.

#define MUX_DMA_PHASE_AGG_VERSION 1u
#define MUX_DMA_PHASE_RETRY_CATEGORIES 8u
#define MUX_DMA_PHASE_BLOCK_FIELDS 24u

// Aggregate field indices (u32LE each).  Frozen with the CLI; the
// Python table in scripts/scan_rate_diag.py must match name for name.
// Signed values (positions, tick intervals) are stored as u32 bit
// patterns; selected_attempt uses UINT32_MAX for "none".
enum {
  MUX_DMA_FP_VERSION = 0,
  MUX_DMA_FP_BYTE_LENGTH,
  MUX_DMA_FP_SNAPSHOT_ID,
  MUX_DMA_FP_VALID_MASK_0,
  MUX_DMA_FP_VALID_MASK_1,
  MUX_DMA_FP_VALID_MASK_2,
  MUX_DMA_FP_VALID_MASK_3,
  MUX_DMA_FP_VALID_MASK_4,
  MUX_DMA_FP_ALLOW_ONE_STEP,
  MUX_DMA_FP_LEGACY_COMPARISON_ACTIVE,
  MUX_DMA_FP_MODE,
  MUX_DMA_FP_TOTAL_COMPARISONS,
  MUX_DMA_FP_BOTH_ACCEPT,
  MUX_DMA_FP_BOTH_REJECT,
  MUX_DMA_FP_OLD_ONLY_ACCEPT,
  MUX_DMA_FP_NEW_ONLY_ACCEPT,
  MUX_DMA_FP_ADDITIONAL_OBSERVATION_NEEDED,
  MUX_DMA_FP_NORMAL_SELECTED,
  MUX_DMA_FP_ONE_STEP_PHASE_CANDIDATES,
  MUX_DMA_FP_ONE_STEP_SELECTED,
  MUX_DMA_FP_ONE_STEP_ADOPTED,
  // Normal-record continuity counters are ONE_STEP-only (Fix2 P0):
  // they mirror the extension's one_step_continuity_* values.
  // STEP0_COMPLETE continuity lives only in the extension record.
  MUX_DMA_FP_CONTINUITY_CONFIRMED,
  MUX_DMA_FP_CONTINUITY_UNKNOWN,
  MUX_DMA_FP_CONTINUITY_MISMATCH,
  MUX_DMA_FP_CONSECUTIVE_ONE_STEP_REJECTS,
  MUX_DMA_FP_MAX_ISR_CYCLES,
  MUX_DMA_FP_MAX_ENTRY_TO_FIRST_GPIO_CYCLES,
  MUX_DMA_FP_IRQ_ENTRY_INTERVAL_MIN_CYCLES,
  MUX_DMA_FP_IRQ_ENTRY_INTERVAL_MAX_CYCLES,
  MUX_DMA_FP_IRQ_ENTRY_INTERVAL_LAST_CYCLES,
  MUX_DMA_FP_IRQ_ENTRY_INTERVAL_BUCKET0,
  MUX_DMA_FP_IRQ_ENTRY_INTERVAL_BUCKET1,
  MUX_DMA_FP_IRQ_ENTRY_INTERVAL_BUCKET2,
  MUX_DMA_FP_IRQ_ENTRY_INTERVAL_BUCKET3,
  MUX_DMA_FP_IRQ_DISABLE_MAX_CYCLES,
  MUX_DMA_FP_PUBLISHED_SINCE_RESTART,
  MUX_DMA_FP_CURRENT_START_SERIAL,
  MUX_DMA_FP_CURRENT_ADC_START_PATH,
  MUX_DMA_FP_FIRST_MISMATCH_VALID,
  // Block layout (24 fields), repeated for the three blocks:
  // old_fault_reason, old_detail_reason, old_fail_mask,
  // new_classification, new_reject_reason, selected_attempt,
  // attempt_count, boundary, half_flag, start_serial, entry_cycle,
  // prev_t0_cycle, prev_t1_cycle, prev_cnt_after, prev_position,
  // curr_t0_cycle, curr_t1_cycle, curr_cnt_after, curr_position,
  // expected_elapsed_ticks, allowed_lo_ticks, allowed_hi_ticks,
  // flags_before, flags_after.
  MUX_DMA_FP_FIRST_MISMATCH_BLOCK,
  MUX_DMA_FP_FIRST_PHASE_FAULT_VALID =
      MUX_DMA_FP_FIRST_MISMATCH_BLOCK + MUX_DMA_PHASE_BLOCK_FIELDS,
  MUX_DMA_FP_FIRST_PHASE_FAULT_BLOCK,
  MUX_DMA_FP_LAST_REJECT_VALID =
      MUX_DMA_FP_FIRST_PHASE_FAULT_BLOCK + MUX_DMA_PHASE_BLOCK_FIELDS,
  MUX_DMA_FP_LAST_REJECT_BLOCK,
  MUX_DMA_FP_RETRY_COUNTS =
      MUX_DMA_FP_LAST_REJECT_BLOCK + MUX_DMA_PHASE_BLOCK_FIELDS,
  MUX_DMA_FP_REJECT_REASON_COUNTS =
      MUX_DMA_FP_RETRY_COUNTS + MUX_DMA_PHASE_RETRY_CATEGORIES,
  MUX_DMA_FP_FIELDS =
      MUX_DMA_FP_REJECT_REASON_COUNTS + MUX_DMA_PHASE_REJECT_COUNT,
};
#define MUX_DMA_PHASE_AGG_BYTES (MUX_DMA_FP_FIELDS * 4u)
#define MUX_DMA_PHASE_AGG_PAGES                                                \
  ((MUX_DMA_PHASE_AGG_BYTES + MUX_DMA_PAGE_DATA_BYTES - 1u) /                  \
   MUX_DMA_PAGE_DATA_BYTES)
#define MUX_DMA_PHASE_INFO_BYTES 24u

// ISR path categories for per-path timing (B1.1).  B1.3 Fix1
// defines the measured ISR time on every route identically:
// isr_elapsed_cycles is entry -> exit sampling, taken after the
// judgement/publish/fault work, comparison aggregation, previous
// state preparation and (profile build) segment aggregation.
// Only the minimal ISR-time statistics update
// (mux_dma_phase_note_isr_time), storing that sampled value into
// prev-good, and the CPU interrupt return remain outside it.
// profile_total_cycles is the separate entry -> just-before-
// profile-aggregation range used for segment accounting.
enum {
  MUX_DMA_PHASE_PATH_NORMAL_PUBLISH = 0,
  MUX_DMA_PHASE_PATH_INITIAL_HT_HELD,
  MUX_DMA_PHASE_PATH_FIRST_FAULT,
  MUX_DMA_PHASE_PATH_SECONDARY_FAULT,
  MUX_DMA_PHASE_PATH_COMPARISON_RETRY,
  MUX_DMA_PHASE_PATH_COUNT,
};

// B1.1 extension aggregate (ops 10/11), versioned separately from
// the frozen 596-byte table.  Valid masks mark measured fields;
// unmeasured values (IRQ-disabled time) stay invalid -> null.
#define MUX_DMA_PHASE_EXT_AGG_VERSION 1u
#define MUX_DMA_PHASE_ENTRY_GPIO_BUCKETS 6u
enum {
  MUX_DMA_PX_VERSION = 0,
  MUX_DMA_PX_BYTE_LENGTH,
  MUX_DMA_PX_SNAPSHOT_ID,
  MUX_DMA_PX_VALID_MASK_0,
  MUX_DMA_PX_VALID_MASK_1,
  MUX_DMA_PX_VALID_MASK_2,
  MUX_DMA_PX_ALLOW_STEP0_COMPLETE,
  MUX_DMA_PX_COMPARISON_RETRY_ENABLED,
  MUX_DMA_PX_STEP0_CANDIDATES,
  MUX_DMA_PX_STEP0_CONTINUITY_CONFIRMED,
  MUX_DMA_PX_STEP0_CONTINUITY_UNKNOWN,
  MUX_DMA_PX_STEP0_CONTINUITY_MISMATCH,
  MUX_DMA_PX_STEP0_SELECTED,
  MUX_DMA_PX_STEP0_ADOPTED,
  MUX_DMA_PX_STEP0_BOUNDARY_CROSSED,
  MUX_DMA_PX_ONE_STEP_CANDIDATES,
  MUX_DMA_PX_ONE_STEP_CONTINUITY_CONFIRMED,
  MUX_DMA_PX_ONE_STEP_CONTINUITY_UNKNOWN,
  MUX_DMA_PX_ONE_STEP_CONTINUITY_MISMATCH,
  MUX_DMA_PX_ONE_STEP_SELECTED,
  MUX_DMA_PX_ONE_STEP_ADOPTED,
  MUX_DMA_PX_ADDITIONAL_OBSERVATION_EXECUTED,
  MUX_DMA_PX_ADDITIONAL_OBSERVATION_ATTEMPTS,
  MUX_DMA_PX_ADDITIONAL_OBSERVATION_RECOVERED,
  MUX_DMA_PX_ADDITIONAL_OBSERVATION_UNCONFIRMED,
  MUX_DMA_PX_ADDITIONAL_OBSERVATION_MAX_CYCLES,
  MUX_DMA_PX_ENTRY_GPIO_COUNT,
  MUX_DMA_PX_ENTRY_GPIO_MAX_CYCLES,
  MUX_DMA_PX_ENTRY_GPIO_BUCKETS, // 6 buckets: <=200/400/600/800/1200/>1200
  MUX_DMA_PX_PATH_COUNTS =
      MUX_DMA_PX_ENTRY_GPIO_BUCKETS + MUX_DMA_PHASE_ENTRY_GPIO_BUCKETS,
  MUX_DMA_PX_PATH_MAX_CYCLES =
      MUX_DMA_PX_PATH_COUNTS + MUX_DMA_PHASE_PATH_COUNT,
  MUX_DMA_PX_PATH_OVER_PERIOD =
      MUX_DMA_PX_PATH_MAX_CYCLES + MUX_DMA_PHASE_PATH_COUNT,
  MUX_DMA_PX_FIRST_STEP0_VALID =
      MUX_DMA_PX_PATH_OVER_PERIOD + MUX_DMA_PHASE_PATH_COUNT,
  MUX_DMA_PX_FIRST_STEP0_BLOCK,
  MUX_DMA_PX_FIELDS =
      MUX_DMA_PX_FIRST_STEP0_BLOCK + MUX_DMA_PHASE_BLOCK_FIELDS,
};
#define MUX_DMA_PHASE_EXT_AGG_BYTES (MUX_DMA_PX_FIELDS * 4u)
#define MUX_DMA_PHASE_EXT_AGG_PAGES                                            \
  ((MUX_DMA_PHASE_EXT_AGG_BYTES + MUX_DMA_PAGE_DATA_BYTES - 1u) /              \
   MUX_DMA_PAGE_DATA_BYTES)


// --- B1.2 early re-observation ------------------------------------------
// In the C1 comparison build (HMK_MUX_DMA_ALLOW_ONE_STEP=0) the extra
// comparison observation runs immediately after the legacy loop stops,
// before context build / packing / judgement, so the decision costs as
// little of the one-step budget as possible.  The legacy judgement,
// publish permission, prev-good and first-fault capture keep using the
// frozen legacy attempt list only; a comparison recovery never changes
// publish permission.  Total attempts (legacy + extra) stay <= 3 and
// the first t0 is the only deadline origin (elapsed <=
// one_step_max_cycles, i.e. 1943 ok / 1944 not recovered at N=1944).

// Early-decision actions, in skipped-main-cause priority order:
// global anomaly, not re-observable, prior stable value, attempt cap,
// deadline before start; otherwise re-observe.
enum {
  MUX_DMA_EARLY_REOBSERVE = 0,
  MUX_DMA_EARLY_FORBIDDEN_GLOBAL,
  MUX_DMA_EARLY_NOT_REOBSERVABLE,
  MUX_DMA_EARLY_STOP_STABLE,
  MUX_DMA_EARLY_CAP,
  MUX_DMA_EARLY_DEADLINE_BEFORE_START,
};

// Primary re-observation cause (single), priority ADC change, then
// GPIO change, then CNT wrap.  Cause bits may combine.
enum {
  MUX_DMA_EARLY_CAUSE_NONE = 0,
  MUX_DMA_EARLY_CAUSE_ADC_CHANGE,
  MUX_DMA_EARLY_CAUSE_GPIO_CHANGE,
  MUX_DMA_EARLY_CAUSE_CNT_WRAP,
};

#define MUX_DMA_EARLY_BIT_ADC_CHANGE (1u << 0)
#define MUX_DMA_EARLY_BIT_GPIO_CHANGE (1u << 1)
#define MUX_DMA_EARLY_BIT_CNT_WRAP (1u << 2)
#define MUX_DMA_EARLY_BIT_ADC_INCREASE (1u << 3)
#define MUX_DMA_EARLY_BIT_GPIO_INCREASE (1u << 4)
#define MUX_DMA_EARLY_BIT_CNT_OUT_OF_RANGE (1u << 5)
#define MUX_DMA_EARLY_BIT_HALF_CROSSING (1u << 6)
#define MUX_DMA_EARLY_BIT_RANGE (1u << 7)
#define MUX_DMA_EARLY_BIT_GLOBAL (1u << 8)
#define MUX_DMA_EARLY_BIT_STABLE (1u << 9)
#define MUX_DMA_EARLY_BIT_TIME_LIMIT (1u << 10)
// B1.2 Fix1: deadline expired before an extra attempt started.
// Distinct from TIME_LIMIT, which only marks an attempt that was
// actually read and whose t1 crossed the deadline.
#define MUX_DMA_EARLY_BIT_DEADLINE_BEFORE_START (1u << 11)

// Inputs are the raw attempts exactly as read (ext attempt unit:
// entry-relative t0/t1 deltas plus ADC/GPIO/CNT before/after and ODT)
// and the packed flags_after per attempt.  The ISR and the host tests
// call this same function; counter-only writes cannot verify order.
typedef struct {
  const mux_dma_phase_config_t *config;
  uint32_t boundary; // 56 (HT) or 112 (TC)
  uint32_t attempt_count; // 0..3
  const mux_dma_ext_attempt_t *attempts;
  const uint32_t *flags_after; // MUX_DMA_EXT_FLAG_* per attempt
  bool half_flag;
  bool full_flag;
  bool expected_half;
  bool progressed; // DMA2 HDT evidence at entry
  bool dma1_error;
  bool dma2_error;
  bool fault_pending;
  bool route_stopped_or_reconfigured;
  bool start_serial_changed;
  uint32_t first_t0_cycle; // deadline origin, never updated
  uint32_t now_cycle;      // decision time
} mux_dma_early_input_t;

typedef struct {
  uint32_t action;        // MUX_DMA_EARLY_*
  uint32_t primary_cause; // MUX_DMA_EARLY_CAUSE_*
  uint32_t cause_bits;    // MUX_DMA_EARLY_BIT_*
  uint32_t detail_reason; // MUX_DMA_PHASE_REJECT_* for the main cause
  uint32_t stable_attempt; // first stable attempt, UINT32_MAX if none
  bool deadline_exceeded_during; // some attempt t1 past the deadline
} mux_dma_early_decision_t;

// Decide whether one more comparison observation may be taken.  This
// only gates the extra read; it never simplifies or replaces the
// final phase judgement (mux_dma_phase_select).  All anomalies are
// collected (no ADC-first early return masking simultaneous GPIO /
// CNT / flag anomalies); global and not-re-observable conditions
// outrank a re-observation cause, and the first stable attempt stops
// the extra observation even when another attempt was unstable.
void mux_dma_early_decide(const mux_dma_early_input_t *input,
                          mux_dma_early_decision_t *decision);

// B1.3 lightweight early decision for the ISR: the invariant part
// (config bounds, boundary, entry global premises) is prepared once
// per interrupt, so each re-observation decision only scans the
// attempts and the two premises that can still change (route /
// start_serial).  Same decision logic as mux_dma_early_decide()
// (shared core; host tests prove equivalence), without rebuilding
// the input struct or re-deriving the entry premises per attempt.
typedef struct {
  uint32_t boundary;
  uint32_t period_n;
  uint32_t one_step_max_cycles;
  uint32_t global_reason; // entry premises, MUX_DMA_PHASE_REJECT_*
  bool valid;             // config present and valid
} mux_dma_early_state_t;

void mux_dma_early_state_init(mux_dma_early_state_t *state,
                              const mux_dma_phase_config_t *config,
                              uint32_t boundary, bool half_flag,
                              bool full_flag, bool expected_half,
                              bool progressed, bool dma1_error,
                              bool dma2_error, bool fault_pending);
// now_elapsed_cycles is now - first t0 (unsigned, wrap-safe);
// attempts carry entry-relative t0/t1 deltas like the reference.
void mux_dma_early_decide_fast(const mux_dma_early_state_t *state,
                               const mux_dma_ext_attempt_t *attempts,
                               const uint32_t *flags_after,
                               uint32_t attempt_count,
                               bool route_stopped_or_serial_changed,
                               uint32_t now_elapsed_cycles,
                               mux_dma_early_decision_t *decision);

// Retry statistics main causes (skipped / unresolved), exclusive.
enum {
  MUX_DMA_RETRY_MAIN_NONE = 0,
  MUX_DMA_RETRY_MAIN_GLOBAL,
  MUX_DMA_RETRY_MAIN_NOT_REOBSERVABLE,
  MUX_DMA_RETRY_MAIN_STABLE,
  MUX_DMA_RETRY_MAIN_CAP,
  MUX_DMA_RETRY_MAIN_DEADLINE_BEFORE_START,
  MUX_DMA_RETRY_MAIN_DEADLINE_DURING,
  MUX_DMA_RETRY_MAIN_DEADLINE_NEXT_START,
  MUX_DMA_RETRY_MAIN_STABLE_REJECT,
  MUX_DMA_RETRY_MAIN_OTHER,
};

// B1.2 retry record (ops 12/13), versioned separately from the
// frozen 596/296-byte tables.  First-evidence blocks (first skipped /
// first unresolved / first recovered) each hold 47 fields:
//   valid, half_flag, start_serial, legacy_count, phase_count,
//   pre_reject_reason, post_reject_reason, post_classification,
//   main_cause, cause_bits, decision_delta_cycles (first decision
//   minus first t0), extra_start_delta_cycles (first extra t0 minus
//   first t0, UINT32_MAX when no extra), final_t1_delta_cycles,
//   valid_mask, then 3 attempts x 11 fields (t0_delta, t1_delta
//   relative to first t0, adc_before, adc_after, gpio_before,
//   gpio_after, cnt_before, cnt_after, odt, flags_before,
//   flags_after).  Attempt slots at/after phase_count are invalid
//   (valid_mask bit clear) and read as null.
#define MUX_DMA_PHASE_RETRY_AGG_VERSION 1u
#define MUX_DMA_PHASE_RETRY_EVIDENCE_FIELDS 47u
#define MUX_DMA_PHASE_RETRY_EVIDENCE_ATTEMPT_FIELDS 11u
enum {
  MUX_DMA_PR_VERSION = 0,
  MUX_DMA_PR_BYTE_LENGTH,
  MUX_DMA_PR_SNAPSHOT_ID,
  MUX_DMA_PR_VALID_MASK_0,
  MUX_DMA_PR_VALID_MASK_1,
  MUX_DMA_PR_VALID_MASK_2,
  MUX_DMA_PR_VALID_MASK_3,
  MUX_DMA_PR_VALID_MASK_4,
  MUX_DMA_PR_VALID_MASK_5,
  MUX_DMA_PR_VALID_MASK_6,
  MUX_DMA_PR_VALID_MASK_7,
  MUX_DMA_PR_VALID_MASK_8,
  MUX_DMA_PR_ALLOW_ONE_STEP,
  MUX_DMA_PR_ALLOW_STEP0_COMPLETE,
  MUX_DMA_PR_COMPARISON_RETRY_ENABLED,
  MUX_DMA_PR_PRE_OLD_ONLY,
  MUX_DMA_PR_POST_OLD_ONLY,
  MUX_DMA_PR_PRE_OLD_ONLY_REJECT_COUNTS,
  MUX_DMA_PR_POST_OLD_ONLY_REJECT_COUNTS =
      MUX_DMA_PR_PRE_OLD_ONLY_REJECT_COUNTS + MUX_DMA_PHASE_REJECT_COUNT,
  MUX_DMA_PR_REQUESTED =
      MUX_DMA_PR_POST_OLD_ONLY_REJECT_COUNTS + MUX_DMA_PHASE_REJECT_COUNT,
  MUX_DMA_PR_EXECUTED,
  MUX_DMA_PR_ATTEMPTS,
  MUX_DMA_PR_SKIPPED_GLOBAL,
  MUX_DMA_PR_SKIPPED_NOT_REOBSERVABLE,
  MUX_DMA_PR_SKIPPED_STABLE,
  MUX_DMA_PR_SKIPPED_CAP,
  MUX_DMA_PR_SKIPPED_DEADLINE_BEFORE_START,
  MUX_DMA_PR_SKIPPED_OTHER,
  MUX_DMA_PR_SKIPPED_OTHER_DETAIL,
  MUX_DMA_PR_RECOVERED,
  MUX_DMA_PR_UNRESOLVED,
  MUX_DMA_PR_UNRESOLVED_GLOBAL,
  MUX_DMA_PR_UNRESOLVED_DEADLINE_DURING,
  MUX_DMA_PR_UNRESOLVED_DEADLINE_NEXT_START,
  MUX_DMA_PR_UNRESOLVED_STABLE_REJECT,
  MUX_DMA_PR_UNRESOLVED_CAP,
  MUX_DMA_PR_UNRESOLVED_OTHER,
  MUX_DMA_PR_UNEXPECTED_EXTRA,
  MUX_DMA_PR_RECOVERED_NORMAL,
  MUX_DMA_PR_RECOVERED_STEP0,
  MUX_DMA_PR_RECOVERED_ONE_STEP,
  MUX_DMA_PR_IDENTITIES_OK,
  MUX_DMA_PR_ENTRY_TO_T0_MAX_CYCLES,
  MUX_DMA_PR_T0_TO_FIRST_GPIO_MAX_CYCLES,
  MUX_DMA_PR_FIRST_T1_TO_DECISION_MAX_CYCLES,
  MUX_DMA_PR_FIRST_T0_TO_FINAL_T1_MAX_CYCLES,
  MUX_DMA_PR_RETRY_ISR_COUNT,
  MUX_DMA_PR_RETRY_ISR_MAX_CYCLES,
  // entry -> first GPIO > 1200 cycles by route (normal publish,
  // initial HT held, first fault, secondary fault); re-observation
  // presence is a separate axis (retry_isr_count).
  MUX_DMA_PR_ENTRY_GPIO_OVER1200_ROUTE,
  MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_CYCLES =
      MUX_DMA_PR_ENTRY_GPIO_OVER1200_ROUTE + 4u,
  MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_ROUTE,
  MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_INTERVAL_CYCLES,
  MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_CMD_ID,
  MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_CMD_OP,
  MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_CMD_PAGE,
  MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_CMD_IN_PROGRESS,
  MUX_DMA_PR_FIRST_SKIPPED_BLOCK,
  MUX_DMA_PR_FIRST_UNRESOLVED_BLOCK =
      MUX_DMA_PR_FIRST_SKIPPED_BLOCK + MUX_DMA_PHASE_RETRY_EVIDENCE_FIELDS,
  MUX_DMA_PR_FIRST_RECOVERED_BLOCK =
      MUX_DMA_PR_FIRST_UNRESOLVED_BLOCK +
      MUX_DMA_PHASE_RETRY_EVIDENCE_FIELDS,
  MUX_DMA_PR_FIELDS = MUX_DMA_PR_FIRST_RECOVERED_BLOCK +
                      MUX_DMA_PHASE_RETRY_EVIDENCE_FIELDS,
};
#define MUX_DMA_PHASE_RETRY_AGG_BYTES (MUX_DMA_PR_FIELDS * 4u)
#define MUX_DMA_PHASE_RETRY_AGG_PAGES                                          \
  ((MUX_DMA_PHASE_RETRY_AGG_BYTES + MUX_DMA_PAGE_DATA_BYTES - 1u) /             \
   MUX_DMA_PAGE_DATA_BYTES)

typedef struct {
  bool legacy_known;    // false on the B2 success path (no double judge)
  bool legacy_accepted; // final legacy outcome (incl. post-copy guard)
  bool outcome_fault;   // this interrupt ends in fault/fallback
  const mux_dma_verdict_t *legacy_verdict;
  const mux_dma_phase_context_t *context;
  const mux_dma_phase_attempt_t *attempts;
  const mux_dma_phase_selection_t *selection;
  uint32_t entry_cycle;
  // B1.1 comparison-side additional observation actually executed
  // (attempts beyond the frozen legacy attempt list).
  uint32_t additional_observation_attempts;
  uint32_t additional_observation_cycles;
  bool additional_observation_recovered;
  bool comparison_retry_enabled;
  // B1.2: pre-extra selection (legacy attempts only, same previous
  // state as the post-extra selection) and the early-observation
  // outcome.  legacy_count freezes the legacy attempt list inside
  // attempts[0..context->attempt_count).  Timing deltas are cycle
  // differences; UINT32_MAX marks an unobtained value.
  const mux_dma_phase_selection_t *pre_selection;
  uint32_t legacy_count;
  uint32_t early_action;        // final MUX_DMA_EARLY_* decision
  uint32_t early_primary_cause; // MUX_DMA_EARLY_CAUSE_*
  uint32_t early_cause_bits;    // MUX_DMA_EARLY_BIT_*
  uint32_t early_detail_reason; // MUX_DMA_PHASE_REJECT_*
  uint32_t entry_to_t0_cycles;
  uint32_t t0_to_first_gpio_cycles;
  uint32_t first_t1_to_decision_cycles;
  // Evidence timing (Fix1 P1): decision_delta_cycles is the first
  // early-decision time minus the first t0;
  // extra_start_delta_cycles is the actual first extra attempt
  // start (its re-sampled t0) minus the first t0, UINT32_MAX when
  // no extra attempt started.  When the start gate stops an extra
  // attempt, the expired re-sample is not stored: the first
  // decision time and any earlier extra start are what remain.
  uint32_t decision_delta_cycles;
  uint32_t extra_start_delta_cycles;
} mux_dma_phase_note_t;

// Record one interrupt's comparison.  Called exactly once per mux DMA
// interrupt judgement (held initial HT included).
void mux_dma_phase_note_comparison(const mux_dma_phase_note_t *note);
// ISR timing maxima (every mux ISR exit, fault paths included) and
// entry-interval distribution (interval from the previous mux ISR
// entry; bucket from mux_dma_phase_interval_bucket()).
// route is the underlying ISR route (NORMAL_PUBLISH / INITIAL_HT_HELD
// / FIRST_FAULT / SECONDARY_FAULT); comparison_retry is the separate
// re-observation axis.  The extension path counters keep their B1.1
// meaning (retry ISRs collapse into COMPARISON_RETRY there), while
// the retry record counts entry->GPIO > 1200 per route.
void mux_dma_phase_note_isr_time(uint32_t elapsed_cycles,
                                 uint32_t entry_to_first_gpio_cycles,
                                 uint32_t route, bool comparison_retry);
// Entry -> first GPIO fixed bucket: <=200/400/600/800/1200/>1200.
uint32_t mux_dma_phase_entry_gpio_bucket(uint32_t cycles);
// True when a comparison-side re-observation may still start: total
// time from the first t0 stays strictly below one step.
bool mux_dma_phase_additional_observation_allowed(
    const mux_dma_phase_config_t *config, uint32_t first_t0_cycle,
    uint32_t now_cycle);
void mux_dma_phase_note_entry_interval(uint32_t interval_cycles,
                                       uint32_t bucket);
// Op 8: snapshot BOTH aggregates (normal 596 B and extension
// 296 B) in one read section under the aggregate update sequence
// (same even sequence before/after, at most 16 tries shared) and
// answer the info block; only on success are the common snapshot
// id and both valid states published.  Op 9: page the normal
// record out by snapshot id.
bool mux_dma_command_phase_snapshot(uint32_t current_start_serial,
                                    uint32_t current_adc_start_path,
                                    uint8_t *payload);
bool mux_dma_command_phase_page(uint16_t page_index,
                                uint32_t expected_snapshot_id,
                                uint8_t *payload);
// Ops 10/11: B1.1 extension header/page for the record committed
// by op 8.  Op 10 never re-aggregates, re-numbers or substitutes
// the current reset_id; before any successful op 8 (or after a
// diagnostic RESET) it returns false and no partial data is
// answered.  Pages are immutable per id.
bool mux_dma_command_phase_ext_snapshot(uint8_t *payload);
bool mux_dma_command_phase_ext_page(uint16_t page_index,
                                    uint32_t expected_snapshot_id,
                                    uint8_t *payload);
// Ops 12/13: B1.2 retry header/page for the record committed by
// op 8 (same atomic finalize window as the normal and extension
// records).  Op 12 never re-aggregates; before any successful op 8
// (or after a diagnostic RESET) it returns false.
bool mux_dma_command_phase_retry_snapshot(uint8_t *payload);
bool mux_dma_command_phase_retry_page(uint16_t page_index,
                                      uint32_t expected_snapshot_id,
                                      uint8_t *payload);

// --- B1.3 ISR segment profile + retry-follow (ops 14/15) -----------
// Segment ids in actual ISR order.  B1.3 Fix1 F1 defines the
// segments as exclusive intervals on one timeline (no overlap,
// no double counting on any route):
//   T0  entry -> first observation start
//   T1  first observation start -> last legacy t1
//   T2  last legacy t1 -> first early-decision sampling
//   T3  each early-decision sampling -> extra observation start,
//       or -> early-decision end when no extra attempt starts
//       (stable / not re-observable / global / cap / deadline);
//       summed over decisions.  This is the decision latency
//       before an extra start, not the whole retry delay.
//   T4  each extra observation start -> its t1, summed
//   T5  early re-observation processing end -> comparison data
//       (context/packing/observation) built; the processing-end
//       sample is taken when the early loop exits (the deadline
//       gate sample itself on a deadline break, the legacy t1 in
//       builds without the early loop), never the final t1, so
//       T2/T3 time cannot reappear inside T5
//   T6  legacy evaluate, T7 pre select, T8 post select extra work
//   T9  diagnostics aggregation (note_comparison)
//   T10 staging copy + publish guard, and the commit store
//   T11 residual: profile_total - sum(valid T0..T10)
// Per-segment counts say how often each ran.  Independent
// segment maxima must not be summed into one ISR time: the
// at_max_isr fields carry the segment values of the single
// longest profiled ISR instead, and for a normal sample they
// sum exactly to profile_max_isr_total_cycles.  Cumulative
// cycles are 64-bit (lo/hi field pair) so they cannot wrap
// inside a measurement window.
enum {
  MUX_DMA_PROFILE_T0_ENTRY_TO_FIRST_OBS = 0,
  MUX_DMA_PROFILE_T1_LEGACY_OBS,
  MUX_DMA_PROFILE_T2_OBS_END_TO_DECISION,
  MUX_DMA_PROFILE_T3_DECISION_TO_EXTRA,
  MUX_DMA_PROFILE_T4_EXTRA_OBS,
  MUX_DMA_PROFILE_T5_BUILD,
  MUX_DMA_PROFILE_T6_LEGACY_JUDGE,
  MUX_DMA_PROFILE_T7_PRE_SELECT,
  MUX_DMA_PROFILE_T8_POST_SELECT,
  MUX_DMA_PROFILE_T9_DIAGNOSTICS,
  MUX_DMA_PROFILE_T10_STAGE_PUBLISH,
  MUX_DMA_PROFILE_T11_OTHER,
  MUX_DMA_PROFILE_SEGMENT_COUNT,
};

typedef struct {
  uint32_t segments[MUX_DMA_PROFILE_SEGMENT_COUNT];
  uint32_t segment_valid_mask; // bit per executed segment
  // profile_total_cycles: entry -> just before profile
  // aggregation (NOT the ISR exit time; see path comment above).
  uint32_t total_cycles;
  uint32_t extra_attempt_max_cycles; // UINT32_MAX = no extra attempt
  uint32_t extra_attempt_count;
  // B1.3 Fix1 F1: accounted_cycles is the sum of the valid
  // T0..T10 segments.  over_accounted marks accounted > total:
  // such a sample is an accounting anomaly, is excluded from
  // every segment aggregate and is counted separately instead of
  // silently clamping T11 to zero.
  uint32_t accounted_cycles;
  bool over_accounted;
} mux_dma_phase_profile_sample_t;

// Common profile-boundary finalisation shared by the ISR and the
// host tests (mock-clock timelines feed the same function):
// computes accounted = sum(valid T0..T10), sets
// T11 = profile_total_cycles - accounted and total_cycles, and
// returns false with over_accounted set when accounted exceeds
// the total (T11 is then invalid, never a clamped zero presented
// as a normal residual).
bool mux_dma_phase_profile_finalize(
    mux_dma_phase_profile_sample_t *sample,
    uint32_t profile_total_cycles);
// ISR exit elapsed from two cycle-counter samples (unsigned
// difference, wrap-safe) and the period-budget judgement on that
// exit time: >= 8 * 1944 = 15552 cycles is an overrun, 15551 is
// within budget.  The profile total alone never decides this.
uint32_t mux_dma_phase_isr_elapsed_cycles(uint32_t entry_cycle,
                                          uint32_t exit_cycle);
bool mux_dma_phase_isr_over_period(uint32_t isr_elapsed_cycles);

// Aggregate one profiled ISR.  Only called from the ISR in the
// MUX_DMA_PHASE_PROFILE_ENABLED build; the aggregation itself is
// always compiled so host tests cover it.  Over-accounted
// samples only bump the anomaly counter.
void mux_dma_phase_note_profile(
    const mux_dma_phase_profile_sample_t *sample);

// B1.3 record (ops 14/15), versioned separately from the frozen
// tables.  Profile segment fields are valid only when
// profile_enabled=1 and at least one ISR was profiled; the
// retry-follow counters are measured in every comparison build.
// Retry-follow association: the interrupt immediately after a
// re-observation ISR, same reset_id and start_serial, no
// re-initialisation in between (a serial change or diagnostic
// RESET breaks the association without counting).  Association is
// correlation evidence, not proof of causation.
#define MUX_DMA_PHASE_B13_AGG_VERSION 1u
#define MUX_DMA_PHASE_B13_FOLLOW_BLOCK_FIELDS 28u
enum {
  MUX_DMA_PB_VERSION = 0,
  MUX_DMA_PB_BYTE_LENGTH,
  MUX_DMA_PB_SNAPSHOT_ID,
  MUX_DMA_PB_VALID_MASK_0,
  MUX_DMA_PB_VALID_MASK_1,
  MUX_DMA_PB_VALID_MASK_2,
  MUX_DMA_PB_VALID_MASK_3,
  MUX_DMA_PB_PROFILE_ENABLED,
  MUX_DMA_PB_ALLOW_ONE_STEP,
  MUX_DMA_PB_ALLOW_STEP0_COMPLETE,
  MUX_DMA_PB_COMPARISON_RETRY_ENABLED,
  // Per segment: count, max_cycles, cumulative_lo, cumulative_hi,
  // at_max_isr_cycles.
  MUX_DMA_PB_SEGMENTS,
  MUX_DMA_PB_PROFILE_MAX_ISR_TOTAL_CYCLES =
      MUX_DMA_PB_SEGMENTS + MUX_DMA_PROFILE_SEGMENT_COUNT * 5u,
  MUX_DMA_PB_PROFILE_ISR_COUNT,
  MUX_DMA_PB_EXTRA_ATTEMPT_MAX_CYCLES,
  MUX_DMA_PB_EXTRA_ATTEMPT_TOTAL_COUNT,
  MUX_DMA_PB_RETRY_FOLLOW_COUNT,
  MUX_DMA_PB_RETRY_FOLLOW_FAULT_COUNT,
  MUX_DMA_PB_RETRY_FOLLOW_GPIO_RANGE,
  MUX_DMA_PB_RETRY_FOLLOW_ADC_RANGE,
  MUX_DMA_PB_RETRY_FOLLOW_ORDER,
  MUX_DMA_PB_RETRY_FOLLOW_INTERVAL_MAX_CYCLES,
  MUX_DMA_PB_RETRY_FOLLOW_PREV_ISR_MAX_CYCLES,
  MUX_DMA_PB_RETRY_FOLLOW_ENTRY_TO_GPIO_MAX_CYCLES,
  // First retry-follow fault pair block (28 fields):
  // valid, start_serial, reset_id, prev_entry_cycle,
  // prev_isr_cycles, prev_half_flag, prev_extra_attempts,
  // prev_early_cause_bits, prev_decision_delta_cycles,
  // prev_extra_start_delta_cycles, prev_legacy_accepted,
  // prev_post_reject_reason, follow_entry_cycle,
  // follow_interval_cycles, follow_entry_to_gpio_cycles,
  // follow_half_flag, follow_legacy_fault_reason,
  // follow_legacy_detail_reason, follow_phase_reject_reason,
  // follow_outcome_fault, follow_attempt_count, follow_adc_before,
  // follow_gpio_before, follow_gpio_after, follow_odt,
  // follow_cnt_after, follow_flags_after, valid_mask.
  // valid_mask bits mark obtained fields; the rest read as null.
  MUX_DMA_PB_FIRST_FOLLOW_FAULT_BLOCK,
  MUX_DMA_PB_FIELDS = MUX_DMA_PB_FIRST_FOLLOW_FAULT_BLOCK +
                      MUX_DMA_PHASE_B13_FOLLOW_BLOCK_FIELDS,
};
// B1.3 Fix1 F1 anomaly count without a layout change: the
// record has 111 fields, so valid_mask_3 bits 15..31 are spare.
// Bit 15 marks the encoding present (Fix1 firmware; older B1.3
// firmware leaves it clear and the count reads as unmeasured),
// bits 16..31 carry the over-accounted sample count, saturating
// at 65535.  OP14/15 ids, version, byte length and every field
// offset are unchanged.
#define MUX_DMA_PB_PROFILE_ANOMALY_PRESENT_BIT (1u << 15)
#define MUX_DMA_PB_PROFILE_ANOMALY_COUNT_SHIFT 16u
#define MUX_DMA_PB_PROFILE_ANOMALY_COUNT_MAX 0xFFFFu
#define MUX_DMA_PHASE_B13_AGG_BYTES (MUX_DMA_PB_FIELDS * 4u)
#define MUX_DMA_PHASE_B13_AGG_PAGES                                            \
  ((MUX_DMA_PHASE_B13_AGG_BYTES + MUX_DMA_PAGE_DATA_BYTES - 1u) /              \
   MUX_DMA_PAGE_DATA_BYTES)

// Ops 14/15: B1.3 header/page for the record committed by op 8
// (same atomic finalize window as the other three records).
bool mux_dma_command_phase_b13_snapshot(uint8_t *payload);
bool mux_dma_command_phase_b13_page(uint16_t page_index,
                                    uint32_t expected_snapshot_id,
                                    uint8_t *payload);

// --- Publication transaction (B2) -------------------------------------------
// Staging holds exactly the completed half (56 halfwords).  The caller
// checks for a new completion / DMA error / fault_pending / route or
// start_serial change after the copy and again immediately before
// publishing; on any failure it discards the staging and nothing the
// reader references has been touched.  Commit stores the frame (the
// callback records the full-scan generation), then increments the
// published counters and, only for an actually adopted candidate
// route, the adopted counter -- each exactly once, no dummy
// generation.
//
// The publish route is the ground the frame is actually published
// on, kept distinct from the comparison classification: in B1.1
// the legacy judgement publishes (LEGACY) even when the comparison
// selected a STEP0_COMPLETE / ONE_STEP candidate, and such a
// publication must never count as an adoption.
typedef enum {
  MUX_DMA_PUBLISH_ROUTE_INVALID = 0,
  MUX_DMA_PUBLISH_ROUTE_LEGACY,        // legacy judgement (B1.1)
  MUX_DMA_PUBLISH_ROUTE_NORMAL,        // new judgement, normal phase
  MUX_DMA_PUBLISH_ROUTE_ONE_STEP,      // new judgement, adopted +1
  MUX_DMA_PUBLISH_ROUTE_STEP0_COMPLETE // new judgement, adopted step 0
} mux_dma_publish_route_t;

// Decide the actual publish route.  legacy_publish (B1.1) always
// yields LEGACY regardless of the comparison selection, which is
// preserved untouched for the aggregate.  Otherwise the route
// comes from the accepted selection, gated by the independent
// allow flags: allowing ONE_STEP never allows STEP0_COMPLETE.
// Anything else is INVALID and must be refused before publishing.
mux_dma_publish_route_t mux_dma_publish_route_decide(
    bool legacy_publish, const mux_dma_phase_selection_t *selection,
    bool allow_one_step, bool allow_step0_complete);

typedef void (*mux_dma_store_frame_fn)(void *ctx,
                                       const uint16_t frame[MUX_DMA_STEPS]
                                                           [MUX_DMA_LANES]);
void mux_dma_stage_completed_half(const volatile uint16_t *completed_half);
bool mux_dma_staging_valid(void);
void mux_dma_discard_staged(void);
// False (staging discarded, nothing stored or counted) when the
// staging is invalid, the store callback is missing, or the route
// is INVALID.  The adopted counter moves only after a valid
// staging passed the caller's guards and store + generation
// update completed here.
bool mux_dma_commit_staged(mux_dma_publish_route_t route,
                           mux_dma_store_frame_fn store,
                           void *ctx);

// published_since_restart: per-start_serial counter immune to the
// diagnostic RESET (which clears the window published_generations).
// Restart -> 100 published -> RESET -> 3 published reads 103.
void mux_dma_note_restart(void);
void mux_dma_note_published(void);
uint32_t mux_dma_published_since_restart(void);
bool mux_dma_published_since_restart_valid(void);

// Host command context, published through a double buffer: the single
// writer (command processing) fills the inactive copy and release-
// stores the index; the ISR / fault packer acquire-loads the index
// and reads only the completed copy, never waiting for the writer.
typedef struct {
  uint32_t id;
  uint32_t op;
  uint32_t page;
  uint32_t start_cycle;
  uint32_t end_cycle;
  uint32_t commit_id;
  uint32_t commit_count;
  bool seen;
  bool page_valid;
  bool in_progress;
  bool end_valid;
} mux_dma_command_context_t;

// Raw first-fault capture.  Filled where the fault is detected (the
// DMA ISRs included); packing into the v1 + extension field tables
// and the final VALID publish happen outside the ISR.  valid_flags
// marks which optional groups were actually observed.
#define MUX_DMA_CAPTURE_VALID_ENTRY (1u << 0)
#define MUX_DMA_CAPTURE_VALID_PREV_GOOD (1u << 1)
#define MUX_DMA_CAPTURE_VALID_FIRST_HT_PENDING (1u << 2)
#define MUX_DMA_CAPTURE_VALID_EXPECT (1u << 3)
#define MUX_DMA_CAPTURE_VALID_DMA1_FLAGS (1u << 4)
#define MUX_DMA_CAPTURE_VALID_ADC_REMAINING (1u << 5)
#define MUX_DMA_CAPTURE_VALID_DMA2_FLAGS (1u << 6)
#define MUX_DMA_CAPTURE_VALID_ATTEMPTS (1u << 7)
#define MUX_DMA_CAPTURE_VALID_GPIO_RAW (1u << 8)
#define MUX_DMA_CAPTURE_VALID_ODT_FINAL (1u << 9)
#define MUX_DMA_CAPTURE_VALID_CNT_FINAL (1u << 10)
#define MUX_DMA_CAPTURE_VALID_GPIO_NORMALIZED (1u << 11)
#define MUX_DMA_CAPTURE_VALID_PERIOD (1u << 12)
#define MUX_DMA_CAPTURE_VALID_POST_COPY_FLAGS (1u << 13)
#define MUX_DMA_CAPTURE_VALID_AT_DETECT (1u << 14)
#define MUX_DMA_CAPTURE_VALID_DMA2_AT_DETECT (1u << 15)
#define MUX_DMA_CAPTURE_VALID_TIMEOUT (1u << 16)
#define MUX_DMA_CAPTURE_VALID_EXT_ATTEMPTS (1u << 17)
#define MUX_DMA_CAPTURE_VALID_HW_JUDGEMENT (1u << 18)
#define MUX_DMA_CAPTURE_VALID_NEW_VERDICT (1u << 19)
#define MUX_DMA_CAPTURE_VALID_PUBLISHED_SINCE_RESTART (1u << 20)
#define MUX_DMA_CAPTURE_VALID_ADC_AT_DETECT (1u << 21)
#define MUX_DMA_CAPTURE_VALID_ODT_CNT_AT_DETECT (1u << 22)

typedef struct {
  uint32_t valid_flags;
  uint32_t source;
  uint32_t stage;
  uint32_t fault_reason;
  uint32_t detail_reason;
  uint32_t fail_mask;
  uint32_t uptime_ms;
  uint32_t entry_cycle;
  uint32_t detect_cycle;
  // Previous good frame (same start_serial only).
  uint32_t prev_good_entry_cycle;
  uint32_t prev_good_isr_cycles;
  uint32_t prev_good_flags;
  uint32_t prev_good_adc_remaining;
  uint32_t prev_good_gpio_remaining;
  uint32_t prev_good_odt;
  uint32_t prev_good_timer_count;
  uint32_t prev_good_published;
  uint32_t prev_good_t0_cycle;
  uint32_t prev_good_adc_after;
  uint32_t prev_good_gpio_after;
  uint32_t prev_good_cnt_after;
  uint32_t prev_good_start_serial;
  // Common context.
  uint32_t adc_start_path;
  uint32_t start_serial;
  uint32_t delay_reconfig_count;
  uint32_t initial_ht_held_count;
  uint32_t delay_reconfig_pending;
  uint32_t delay_reconfig_in_progress;
  uint32_t fault_pending_at_detect;
  uint32_t adc_initialized;
  uint32_t mux_active;
  uint32_t first_ht_pending;
  uint32_t initial_ht_state;
  uint32_t full_scan_generation;
  uint32_t requested_delay_us;
  uint32_t cctrl;
  // Reconfiguration context.
  uint32_t reconfig_source;
  uint32_t reconfig_requested_delay_us;
  uint32_t reconfig_old_period_n;
  uint32_t reconfig_old_compare_k;
  uint32_t reconfig_new_period_n;
  uint32_t reconfig_new_compare_k;
  uint32_t published_since_restart;
  // Observation (v1 groups).
  uint32_t expect_half;
  uint32_t expected_boundary;
  uint32_t dma1_flags;
  uint32_t adc_remaining;
  uint32_t dma2_flags;
  uint32_t attempt_count;
  mux_dma_attempt_t attempts[3];
  uint32_t gpio_remaining_raw;
  uint32_t odt_final;
  uint32_t timer_count_final;
  uint32_t gpio_remaining_normalized;
  uint32_t period_n;
  uint32_t compare_k;
  uint32_t post_copy_flags;
  uint32_t adc_remaining_at_detect;
  uint32_t dma2_remaining_at_detect;
  uint32_t odt_at_detect;
  uint32_t tmr_counter_at_detect;
  uint32_t stall_threshold_ms;
  uint32_t generation_age_ms;
  // Extension observation.
  uint32_t entry_to_first_gpio_cycles;
  mux_dma_ext_attempt_t ext_attempts[3];
  uint32_t adc_sts_at_judgement;
  uint32_t dma1_sts_entry;
  uint32_t dma1_sts_at_judgement;
  uint32_t dma2_sts_entry;
  uint32_t dma2_sts_at_judgement;
  uint32_t tmr_iden_at_judgement;
  uint32_t tmr_ists_at_judgement;
  uint32_t tmr_ctrl1_at_judgement;
  uint32_t adc_ctrl2_at_judgement;
  uint32_t tmr_dma_request_enabled;
  uint32_t adc_trigger_enabled;
  mux_dma_ext_verdict_t new_verdict;
  // Legacy verdict kept distinct from the capture's fault reason so
  // the extension old_* fields stay the legacy judgement even when
  // B2 faulted on the phase judgement.
  uint32_t old_fault_reason;
  uint32_t old_detail_reason;
  uint32_t old_fail_mask;
  bool old_verdict_valid;
  // Snapshots taken at reserve time (counters, audit, command
  // context), so deferred packing cannot pick up later values.
  uint32_t reset_id_at_fault;
  uint32_t secondary_count_at_capture;
  uint32_t half_count;
  uint32_t full_count;
  uint32_t irq_entries;
  uint32_t published_generations;
  uint32_t rejected_frames;
  uint32_t max_isr_cycles;
  uint32_t error_count;
  uint32_t fallback_count;
  uint32_t gpio_dma_error_count;
  uint32_t recovery_count;
  mux_dma_audit_t audit;
  mux_dma_command_context_t cmd;
} mux_dma_fault_capture_t;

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
  // Phase 3-C1.1 first-fault record: separate buffer from snapshot_data
  // so FAULT_PAGE and PAGE reads never mix.  fault_record_state is only
  // touched through the atomic reserve/publish/read helpers.
  volatile uint32_t fault_record_state;
  volatile uint32_t secondary_fault_count;
  uint32_t fault_record_fields[MUX_DMA_FAULT_RECORD_FIELDS];
  // Phase 3-C1.2 unit A extension table + raw capture (static RAM).
  uint32_t fault_ext_fields[MUX_DMA_FAULT_EXT_FIELDS];
  mux_dma_fault_capture_t fault_capture;
  volatile bool fault_capture_pack_pending;
  // Most recent host command context (double-buffered, see above).
  mux_dma_command_context_t cmd_ctx[2];
  volatile uint32_t cmd_ctx_index;
  // Unit B: published_since_restart (RESET-immune, per start_serial),
  // completed-half staging, and the B1 phase aggregate (since boot).
  volatile uint32_t published_since_restart_count;
  bool published_since_restart_valid;
  uint16_t phase_staging[MUX_DMA_STEPS][MUX_DMA_LANES];
  bool phase_staging_valid;
  // Committed phase snapshot (normal + extension, one op-8 read
  // section): phase_snapshot_counter only numbers attempts, so a
  // failed op 8 never reuses an old id; phase_snapshot_id and the
  // valid flag are published only on success.  Id 0 is reserved
  // and skipped on wrap.  phase_snapshot_reset_id is the reset_id
  // captured at commit time, never substituted afterwards.
  uint32_t phase_snapshot_counter;
  uint32_t phase_snapshot_id;
  uint32_t phase_snapshot_reset_id;
  bool phase_snapshot_valid;
  uint32_t phase_agg_fields[MUX_DMA_FP_FIELDS];
  // Aggregate counters (the field table above is the snapshot copy).
  uint32_t phase_total_comparisons;
  uint32_t phase_both_accept;
  uint32_t phase_both_reject;
  uint32_t phase_old_only_accept;
  uint32_t phase_new_only_accept;
  uint32_t phase_additional_observation_needed;
  uint32_t phase_normal_selected;
  uint32_t phase_one_step_candidates;
  uint32_t phase_one_step_selected;
  uint32_t phase_one_step_adopted;
  // No separate normal continuity counters: the normal record's
  // continuity_* fields are assembled from the per-kind
  // phase_one_step_continuity_* counters below (ONE_STEP-only).
  uint32_t phase_consecutive_one_step_rejects;
  uint32_t phase_max_isr_cycles;
  uint32_t phase_max_entry_to_first_gpio_cycles;
  uint32_t phase_irq_interval_min_cycles;
  uint32_t phase_irq_interval_max_cycles;
  uint32_t phase_irq_interval_last_cycles;
  uint32_t phase_irq_interval_buckets[4];
  bool phase_irq_interval_valid;
  uint32_t phase_retry_counts[MUX_DMA_PHASE_RETRY_CATEGORIES];
  uint32_t phase_reject_reason_counts[MUX_DMA_PHASE_REJECT_COUNT];
  // B1.1 extension counters + aggregate update sequence.  The
  // sequence is odd while any note function mutates the aggregate
  // and even when stable; snapshots require the same even value
  // before and after assembly.
  volatile uint32_t phase_agg_seq;
  uint32_t phase_ext_snapshot_id;
  uint32_t phase_ext_agg_fields[MUX_DMA_PX_FIELDS];
  uint32_t phase_step0_candidates;
  uint32_t phase_step0_continuity_confirmed;
  uint32_t phase_step0_continuity_unknown;
  uint32_t phase_step0_continuity_mismatch;
  uint32_t phase_step0_selected;
  uint32_t phase_step0_adopted;
  uint32_t phase_step0_boundary_crossed;
  uint32_t phase_one_step_continuity_confirmed;
  uint32_t phase_one_step_continuity_unknown;
  uint32_t phase_one_step_continuity_mismatch;
  uint32_t phase_additional_observation_executed;
  uint32_t phase_additional_observation_attempts;
  uint32_t phase_additional_observation_recovered;
  uint32_t phase_additional_observation_unconfirmed;
  uint32_t phase_additional_observation_max_cycles;
  uint32_t phase_entry_gpio_count;
  uint32_t phase_entry_gpio_buckets[MUX_DMA_PHASE_ENTRY_GPIO_BUCKETS];
  uint32_t phase_path_counts[MUX_DMA_PHASE_PATH_COUNT];
  uint32_t phase_path_max_cycles[MUX_DMA_PHASE_PATH_COUNT];
  uint32_t phase_path_over_period[MUX_DMA_PHASE_PATH_COUNT];
  bool phase_first_step0_valid;
  uint32_t phase_first_step0_block[MUX_DMA_PHASE_BLOCK_FIELDS];
  bool phase_first_mismatch_valid;
  uint32_t phase_first_mismatch_block[MUX_DMA_PHASE_BLOCK_FIELDS];
  bool phase_first_fault_valid;
  uint32_t phase_first_fault_block[MUX_DMA_PHASE_BLOCK_FIELDS];
  bool phase_last_reject_valid;
  uint32_t phase_last_reject_block[MUX_DMA_PHASE_BLOCK_FIELDS];
  // B1.2 retry counters + first-evidence blocks (since boot, like
  // the other aggregates; RESET only invalidates the committed
  // snapshot, never the counters).
  uint32_t phase_retry_snapshot_id;
  uint32_t phase_retry_agg_fields[MUX_DMA_PR_FIELDS];
  uint32_t phase_pre_old_only;
  uint32_t phase_post_old_only;
  uint32_t phase_pre_old_only_reject_counts[MUX_DMA_PHASE_REJECT_COUNT];
  uint32_t phase_post_old_only_reject_counts[MUX_DMA_PHASE_REJECT_COUNT];
  uint32_t phase_retry_requested;
  uint32_t phase_retry_executed;
  uint32_t phase_retry_attempts;
  uint32_t phase_retry_skipped_global;
  uint32_t phase_retry_skipped_not_reobservable;
  uint32_t phase_retry_skipped_stable;
  uint32_t phase_retry_skipped_cap;
  uint32_t phase_retry_skipped_deadline_before_start;
  uint32_t phase_retry_skipped_other;
  uint32_t phase_retry_skipped_other_detail;
  bool phase_retry_skipped_other_detail_valid;
  uint32_t phase_retry_recovered;
  uint32_t phase_retry_unresolved;
  uint32_t phase_retry_unresolved_global;
  uint32_t phase_retry_unresolved_deadline_during;
  uint32_t phase_retry_unresolved_deadline_next_start;
  uint32_t phase_retry_unresolved_stable_reject;
  uint32_t phase_retry_unresolved_cap;
  uint32_t phase_retry_unresolved_other;
  uint32_t phase_retry_unexpected_extra;
  uint32_t phase_retry_recovered_normal;
  uint32_t phase_retry_recovered_step0;
  uint32_t phase_retry_recovered_one_step;
  uint32_t phase_retry_entry_to_t0_max_cycles;
  uint32_t phase_retry_t0_to_first_gpio_max_cycles;
  uint32_t phase_retry_first_t1_to_decision_max_cycles;
  uint32_t phase_retry_first_t0_to_final_t1_max_cycles;
  uint32_t phase_retry_isr_count;
  uint32_t phase_retry_isr_max_cycles;
  uint32_t phase_entry_gpio_over1200_route[4];
  uint32_t phase_entry_gpio_max_example_cycles;
  uint32_t phase_entry_gpio_max_example_route;
  uint32_t phase_entry_gpio_max_example_interval_cycles;
  uint32_t phase_entry_gpio_max_example_cmd_id;
  uint32_t phase_entry_gpio_max_example_cmd_op;
  uint32_t phase_entry_gpio_max_example_cmd_page;
  uint32_t phase_entry_gpio_max_example_cmd_in_progress;
  bool phase_first_skipped_valid;
  uint32_t phase_first_skipped_block[MUX_DMA_PHASE_RETRY_EVIDENCE_FIELDS];
  bool phase_first_unresolved_valid;
  uint32_t phase_first_unresolved_block[MUX_DMA_PHASE_RETRY_EVIDENCE_FIELDS];
  bool phase_first_recovered_valid;
  uint32_t phase_first_recovered_block[MUX_DMA_PHASE_RETRY_EVIDENCE_FIELDS];
  // B1.3 profile segment aggregates + retry-follow association
  // (since boot, like the other aggregates; RESET only invalidates
  // the committed snapshot and breaks a pending association).
  uint32_t phase_b13_snapshot_id;
  uint32_t phase_b13_agg_fields[MUX_DMA_PB_FIELDS];
  uint32_t phase_profile_segment_count[MUX_DMA_PROFILE_SEGMENT_COUNT];
  uint32_t phase_profile_segment_max[MUX_DMA_PROFILE_SEGMENT_COUNT];
  uint64_t phase_profile_segment_cumulative[MUX_DMA_PROFILE_SEGMENT_COUNT];
  uint32_t phase_profile_at_max_isr[MUX_DMA_PROFILE_SEGMENT_COUNT];
  uint32_t phase_profile_max_isr_total_cycles;
  // Valid (non-anomalous) profiled ISRs included in the segment
  // aggregates; over-accounted samples are excluded and counted
  // in phase_profile_anomaly_count instead (Fix1 F1).
  uint32_t phase_profile_isr_count;
  uint32_t phase_profile_anomaly_count;
  uint32_t phase_profile_extra_attempt_max_cycles;
  uint32_t phase_profile_extra_attempt_total_count;
  uint32_t phase_retry_follow_count;
  uint32_t phase_retry_follow_fault_count;
  uint32_t phase_retry_follow_gpio_range;
  uint32_t phase_retry_follow_adc_range;
  uint32_t phase_retry_follow_order;
  uint32_t phase_retry_follow_interval_max_cycles;
  uint32_t phase_retry_follow_prev_isr_max_cycles;
  uint32_t phase_retry_follow_entry_to_gpio_max_cycles;
  bool phase_first_follow_fault_valid;
  uint32_t phase_first_follow_fault_block[MUX_DMA_PHASE_B13_FOLLOW_BLOCK_FIELDS];
  // Pending association, staged across two interrupts:
  // note_comparison of the retry ISR records the retry side,
  // its note_isr_time fills prev_isr_cycles and arms the follow,
  // the next note_comparison classifies the follow outcome and
  // its note_isr_time completes interval / entry-to-GPIO maxima.
  bool phase_follow_pending;       // retry ISR seen, not yet armed
  bool phase_follow_armed;         // next ISR is the follow
  bool phase_follow_classified;    // follow outcome recorded
  bool phase_follow_fault;         // classified follow was a fault
  bool phase_follow_first_pair_open; // first pair awaits ISR timing
  uint32_t phase_profile_at_max_mask;
  uint32_t phase_follow_start_serial;
  uint32_t phase_follow_reset_id;
  uint32_t phase_follow_prev_entry_cycle;
  uint32_t phase_follow_prev_isr_cycles;
  // Previous ISR cycles of the classified follow, kept apart
  // because a follow ISR that itself re-observes stages its own
  // pending values before note_isr_time completes the follow.
  uint32_t phase_follow_classified_prev_isr_cycles;
  uint32_t phase_follow_prev_half_flag;
  uint32_t phase_follow_prev_extra_attempts;
  uint32_t phase_follow_prev_early_cause_bits;
  uint32_t phase_follow_prev_decision_delta;
  uint32_t phase_follow_prev_extra_start_delta;
  uint32_t phase_follow_prev_legacy_accepted;
  uint32_t phase_follow_prev_post_reject_reason;
} mux_dma_state_t;

extern mux_dma_state_t mux_dma_state;


// Single-attempt phase rule with detail; stability is the caller's check.
bool mux_dma_phase_evaluate(bool progressed, uint32_t remaining,
                            uint32_t pins, uint32_t timer_count,
                            uint32_t compare_k, uint32_t *detail_out,
                            uint32_t *fail_mask_out);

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

// --- Phase 3-C1.1 first-fault record + C1.2 unit A extension --------------
// Reserve returns the raw capture in static RAM (EMPTY -> WRITING) or
// NULL when a record already exists, in which case the secondary
// counter has been incremented.  The caller fills the capture where
// the fault is detected; mux_dma_fault_capture_pack() then packs the
// v1 and extension tables from the capture and release-stores VALID
// last.  Packing must run outside the ISR: ISR callers set the pack-
// pending flag via mux_dma_fault_capture_defer() and analog_task
// packs at its top; non-ISR callers pack immediately.  Readers only
// ever see EMPTY, WRITING or a complete VALID pair of records.
mux_dma_fault_capture_t *mux_dma_fault_capture_begin(void);
void mux_dma_fault_capture_defer(void);
bool mux_dma_fault_capture_pack_pending(void);
void mux_dma_fault_capture_pack(void);
void mux_dma_fault_note_secondary(void);
uint32_t mux_dma_fault_record_state(void);
// Host command context tracking (C0/C1 builds only; called from
// commands.c).  page_valid is false for commands without a page.
void mux_dma_note_command_begin(uint32_t command_id, uint32_t op,
                                uint32_t page, bool page_valid,
                                uint32_t start_cycle);
void mux_dma_note_command_end(uint32_t end_cycle);
// Completed-side command context copy (acquire).  Never blocks.
void mux_dma_command_context_snapshot(mux_dma_command_context_t *out);
// FAULT_INFO: state/version/length/record_id/page count plus the current
// reset_id, secondary count and current ADC start path (kept distinct
// from the at-fault values inside the record).  No COMMIT is involved.
bool mux_dma_command_fault_info(uint32_t current_adc_start_path,
                                uint8_t *payload);
bool mux_dma_command_fault_page(uint16_t page_index,
                                uint32_t expected_record_id, uint8_t *payload);
// Extension info/page (ops 6/7).  Info carries the match fields so
// the CLI can prove same-fault identity before paging the extension.
bool mux_dma_command_fault_ext_info(uint8_t *payload);
bool mux_dma_command_fault_ext_page(uint16_t page_index,
                                    uint32_t expected_record_id,
                                    uint8_t *payload);
