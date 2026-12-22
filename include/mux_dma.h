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
