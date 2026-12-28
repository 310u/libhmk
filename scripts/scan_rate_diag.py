#!/usr/bin/env python3
"""Query matrix and analog scan diagnostics from a libhmk keyboard over Raw HID.

Raw HID interface:
  - report size: 64 bytes
  - no report ID
  - vendor usage page 0xFFAB, usage 0xAB

Example:
  python scripts/scan_rate_diag.py
  python scripts/scan_rate_diag.py --reset
  python scripts/scan_rate_diag.py --bootloader
  python scripts/scan_rate_diag.py --diagnostic-mode on
  python scripts/scan_rate_diag.py --reset --duration 30 --interval 1 \\
      --profile --csv profile.csv --task-csv tasks.csv --histograms

--profile uses the Phase 3-A scan profile snapshot API (command 170) and
reports device-time rates; without it the legacy diagnostics above are
used unchanged, including on firmware that does not know command 170.

--lite uses the Phase 3-A2 sampled ("Lite") snapshot API (command 171,
build modes I/F/L) and estimates DMA body cost from stride samples;
it is mutually exclusive with --profile.  Firmware without command 171
(including D/Full diagnostic builds) answers 255 and --lite exits
nonzero without treating any value as zero.

--mux-dma uses the Phase 3-C mux DMA snapshot API (command 172, modes
C0 audit / C1 mux DMA); it is mutually exclusive with --profile and
--lite and cannot be combined with --task-csv.  Firmware without
command 172 answers 255 and --mux-dma exits nonzero without writing a
CSV.  C1 rates are direct published/half/full/irq counter deltas over
host time; the command-171 8x delta-G DMA estimate is not used.  This
measurement does not guarantee Raw 32 kHz / Actual 16 kHz.

--mux-fault reads the Phase 3-C1.1 first-fault record (command 172
FAULT_INFO/FAULT_PAGE) without any preceding QUERY/COMMIT/RESET, so a
record kept since boot survives diagnostic resets and C0 fallback.
When the record is VALID it also reads the Phase 3-C1.2 unit A
extension record (ops 6/7, synchronised-observation evidence) and
verifies it belongs to the same fault; older firmware without the
extension and a corrupt extension are reported distinctly and never
discard the v1 record.  --fault-json PATH also writes it as JSON.
It cannot be combined with --mux-dma or --reset.  EMPTY (no fault
since boot) is reported explicitly and sends no extension traffic;
unsupported firmware or a corrupt v1 record exits nonzero.  A corrupt
extension (extension.status=corrupt) also exits nonzero after the v1
record and JSON are saved; unsupported extension and EMPTY exit zero.

--mux-phase reads the Phase 3-C1.2 unit B1 phase-judgement aggregate
(command 172 ops 8/9) plus the B1.1 extension (ops 10/11), the
B1.2 retry record (ops 12/13), the B1.3 profile/retry-follow
record (ops 14/15) and, on the D01 diagnostic build only, the
B1.3-Diag1 USB-correlation record (ops 16/17, JSON keys
diag1.info / diag1.record / diag1.status; unsupported firmware
is reported as such and ops 16/17 are never sent to it): old/new
cross counts, one-step candidates, continuity results (the normal
record's continuity counters are ONE_STEP-only; STEP0_COMPLETE
continuity is in the extension), adopted counts, ISR/entry timing
maxima and the first judgement mismatch.  Counters are since boot
and survive diagnostic RESET.  Firmware without ops 8/9 answers 255
and --mux-phase exits nonzero as unsupported; counters are never
shown as zero for unsupported firmware, and unmeasured values are
reported as not measured.  If op 10 answers 255, one read-only QUERY
distinguishes a diagnostic RESET that invalidated the snapshot
(partial JSON, nonzero exit) from old firmware without the
extension (unsupported, exit zero).  It is single-shot and cannot be
combined with --mux-fault/--mux-dma/--profile/--lite/--reset.
"""

import argparse
import csv
import json
import struct
import sys
import time

RAW_HID_USAGE_PAGE = 0xFFAB
RAW_HID_USAGE = 0xAB
RAW_HID_EP_SIZE = 64

COMMAND_BOOTLOADER = 2
COMMAND_GET_MATRIX_SCAN_DIAGNOSTICS = 149
COMMAND_RESET_MATRIX_SCAN_DIAGNOSTICS = 150
COMMAND_GET_ANALOG_SCAN_DIAGNOSTICS = 151
COMMAND_RESET_ANALOG_SCAN_DIAGNOSTICS = 152
COMMAND_GET_DIAGNOSTIC_MODE = 162
COMMAND_SET_DIAGNOSTIC_MODE = 163
COMMAND_GET_SCAN_TIMING_HISTOGRAM = 168
COMMAND_GET_ADC_HW_FAILURE = 169
COMMAND_SCAN_PROFILE = 170
COMMAND_SCAN_PROFILE_LITE = 171
COMMAND_GET_MUX_DMA = 172
COMMAND_UNKNOWN = 255

# Phase 3-A scan profile protocol (command 170).  Only used with --profile;
# firmware without it answers COMMAND_UNKNOWN (255).
PROFILE_VERSION = 1
PROFILE_OP_QUERY = 0
PROFILE_OP_RESET = 1
PROFILE_OP_COMMIT = 2
PROFILE_OP_PAGE = 3
PROFILE_HEADER_SIZE = 16  # within the 63-byte payload
PROFILE_PAGE_DATA_SIZE = RAW_HID_EP_SIZE - 1 - PROFILE_HEADER_SIZE  # 47
PROFILE_SNAPSHOT_BYTES = 1112
PROFILE_PAGE_COUNT = 24
PROFILE_TASK_COUNT = 15
PROFILE_TASK_RECORD_SIZE = 56
PROFILE_TASK_OFFSET = 272

PROFILE_STATE_SNAPSHOT_VALID = 1 << 0
PROFILE_STATE_CLOCK_VALID = 1 << 1
PROFILE_STATE_CLOCK_READ_FAILED = 1 << 2
PROFILE_STATE_IRQ_GT_WALL = 1 << 3
PROFILE_STATE_UNCLASSIFIED_NEGATIVE = 1 << 4
PROFILE_STATE_DMA_ERROR = 1 << 5
PROFILE_STATE_DMA_OTHER = 1 << 6
PROFILE_STATE_HW_FALLBACK = 1 << 7
PROFILE_STATE_GENERATION_RESYNC = 1 << 8
PROFILE_STATE_FAST_TIMING_ANOMALY = 1 << 9
PROFILE_STATE_DIAGNOSTIC_MODE = 1 << 10

PROFILE_FEATURE_SUPPORTED = 1 << 0
PROFILE_FEATURE_SNAPSHOT = 1 << 1
PROFILE_FEATURE_RESET = 1 << 2
PROFILE_FEATURE_TASKS = 1 << 3

PROFILE_TASK_NAMES = (
    "main_usb_direct",
    "main_analog_task",
    "matrix_outside_fast",
    "matrix_fast",
    "main_housekeeping",
    "main_diagnostic_mode_task",
    "main_command_direct",
    "scheduler_management",
    "scheduler_usb",
    "scheduler_layout",
    "scheduler_xinput",
    "scheduler_joystick",
    "scheduler_rgb",
    "scheduler_command",
    "scheduler_other",
)

# Phase 3-A2 "Lite" sampled profile protocol (command 171).  Only used
# with --lite; firmware without it (including D/Full builds) answers
# COMMAND_UNKNOWN (255) to the query.
LITE_VERSION = 1
LITE_OP_QUERY = 0
LITE_OP_RESET = 1
LITE_OP_COMMIT = 2
LITE_OP_PAGE = 3
LITE_HEADER_SIZE = 16  # within the 63-byte payload, same shape as 170
LITE_PAGE_DATA_SIZE = RAW_HID_EP_SIZE - 1 - LITE_HEADER_SIZE  # 47
LITE_SNAPSHOT_BYTES = 364
LITE_PAGE_COUNT = 8  # ceil(364 / 47)
LITE_TASK_COUNT = 8
LITE_TASK_RECORD_SIZE = 24
LITE_TASK_OFFSET = 172
LITE_DMA_STEP_COUNT = 8
LITE_DMA_STRIDE = 63
LITE_FG_STRIDE = 16
# DMA completions per generation (8 mux steps); the sampled mean body
# cost is scaled by this to estimate total DMA body cycles.
LITE_DMA_COMPLETIONS_PER_GENERATION = 8
# A host interval longer than this is a long dropout, not a window.
LITE_MAX_HOST_GAP_S = 15.0
# Step sample-count skew above this switches the DMA mean to the
# equal-weight average of per-step means.
LITE_STEP_SKEW_RATIO = 1.5

LITE_FEATURE_SUPPORTED = 1 << 0
LITE_FEATURE_SNAPSHOT = 1 << 1
LITE_FEATURE_RESET = 1 << 2
LITE_FEATURE_TASKS = 1 << 3
LITE_FEATURE_IRQ = 1 << 4
LITE_FEATURE_FG = 1 << 5

LITE_STATE_SNAPSHOT_VALID = 1 << 0
LITE_STATE_CLOCK_VALID = 1 << 1
LITE_STATE_READ_FAILED = 1 << 2
LITE_STATE_DMA_ERROR = 1 << 3
LITE_STATE_HW_FALLBACK = 1 << 4
LITE_STATE_DIAGNOSTIC_MODE = 1 << 5
LITE_STATE_DMA_ANOMALY = 1 << 6

# build_mode: 1=I (irq sampling only), 2=F (foreground only), 3=L (both).
LITE_BUILD_MODE_LABELS = {1: "I", 2: "F", 3: "L"}
LITE_BUILD_MODE_DESCRIPTIONS = {
    1: "I (irq only)",
    2: "F (fg only)",
    3: "L (irq+fg)",
}

LITE_TASK_NAMES = (
    "main_usb_direct",
    "scheduler_usb",
    "scheduler_layout",
    "scheduler_xinput",
    "scheduler_joystick",
    "scheduler_rgb",
    "scheduler_command",
    "scheduler_other",
)

# Phase 3-C mux DMA protocol (command 172).  Only used with --mux-dma;
# firmware without it answers COMMAND_UNKNOWN (255) to the query.  The
# request/response framing matches command 171: buf[0]=172, buf[1]=op,
# page requests carry page_index u16LE + expected_snapshot_id u32LE,
# and the 63-byte response payload is a 16-byte header plus up to 47
# data bytes.  Query/reset/commit data is a 24-byte control block; the
# snapshot is 48 u32LE fields (192 bytes) over 5 pages.
MUX_VERSION = 1
MUX_OP_QUERY = 0
MUX_OP_RESET = 1
MUX_OP_COMMIT = 2
MUX_OP_PAGE = 3
MUX_HEADER_SIZE = 16  # within the 63-byte payload, same shape as 171
MUX_PAGE_DATA_SIZE = RAW_HID_EP_SIZE - 1 - MUX_HEADER_SIZE  # 47
MUX_SNAPSHOT_BYTES = 192
MUX_PAGE_COUNT = 5  # ceil(192 / 47)
MUX_CONTROL_BYTES = 24
# A device-cycle delta implying a device interval this far from the
# host interval (relative, with an absolute floor for fetch latency)
# means the u32 cycle counter wrapped more than once or is unusable.
MUX_CYCLE_HOST_TOLERANCE = 0.20
MUX_CYCLE_HOST_TOLERANCE_S = 0.05

MUX_FEATURE_SUPPORTED = 1 << 0
MUX_FEATURE_SNAPSHOT = 1 << 1
MUX_FEATURE_RESET = 1 << 2
MUX_FEATURE_AUDIT = 1 << 3
MUX_FEATURE_MUX_DMA = 1 << 4
# Ops 10/11 (B1.1 phase extension) implemented; see
# MUX_DMA_FEATURE_PHASE_EXT in include/mux_dma.h.
MUX_FEATURE_PHASE_EXT = 1 << 5
# B1.2 ops 12/13 (retry record) implemented.  The CLI checks this
# bit with one read-only QUERY after ops 8-11 and only then fetches
# the retry record; old firmware without the bit is unsupported,
# never zero counters.
MUX_FEATURE_PHASE_RETRY = 1 << 6
# B1.3 ops 14/15 (profile + retry-follow record) implemented;
# same QUERY-gated fetch rules as the retry record.
MUX_FEATURE_PHASE_B13 = 1 << 7
# B1.3-Diag1 ops 16/17 (D01 USB correlation record); same
# QUERY-gated fetch rules as the B1.3 record.
MUX_FEATURE_PHASE_DIAG1 = 1 << 8

MUX_STATE_SNAPSHOT_VALID = 1 << 0
MUX_STATE_CLOCK_VALID = 1 << 1
MUX_STATE_READ_FAILED = 1 << 2
MUX_STATE_DMA_ERROR = 1 << 3
MUX_STATE_HW_FALLBACK = 1 << 4
MUX_STATE_FAULT_LATCHED = 1 << 5
MUX_STATE_CLOCK_REJECTED = 1 << 6

# mode: 0=C0 (audit), 1=C1 (mux DMA).
MUX_MODE_LABELS = {0: "C0", 1: "C1"}
MUX_MODE_DESCRIPTIONS = {
    0: "C0 (audit)",
    1: "C1 (mux DMA)",
}

# Snapshot field order (48 u32LE values, frozen protocol).
MUX_SNAPSHOT_FIELDS = (
    "version",
    "mode",
    "state_flags",
    "reset_id",
    "snapshot_id",
    "clock_hz",
    "hclk_hz",
    "pclk1_hz",
    "pclk2_hz",
    "tmr2_hz",
    "adc_hz",
    "adc_div_field",
    "cctrl_after_div_set",
    "cctrl_after_reset",
    "cctrl_after_reapply",
    "cctrl_after_cal",
    "cctrl_runtime",
    "spt1_raw",
    "spt2_raw",
    "osq1_raw",
    "osq2_raw",
    "osq3_raw",
    "seq_len",
    "sample_time_code",
    "tmr_period_n",
    "tmr_compare_k",
    "requested_delay_us",
    "computed_wait_cycles",
    "observed_wait_cycles",
    "gpio_dma_remaining",
    "adc_dma_remaining",
    "half_count",
    "full_count",
    "irq_entries",
    "published_generations",
    "rejected_frames",
    "error_count",
    "fallback_count",
    "fault_reason",
    "max_isr_cycles",
    "full_scan_generation",
    "adc_start_path",
    "matrix_scan_count",
    "missed_generation_count",
    "device_cycle_count",
    "gpio_dma_error_count",
    "recovery_count",
    "reserved0",
)

# Phase 3-C1.1 first-fault record (command 172 ops 4/5).  FAULT_INFO is
# answered without a COMMIT; FAULT_PAGE pages the fixed 96-field u32LE
# record from a buffer separate from the normal snapshot.  Firmware
# without these ops answers 255 to FAULT_INFO (unsupported, nonzero).
MUX_OP_FAULT_INFO = 4
MUX_OP_FAULT_PAGE = 5
MUX_FAULT_RECORD_VERSION = 1
MUX_FAULT_RECORD_BYTES = 384
MUX_FAULT_PAGE_COUNT = 9  # ceil(384 / 47)
MUX_FAULT_INFO_BYTES = 40
MUX_FAULT_STATE_EMPTY = 0
MUX_FAULT_STATE_WRITING = 1
MUX_FAULT_STATE_VALID = 2
MUX_FAULT_STATE_NAMES = {0: "EMPTY", 1: "WRITING", 2: "VALID"}
MUX_FAULT_WRITING_RETRIES = 10
MUX_FAULT_WRITING_RETRY_S = 0.05

MUX_FAULT_REASON_NAMES = {
    0: "NONE",
    1: "CLOCK_REJECTED",
    2: "DMA_ERROR",
    3: "GPIO_DMA_ERROR",
    4: "BOTH_FLAGS",
    5: "ORDER",
    6: "REMAINING",
    7: "TIMEOUT",
    8: "PIN_CONFIG",
    9: "STARTUP",
}
MUX_FAULT_DETAIL_NAMES = {
    0: "NONE",
    1: "ADC_RANGE",
    2: "GPIO_NO_HDT",
    3: "GPIO_UNSTABLE",
    4: "GPIO_RANGE",
    5: "PIN_MISMATCH",
    6: "TIMER_PHASE",
    7: "ADC_GPIO_SKEW",
    8: "DMA1_ERROR",
    9: "DMA2_ERROR",
    10: "HT_TC_BOTH",
    11: "HT_TC_MISSING",
    12: "HT_TC_ORDER",
    13: "NEXT_DURING_COPY",
    14: "TIMEOUT_STALL",
    15: "CLOCK_REJECTED",
    16: "PIN_CONFIG",
    17: "STARTUP",
    18: "FAULT_PENDING",
    19: "UNKNOWN",
    20: "PHASE_CONTINUITY_UNKNOWN",
    21: "PHASE_CONTINUITY_MISMATCH",
    22: "PHASE_CONSECUTIVE_ONE_STEP",
    23: "PHASE_NO_PREV_GOOD",
    24: "PHASE_CONFIG",
    25: "PHASE_TIME_LIMIT",
    26: "PHASE_GLOBAL",
    27: "PHASE_CANDIDATE_REJECTED",
}
MUX_FAULT_FAIL_BIT_NAMES = (
    "ADC_RANGE",
    "GPIO_NO_HDT",
    "GPIO_UNSTABLE",
    "GPIO_RANGE",
    "PIN_MISMATCH",
    "TIMER_PHASE",
    "ADC_GPIO_SKEW",
    "DMA1_DTERR",
    "DMA2_DTERR",
    "HT_TC_BOTH",
    "HT_TC_MISSING",
    "HT_TC_ORDER",
    "NEXT_HT_DURING_COPY",
    "NEXT_TC_DURING_COPY",
    "TIMEOUT",
    "CLOCK",
    "PIN_CONFIG",
    "STARTUP",
    "FAULT_PENDING",
    "PHASE_ONE_STEP_CANDIDATE",
    "PHASE_CONTINUITY",
    "PHASE_CONSECUTIVE_ONE_STEP",
    "PHASE_NO_PREV_GOOD",
    "PHASE_CONFIG",
    "PHASE_TIME_LIMIT",
    "PHASE_NEW_COMPLETION",
)
MUX_FAULT_SOURCE_NAMES = {
    0: "UNKNOWN",
    1: "DMA1_ISR",
    2: "DMA2_ISR",
    3: "ANALOG_TASK",
    4: "STARTUP",
    5: "DELAY_RECONFIG",
    6: "RECOVERY",
}
MUX_FAULT_STAGE_NAMES = {
    0: "UNKNOWN",
    1: "JUDGEMENT",
    2: "COPY",
    3: "STARTUP_CLOCK",
    4: "STARTUP_PIN",
    5: "STARTUP_TIMING",
    6: "FIRST_SCAN",
    7: "TIMEOUT",
    8: "RECONFIG",
    9: "RECOVERY_C0",
    10: "BOTH_STOPPED",
    11: "DMA2_ERROR",
    12: "PENDING",
}
# adc_start_path values shared with the snapshot/analog diagnostics.
MUX_ADC_PATH_NAMES = {
    0: "stopped/TMR6",
    1: "C0",
    2: "TMR6-fallback",
    3: "C1",
}

# Fault record field order (96 u32LE values, frozen protocol; mirrors
# the MUX_DMA_FF_* enum in include/mux_dma.h name for name).
MUX_FAULT_FIELDS = (
    "version",
    "byte_length",
    "record_id",
    "valid_mask_0",
    "valid_mask_1",
    "valid_mask_2",
    "reset_id_at_fault",
    "source",
    "stage",
    "fault_reason",
    "detail_reason",
    "fail_mask",
    "secondary_count_at_capture",
    "uptime_ms",
    "isr_entry_cycle",
    "detect_cycle",
    "prev_good_entry_cycle",
    "entry_delta_cycles",
    "hclk_hz",
    "tmr2_hz",
    "adc_hz",
    "prev_good_isr_cycles",
    "max_isr_cycles_at_fault",
    "adc_start_path_at_fault",
    "start_serial",
    "requested_delay_us",
    "tmr_period_n",
    "tmr_compare_k",
    "expected_boundary",
    "expect_half",
    "first_ht_pending",
    "dma1_flags",
    "adc_dma_remaining",
    "post_copy_flags",
    "dma2_flags",
    "gpio_attempt_count",
    "attempt0_before",
    "attempt0_after",
    "attempt0_odt",
    "attempt0_cnt",
    "attempt1_before",
    "attempt1_after",
    "attempt1_odt",
    "attempt1_cnt",
    "attempt2_before",
    "attempt2_after",
    "attempt2_odt",
    "attempt2_cnt",
    "gpio_remaining_raw",
    "gpio_remaining_normalized",
    "odt_final",
    "timer_count_final",
    "half_count",
    "full_count",
    "irq_entries",
    "published_generations",
    "rejected_frames",
    "full_scan_generation",
    "prev_good_flags",
    "prev_good_adc_remaining",
    "prev_good_gpio_remaining",
    "prev_good_odt",
    "prev_good_timer_count",
    "prev_good_published",
    "error_count_at_fault",
    "fallback_count_at_fault",
    "gpio_dma_error_count_at_fault",
    "recovery_count_at_fault",
    "cmd_last_id",
    "cmd_last_op",
    "cmd_last_page",
    "cmd_last_start_cycle",
    "cmd_last_end_cycle",
    "cmd_last_commit_id",
    "delay_reconfig_pending",
    "cmd_in_progress",
    "mode",
    "fault_pending_at_detect",
    "adc_initialized_at_fault",
    "mux_active_at_fault",
    "dma2_remaining_at_detect",
    "adc_remaining_at_detect",
    "tmr_counter_at_detect",
    "odt_at_detect",
    "stall_threshold_ms",
    "generation_age_ms",
    "delay_reconfig_count",
    "initial_ht_held_count",
    "adc_div_field",
    "pclk2_hz",
    "commit_count_at_fault",
    "cctrl_at_fault",
    "seq_len",
    "sample_time_code",
    "reserved1",
    "reserved0",
)


# Phase 3-C1.2 unit A extension record (command 172 ops 6/7).  Fetched
# only when the v1 record is VALID, with the same --mux-fault /
# --fault-json invocation; --mux-dma traffic is unchanged.  Firmware
# without the extension answers 255 to op 6 (unsupported, distinct
# from corruption); either way the v1 record is kept.
MUX_OP_FAULT_EXT_INFO = 6
MUX_OP_FAULT_EXT_PAGE = 7
MUX_FAULT_EXT_VERSION = 1
MUX_FAULT_EXT_BYTES = 336
MUX_FAULT_EXT_PAGE_COUNT = 8  # ceil(336 / 47)
MUX_FAULT_EXT_INFO_BYTES = 40
MUX_FAULT_EXT_FIELDS = (
    "version",
    "byte_length",
    "record_id",
    "valid_mask_0",
    "valid_mask_1",
    "valid_mask_2",
    "match_isr_entry_cycle",
    "match_detect_cycle",
    "match_start_serial",
    "match_uptime_ms",
    "entry_to_first_gpio_cycles",
    "attempt0_t0_delta",
    "attempt0_t1_delta",
    "attempt0_adc_before",
    "attempt0_adc_after",
    "attempt0_cnt_before",
    "attempt0_cnt_after",
    "attempt0_gpio_before",
    "attempt0_gpio_after",
    "attempt0_odt",
    "attempt0_flags_before",
    "attempt0_flags_after",
    "attempt1_t0_delta",
    "attempt1_t1_delta",
    "attempt1_adc_before",
    "attempt1_adc_after",
    "attempt1_cnt_before",
    "attempt1_cnt_after",
    "attempt1_gpio_before",
    "attempt1_gpio_after",
    "attempt1_odt",
    "attempt1_flags_before",
    "attempt1_flags_after",
    "attempt2_t0_delta",
    "attempt2_t1_delta",
    "attempt2_adc_before",
    "attempt2_adc_after",
    "attempt2_cnt_before",
    "attempt2_cnt_after",
    "attempt2_gpio_before",
    "attempt2_gpio_after",
    "attempt2_odt",
    "attempt2_flags_before",
    "attempt2_flags_after",
    "retry_reason0",
    "retry_reason1",
    "retry_reason2",
    "time_limit_exceeded_count",
    "observation_span_cycles",
    "timer_wrap_suspected",
    "adc_changed_during_attempts",
    "old_fault_reason",
    "old_detail_reason",
    "old_fail_mask",
    "new_fault_reason",
    "new_detail_reason",
    "new_fail_mask",
    "new_gpio_normalized",
    "prev_good_t0_cycle",
    "prev_good_adc_after",
    "prev_good_gpio_after",
    "prev_good_cnt_after",
    "prev_good_start_serial",
    "adc_overrun",
    "adc_sts_at_judgement",
    "dma1_sts_entry",
    "dma1_sts_at_judgement",
    "dma2_sts_entry",
    "dma2_sts_at_judgement",
    "tmr_iden_at_judgement",
    "tmr_ists_at_judgement",
    "tmr_ctrl1_at_judgement",
    "adc_ctrl2_at_judgement",
    "tmr_dma_request_enabled",
    "adc_trigger_enabled",
    "initial_ht_state",
    "reconfig_source",
    "reconfig_requested_delay_us",
    "reconfig_old_period_n",
    "reconfig_old_compare_k",
    "reconfig_new_period_n",
    "reconfig_new_compare_k",
    "published_since_restart",
    "delay_reconfig_in_progress",
)
MUX_FAULT_RETRY_REASON_NAMES = {
    0: "NONE",
    1: "GPIO_UNSTABLE",
    2: "PHASE_MISMATCH",
    3: "ADC_CHANGED",
    4: "TIMER_WRAP",
    5: "TIME_LIMIT",
}
MUX_FAULT_RECONFIG_SOURCE_NAMES = {
    0: "UNKNOWN",
    1: "INITIAL",
    2: "DELAY",
    3: "C0_RECOVERY",
    4: "FALLBACK",
}
MUX_FAULT_INITIAL_HT_STATE_NAMES = {
    0: "INITIALIZED",
    1: "INITIAL_HT_PENDING",
    2: "INITIAL_HT_HELD_WAIT_TC",
}

# Phase 3-C1.2 unit B1 aggregate (command 172 ops 8/9).  Op 8
# snapshots the since-boot counters; op 9 pages the fixed u32LE field
# table.  Firmware without these ops answers 255 to op 8
# (unsupported, distinct from corruption and from zero counters).
MUX_OP_PHASE_SNAPSHOT = 8
MUX_OP_PHASE_PAGE = 9
# Phase 3-C1.2 unit B1.1 extension (ops 10/11).  Ops 0-9, the v1
# fault record and the 596-byte aggregate above are unchanged.
# A 255 answer to op 10 is ambiguous (old firmware without the
# extension, or a diagnostic RESET invalidating the snapshot), so
# fetch_mux_phase_ext() resolves it with one QUERY; extension
# counters are never reported as zero when unmeasured.
MUX_OP_PHASE_EXT_SNAPSHOT = 10
MUX_OP_PHASE_EXT_PAGE = 11
MUX_PHASE_EXT_AGG_VERSION = 1
MUX_PHASE_AGG_VERSION = 1
MUX_PHASE_INFO_BYTES = 24
MUX_PHASE_BLOCK_FIELDS = (
    "old_fault_reason",
    "old_detail_reason",
    "old_fail_mask",
    "new_classification",
    "new_reject_reason",
    "selected_attempt",
    "attempt_count",
    "boundary",
    "half_flag",
    "start_serial",
    "entry_cycle",
    "prev_t0_cycle",
    "prev_t1_cycle",
    "prev_cnt_after",
    "prev_position",
    "curr_t0_cycle",
    "curr_t1_cycle",
    "curr_cnt_after",
    "curr_position",
    "expected_elapsed_ticks",
    "allowed_lo_ticks",
    "allowed_hi_ticks",
    "flags_before",
    "flags_after",
)
MUX_PHASE_REJECT_REASON_NAMES = {
    0: "NONE",
    1: "ADC_UNSTABLE",
    2: "GPIO_UNSTABLE",
    3: "CNT_INVALID",
    4: "TIME_LIMIT",
    5: "ADC_RANGE",
    6: "GPIO_RANGE",
    7: "ODT_MISMATCH",
    8: "TIMER_PHASE",
    9: "CONFIG",
    10: "NO_HDT",
    11: "HT_TC_BOTH",
    12: "HT_TC_MISSING",
    13: "HT_TC_ORDER",
    14: "DMA1_ERROR",
    15: "DMA2_ERROR",
    16: "FAULT_PENDING",
    17: "NO_PREV_GOOD",
    18: "PREV_NOT_NORMAL",
    19: "START_SERIAL",
    20: "NOT_INITIALIZED",
    21: "CONTINUITY_UNKNOWN",
    22: "CONTINUITY_MISMATCH",
    23: "CONSECUTIVE_ONE_STEP",
    24: "NEW_COMPLETION",
    25: "ROUTE_STOPPED",
    26: "ADDITIONAL_OBSERVATION",
    27: "NOT_ALTERNATING",
}
MUX_PHASE_CLASS_NAMES = {
    0: "INVALID",
    1: "NORMAL_PRE",
    2: "NORMAL_POST",
    3: "ONE_STEP",
    4: "STEP0_COMPLETE",
}
MUX_PHASE_RETRY_CATEGORY_NAMES = (
    "gpio_unstable",
    "adc_unstable",
    "cnt_invalid",
    "time_limit",
    "phase_mismatch",
    "global",
    "additional_observation",
    "one_step_extra",
)
# Aggregate field order (mirrors the MUX_DMA_FP_* enum in
# include/mux_dma.h; block fields are prefixed per block).
MUX_PHASE_FIELDS = (
    "version",
    "byte_length",
    "snapshot_id",
    "valid_mask_0",
    "valid_mask_1",
    "valid_mask_2",
    "valid_mask_3",
    "valid_mask_4",
    "allow_one_step",
    "legacy_comparison_active",
    "mode",
    "total_comparisons",
    "both_accept",
    "both_reject",
    "old_only_accept",
    "new_only_accept",
    "additional_observation_needed",
    "normal_selected",
    "one_step_phase_candidates",
    "one_step_selected",
    "one_step_adopted",
    "continuity_confirmed",
    "continuity_unknown",
    "continuity_mismatch",
    "consecutive_one_step_rejects",
    "max_isr_cycles",
    "max_entry_to_first_gpio_cycles",
    "irq_entry_interval_min_cycles",
    "irq_entry_interval_max_cycles",
    "irq_entry_interval_last_cycles",
    "irq_entry_interval_bucket0",
    "irq_entry_interval_bucket1",
    "irq_entry_interval_bucket2",
    "irq_entry_interval_bucket3",
    "irq_disable_max_cycles",
    "published_since_restart",
    "current_start_serial",
    "current_adc_start_path",
    "first_mismatch_valid",
) + tuple(
    f"first_mismatch_{name}" for name in MUX_PHASE_BLOCK_FIELDS
) + ("first_phase_fault_valid",) + tuple(
    f"first_phase_fault_{name}" for name in MUX_PHASE_BLOCK_FIELDS
) + ("last_reject_valid",) + tuple(
    f"last_reject_{name}" for name in MUX_PHASE_BLOCK_FIELDS
) + tuple(
    f"retry_count_{name}" for name in MUX_PHASE_RETRY_CATEGORY_NAMES
) + tuple(
    f"reject_count_{MUX_PHASE_REJECT_REASON_NAMES[i].lower()}"
    for i in range(len(MUX_PHASE_REJECT_REASON_NAMES))
)
MUX_PHASE_AGG_BYTES = len(MUX_PHASE_FIELDS) * 4
MUX_PHASE_AGG_PAGE_COUNT = -(-MUX_PHASE_AGG_BYTES // MUX_PAGE_DATA_SIZE)
# B1.1 extension field order (mirrors MUX_DMA_PX_* in mux_dma.h).
MUX_PHASE_PATH_NAMES = (
    "normal_publish",
    "initial_ht_held",
    "first_fault",
    "secondary_fault",
    "comparison_retry",
)
MUX_PHASE_ENTRY_GPIO_BUCKET_UPPERS = (200, 400, 600, 800, 1200, None)
MUX_PHASE_EXT_FIELDS = (
    "version",
    "byte_length",
    "snapshot_id",
    "valid_mask_0",
    "valid_mask_1",
    "valid_mask_2",
    "allow_step0_complete",
    "comparison_retry_enabled",
    "step0_candidates",
    "step0_continuity_confirmed",
    "step0_continuity_unknown",
    "step0_continuity_mismatch",
    "step0_selected",
    "step0_adopted",
    "step0_boundary_crossed",
    "one_step_candidates",
    "one_step_continuity_confirmed",
    "one_step_continuity_unknown",
    "one_step_continuity_mismatch",
    "one_step_selected",
    "one_step_adopted",
    "additional_observation_executed",
    "additional_observation_attempts",
    "additional_observation_recovered",
    "additional_observation_unconfirmed",
    "additional_observation_max_cycles",
    "entry_gpio_count",
    "entry_gpio_max_cycles",
) + tuple(
    f"entry_gpio_bucket{i}"
    for i in range(len(MUX_PHASE_ENTRY_GPIO_BUCKET_UPPERS))
) + tuple(
    f"path_{name}_count" for name in MUX_PHASE_PATH_NAMES
) + tuple(
    f"path_{name}_max_cycles" for name in MUX_PHASE_PATH_NAMES
) + tuple(
    f"path_{name}_over_period" for name in MUX_PHASE_PATH_NAMES
) + ("first_step0_valid",) + tuple(
    f"first_step0_{name}" for name in MUX_PHASE_BLOCK_FIELDS
)
MUX_PHASE_EXT_AGG_BYTES = len(MUX_PHASE_EXT_FIELDS) * 4
MUX_PHASE_EXT_AGG_PAGE_COUNT = -(
    -MUX_PHASE_EXT_AGG_BYTES // MUX_PAGE_DATA_SIZE)

# Phase 3-C1.2 unit B1.2 early re-observation retry record
# (ops 12/13).  Ops 0-11 and the 596/296-byte aggregates are
# unchanged.  Fetched only when QUERY advertises
# MUX_FEATURE_PHASE_RETRY; a supported firmware failing op 12/13
# (ID mismatch, RESET, missing page, HID failure) keeps the partial
# JSON and exits nonzero.
MUX_OP_PHASE_RETRY_SNAPSHOT = 12
MUX_OP_PHASE_RETRY_PAGE = 13
MUX_PHASE_RETRY_AGG_VERSION = 1
MUX_PHASE_RETRY_MAIN_CAUSE_NAMES = {
    0: "NONE",
    1: "GLOBAL",
    2: "NOT_REOBSERVABLE",
    3: "STABLE",
    4: "CAP",
    5: "DEADLINE_BEFORE_START",
    6: "DEADLINE_DURING",
    7: "DEADLINE_NEXT_START",
    8: "STABLE_REJECT",
    9: "OTHER",
}
# Early-decision cause bits (MUX_DMA_EARLY_BIT_* in mux_dma.h).
# TIME_LIMIT marks an attempt actually read past its t1 deadline;
# DEADLINE_BEFORE_START marks an extra attempt the start gate
# stopped before any read.
MUX_PHASE_EARLY_CAUSE_BIT_NAMES = {
    0: "ADC_CHANGE",
    1: "GPIO_CHANGE",
    2: "CNT_WRAP",
    3: "ADC_INCREASE",
    4: "GPIO_INCREASE",
    5: "CNT_OUT_OF_RANGE",
    6: "HALF_CROSSING",
    7: "RANGE",
    8: "GLOBAL",
    9: "STABLE",
    10: "TIME_LIMIT",
    11: "DEADLINE_BEFORE_START",
}


def mux_phase_cause_bit_names(bits) -> str:
    if not bits:
        return "NONE"
    names = []
    bit = 0
    while bits >> bit:
        if bits & (1 << bit):
            names.append(
                MUX_PHASE_EARLY_CAUSE_BIT_NAMES.get(bit, f"BIT{bit}"))
        bit += 1
    return "|".join(names)


MUX_PHASE_RETRY_EVIDENCE_FIELDS = (
    "valid",
    "half_flag",
    "start_serial",
    "legacy_count",
    "phase_count",
    "pre_reject_reason",
    "post_reject_reason",
    "post_classification",
    "main_cause",
    "cause_bits",
    "decision_delta_cycles",
    "extra_start_delta_cycles",
    "final_t1_delta_cycles",
    "valid_mask",
) + tuple(
    f"attempt{i}_{name}"
    for i in range(3)
    for name in (
        "t0_delta", "t1_delta", "adc_before", "adc_after",
        "gpio_before", "gpio_after", "cnt_before", "cnt_after",
        "odt", "flags_before", "flags_after",
    )
)
# Retry field order (mirrors MUX_DMA_PR_* in mux_dma.h).
MUX_PHASE_RETRY_FIELDS = (
    "version",
    "byte_length",
    "snapshot_id",
) + tuple(f"valid_mask_{i}" for i in range(9)) + (
    "allow_one_step",
    "allow_step0_complete",
    "comparison_retry_enabled",
    "pre_old_only",
    "post_old_only",
) + tuple(
    f"pre_old_only_reject_{MUX_PHASE_REJECT_REASON_NAMES[i].lower()}"
    for i in range(len(MUX_PHASE_REJECT_REASON_NAMES))
) + tuple(
    f"post_old_only_reject_{MUX_PHASE_REJECT_REASON_NAMES[i].lower()}"
    for i in range(len(MUX_PHASE_REJECT_REASON_NAMES))
) + (
    "requested",
    "executed",
    "attempts",
    "skipped_global",
    "skipped_not_reobservable",
    "skipped_stable",
    "skipped_cap",
    "skipped_deadline_before_start",
    "skipped_other",
    "skipped_other_detail",
    "recovered",
    "unresolved",
    "unresolved_global",
    "unresolved_deadline_during",
    "unresolved_deadline_next_start",
    "unresolved_stable_reject",
    "unresolved_cap",
    "unresolved_other",
    "unexpected_extra",
    "recovered_normal",
    "recovered_step0",
    "recovered_one_step",
    "identities_ok",
    "entry_to_t0_max_cycles",
    "t0_to_first_gpio_max_cycles",
    "first_t1_to_decision_max_cycles",
    "first_t0_to_final_t1_max_cycles",
    "retry_isr_count",
    "retry_isr_max_cycles",
) + tuple(
    f"entry_gpio_over1200_{name}" for name in MUX_PHASE_PATH_NAMES[:4]
) + (
    "entry_gpio_max_example_cycles",
    "entry_gpio_max_example_route",
    "entry_gpio_max_example_interval_cycles",
    "entry_gpio_max_example_cmd_id",
    "entry_gpio_max_example_cmd_op",
    "entry_gpio_max_example_cmd_page",
    "entry_gpio_max_example_cmd_in_progress",
) + tuple(
    f"first_skipped_{name}" for name in MUX_PHASE_RETRY_EVIDENCE_FIELDS
) + tuple(
    f"first_unresolved_{name}"
    for name in MUX_PHASE_RETRY_EVIDENCE_FIELDS
) + tuple(
    f"first_recovered_{name}" for name in MUX_PHASE_RETRY_EVIDENCE_FIELDS
)
MUX_PHASE_RETRY_AGG_BYTES = len(MUX_PHASE_RETRY_FIELDS) * 4
MUX_PHASE_RETRY_AGG_PAGE_COUNT = -(
    -MUX_PHASE_RETRY_AGG_BYTES // MUX_PAGE_DATA_SIZE)

# Phase 3-C1.2 unit B1.3 profile + retry-follow record (ops
# 14/15).  Ops 0-13 and the earlier aggregates are unchanged.
# Fetched only when QUERY advertises MUX_FEATURE_PHASE_B13; old
# firmware without the bit is unsupported, never zero counters.
# Segment fields are measured only in the detailed-profile build
# (profile_enabled=1); in the normal comparison build they stay
# null.  Derived averages/rates are computed here at fetch time,
# never in the ISR.  B1.3 Fix1 F1: segments are exclusive
# intervals (T2 legacy end->decision sampling, T3 decision
# sampling->extra start or decision end, T5 early-processing
# end->comparison data built, T11 residual to the profile
# total); a normal at-max-ISR sample sums exactly to
# profile_max_isr_total_cycles.  Over-accounted samples are
# excluded by the firmware and counted in
# profile_anomaly_count, encoded in the spare valid_mask_3 bits
# 15..31 (bit 15 = encoding present, bits 16..31 = saturating
# count) so the OP14/15 layout is unchanged; firmware without
# the encoding reads as None, never zero.
MUX_OP_PHASE_B13_SNAPSHOT = 14
MUX_OP_PHASE_B13_PAGE = 15
MUX_PHASE_B13_AGG_VERSION = 1
MUX_PROFILE_SEGMENT_NAMES = (
    "t0_entry_to_first_obs",
    "t1_legacy_obs",
    "t2_obs_end_to_decision",
    "t3_decision_to_extra",
    "t4_extra_obs",
    "t5_build",
    "t6_legacy_judge",
    "t7_pre_select",
    "t8_post_select",
    "t9_diagnostics",
    "t10_stage_publish",
    "t11_other",
)
MUX_PHASE_B13_FOLLOW_BLOCK_FIELDS = (
    "valid",
    "start_serial",
    "reset_id",
    "prev_entry_cycle",
    "prev_isr_cycles",
    "prev_half_flag",
    "prev_extra_attempts",
    "prev_early_cause_bits",
    "prev_decision_delta_cycles",
    "prev_extra_start_delta_cycles",
    "prev_legacy_accepted",
    "prev_post_reject_reason",
    "follow_entry_cycle",
    "follow_interval_cycles",
    "follow_entry_to_gpio_cycles",
    "follow_half_flag",
    "follow_legacy_fault_reason",
    "follow_legacy_detail_reason",
    "follow_phase_reject_reason",
    "follow_outcome_fault",
    "follow_attempt_count",
    "follow_adc_before",
    "follow_gpio_before",
    "follow_gpio_after",
    "follow_odt",
    "follow_cnt_after",
    "follow_flags_after",
    "valid_mask",
)
# B1.3 field order (mirrors MUX_DMA_PB_* in mux_dma.h).
MUX_PHASE_B13_FIELDS = (
    "version",
    "byte_length",
    "snapshot_id",
) + tuple(f"valid_mask_{i}" for i in range(4)) + (
    "profile_enabled",
    "allow_one_step",
    "allow_step0_complete",
    "comparison_retry_enabled",
) + tuple(
    f"segment_{segment}_{name}"
    for segment in MUX_PROFILE_SEGMENT_NAMES
    for name in ("count", "max_cycles", "cumulative_lo",
                 "cumulative_hi", "at_max_isr_cycles")
) + (
    "profile_max_isr_total_cycles",
    "profile_isr_count",
    "extra_attempt_max_cycles",
    "extra_attempt_total_count",
    "retry_follow_count",
    "retry_follow_fault_count",
    "retry_follow_gpio_range",
    "retry_follow_adc_range",
    "retry_follow_order",
    "retry_follow_interval_max_cycles",
    "retry_follow_prev_isr_max_cycles",
    "retry_follow_entry_to_gpio_max_cycles",
) + tuple(
    f"first_follow_fault_{name}"
    for name in MUX_PHASE_B13_FOLLOW_BLOCK_FIELDS
)
MUX_PHASE_B13_AGG_BYTES = len(MUX_PHASE_B13_FIELDS) * 4
MUX_PHASE_B13_AGG_PAGE_COUNT = -(
    -MUX_PHASE_B13_AGG_BYTES // MUX_PAGE_DATA_SIZE)

# Phase 3-C1.2 unit B1.3-Diag1 USB correlation record (ops
# 16/17, D01 build only).  Fetched only when QUERY advertises
# MUX_FEATURE_PHASE_DIAG1; old firmware without the bit is
# unsupported, never zero counters, and op 16/17 are never
# sent to it.  Unmeasured / not-occurred fields are null;
# a measured zero stays 0.  Cumulative cycles are 64-bit
# lo/hi pairs combined by the parser.  The host residual
# (T0_raw - USB overlap in T0, same event only) is
# analysis-only and is null -- never clamped -- when the
# overlap exceeds T0, evidence is missing, or the
# generation mismatched.
MUX_OP_PHASE_DIAG1_SNAPSHOT = 16
MUX_OP_PHASE_DIAG1_PAGE = 17
MUX_PHASE_DIAG1_VERSION = 6
MUX_PHASE_DIAG1_V5_VERSION = 5
MUX_PHASE_DIAG1_V4_VERSION = 4
MUX_PHASE_DIAG1_V3_VERSION = 3
MUX_PHASE_DIAG1_V2_VERSION = 2
MUX_PHASE_DIAG1_V1_VERSION = 1
MUX_DIAG1_ROUTE_NAMES = (
    "normal", "retry_normal", "ht_hold", "first_fault",
    "secondary_fault", "guard_anomaly", "commit_fail",
)
MUX_DIAG1_UNKNOWN_REASON_NAMES = {
    0: "none", 1: "missing_history", 2: "generation_mismatch",
    3: "dma1_inactive", 4: "retto_base_contradiction",
    5: "nvic_state_missing", 6: "priority_inconsistent",
    7: "invalid_time", 8: "log_end_missing",
}
MUX_DIAG1_RESIDUAL_REASON_NAMES = {
    0: "ok", 1: "unknown_class", 2: "contradiction",
    3: "invalid_time", 4: "log_invalid",
    5: "overlap_exceeds_t0", 6: "generation_mismatch",
    7: "missing_history", 8: "v1_no_log_end",
}
MUX_DIAG1_USB_CLASS_NAMES = {0: "unknown", 1: "usb", 2: "no_usb"}
MUX_DIAG1_OUTCOME_NAMES = {
    0: "unknown", 1: "published", 2: "held", 3: "fault",
    4: "guard_fault", 5: "commit_fail",
}
MUX_DIAG1_CAUSE_NAMES = (
    "usbrst", "enumdne", "rxflvl", "oepint", "iepint", "sof",
    "usbsusp", "wkuint", "other",
)
MUX_DIAG1_SEGMENT_NAMES = (
    "t0", "first_obs", "retry_prep", "extra_obs", "tail",
)
MUX_DIAG1_EVIDENCE_KINDS = (
    "first_t0_over", "max_t0", "max_t0_no_usb", "first_fault",
    "first_retry_deadline_fail",
)
MUX_DIAG1_V1_EVIDENCE_HEADER_FIELDS = (
    "valid",
    "adc_seq",
    "reset_id",
    "start_serial",
    "entry_cycle",
    "first_t0_cycle",
    "first_gpio_pre_cycle",
    "exit_cycle",
    "t0_cycles",
    "entry_to_gpio_cycles",
    "isr_cycles",
    "uptime_ms",
    "prev_good_entry_cycle",
    "prev_good_isr_cycles",
    "prev_good_cnt",
    "half_flag",
    "boundary",
    "legacy_count",
    "total_count",
    "old_fault_reason",
    "old_detail_reason",
    "old_fail_mask",
    "phase_classification",
    "phase_reject_reason",
    "publish_outcome",
    "first_fault_relation",
    "usb_class",
    "usb_overlap_t0_cycles",
    "usb_overlap_total_cycles",
    "unclassified_cycles",
    "usb_event_count",
    "usb_omitted_count",
    "missing_count",
    "early_action",
    "early_cause_bits",
    "decision_delta_cycles",
    "extra_start_delta_cycles",
    "valid_mask_0",
    "valid_mask_1",
)
MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS = (
    "t0_delta",
    "t1_delta",
    "adc_before",
    "adc_after",
    "gpio_before",
    "gpio_after",
    "odt",
    "cnt_before",
    "cnt_after",
    "flags_before",
    "flags_after",
    "tail_valid",
    "tail_cnt",
    "tail_gpio",
    "phase_classification",
    "phase_reject_reason",
    "valid_mask",
)
MUX_DIAG1_V1_EVIDENCE_USB_FIELDS = (
    "seq",
    "irq_id",
    "entry_cycle",
    "exit_cycle",
    "gintsts",
    "gintmsk",
    "pending",
    "flags",
    "overlap_t0_cycles",
    "overlap_total_cycles",
    "ms_at_exit",
)
# Diag1 v1 field order (fd50716 layout, kept for decoding).
MUX_PHASE_DIAG1_V1_FIELDS = (
    "version",
    "byte_length",
    "snapshot_id",
    "valid_mask_0",
    "valid_mask_1",
    "valid_mask_2",
    "valid_mask_3",
    "valid_mask_4",
    "valid_mask_5",
    "valid_mask_6",
    "valid_mask_7",
    "valid_mask_8",
    "valid_mask_9",
    "valid_mask_10",
    "valid_mask_11",
    "valid_mask_12",
    "valid_mask_13",
    "valid_mask_14",
    "valid_mask_15",
    "valid_mask_16",
    "valid_mask_17",
    "valid_mask_18",
    "valid_mask_19",
    "valid_mask_20",
    "valid_mask_21",
    "valid_mask_22",
    "valid_mask_23",
    "valid_mask_24",
    "valid_mask_25",
    "valid_mask_26",
    "valid_mask_27",
    "diag_enabled",
    "allow_one_step",
    "allow_step0_complete",
    "profile_enabled",
    "reset_id",
    "start_serial",
    "hclk_hz",
    "pclk1_hz",
    "pclk2_hz",
    "tmr2_hz",
    "adc_hz",
    "period_n",
    "compare_k",
    "requested_delay_us",
    "c1_active",
    "c1_start_count",
    "c1_end_count",
    "c1_start_cycle",
    "c1_start_ms",
    "c1_end_cycle",
    "c1_end_ms",
    "c1_end_reason",
    "last_adc_exit_cycle",
    "last_adc_uptime_ms",
    "last_adc_seq",
    "nvic_prigroup",
    "nvic_prio_otghs",
    "nvic_prio_wkup",
    "nvic_prio_dma1_ch1",
    "nvic_prio_dma2_ch1",
    "nvic_prio_systick",
    "nvic_enable_otghs",
    "nvic_enable_wkup",
    "nvic_enable_dma1_ch1",
    "nvic_enable_dma2_ch1",
    "nvic_systick_tickint",
    "nvic_systick_enable",
    "nvic_unexpected_mask",
    "nvic_snapshot_cycle",
    "nvic_snapshot_ms",
    "otghs_clock_enabled",
    "gint_read_enabled",
    "crm_ahben1",
    "crm_apb2en",
    "first_mount_cycle",
    "first_mount_ms",
    "first_mount_before_diag_init",
    "mount_count",
    "suspend_count",
    "resume_count",
    "transition_total",
    "transition_overwritten",
    "transition0_type",
    "transition0_cycle",
    "transition0_ms",
    "transition0_valid_flags",
    "transition1_type",
    "transition1_cycle",
    "transition1_ms",
    "transition1_valid_flags",
    "transition2_type",
    "transition2_cycle",
    "transition2_ms",
    "transition2_valid_flags",
    "transition3_type",
    "transition3_cycle",
    "transition3_ms",
    "transition3_valid_flags",
    "transition4_type",
    "transition4_cycle",
    "transition4_ms",
    "transition4_valid_flags",
    "transition5_type",
    "transition5_cycle",
    "transition5_ms",
    "transition5_valid_flags",
    "transition6_type",
    "transition6_cycle",
    "transition6_ms",
    "transition6_valid_flags",
    "transition7_type",
    "transition7_cycle",
    "transition7_ms",
    "transition7_valid_flags",
    "usb_hs_count",
    "usb_wkup_count",
    "usb_total_count",
    "usb_max_cycles",
    "usb_max_irq_id",
    "usb_max_pending",
    "usb_max_gintsts",
    "usb_cumulative_lo",
    "usb_cumulative_hi",
    "usb_band_1500_1900_count",
    "usb_cause_usbrst_count",
    "usb_cause_enumdne_count",
    "usb_cause_rxflvl_count",
    "usb_cause_oepint_count",
    "usb_cause_iepint_count",
    "usb_cause_sof_count",
    "usb_cause_usbsusp_count",
    "usb_cause_wkuint_count",
    "usb_cause_other_count",
    "usb_first_usbrst_seq",
    "usb_first_usbrst_cycle",
    "usb_first_usbrst_ms",
    "usb_first_enumdne_seq",
    "usb_first_enumdne_cycle",
    "usb_first_enumdne_ms",
    "usb_gint_not_acquired_count",
    "usb_dma1_active_count",
    "usb_retto_base_count",
    "usb_c1_hs_count",
    "usb_c1_wkup_count",
    "usb_c1_total_count",
    "usb_c1_max_cycles",
    "usb_c1_max_irq_id",
    "usb_c1_max_pending",
    "usb_c1_max_gintsts",
    "usb_c1_cumulative_lo",
    "usb_c1_cumulative_hi",
    "usb_c1_band_1500_1900_count",
    "usb_c1_cause_usbrst_count",
    "usb_c1_cause_enumdne_count",
    "usb_c1_cause_rxflvl_count",
    "usb_c1_cause_oepint_count",
    "usb_c1_cause_iepint_count",
    "usb_c1_cause_sof_count",
    "usb_c1_cause_usbsusp_count",
    "usb_c1_cause_wkuint_count",
    "usb_c1_cause_other_count",
    "usb_c1_first_usbrst_seq",
    "usb_c1_first_usbrst_cycle",
    "usb_c1_first_usbrst_ms",
    "usb_c1_first_enumdne_seq",
    "usb_c1_first_enumdne_cycle",
    "usb_c1_first_enumdne_ms",
    "usb_c1_gint_not_acquired_count",
    "usb_c1_dma1_active_count",
    "usb_c1_retto_base_count",
    "adc_isr_count",
    "usb_events_overlapping",
    "adc_isr_with_usb",
    "adc_isr_unknown",
    "missing_event_count",
    "incomplete_event_count",
    "generation_mismatch_count",
    "ring_overwrite_count",
    "read_race_count",
    "total_overlap_lo",
    "total_overlap_hi",
    "unclassified_lo",
    "unclassified_hi",
    "segment_t0_event_count",
    "segment_t0_isr_count",
    "segment_t0_overlap_lo",
    "segment_t0_overlap_hi",
    "segment_first_obs_event_count",
    "segment_first_obs_isr_count",
    "segment_first_obs_overlap_lo",
    "segment_first_obs_overlap_hi",
    "segment_retry_prep_event_count",
    "segment_retry_prep_isr_count",
    "segment_retry_prep_overlap_lo",
    "segment_retry_prep_overlap_hi",
    "segment_extra_obs_event_count",
    "segment_extra_obs_isr_count",
    "segment_extra_obs_overlap_lo",
    "segment_extra_obs_overlap_hi",
    "segment_tail_event_count",
    "segment_tail_isr_count",
    "segment_tail_overlap_lo",
    "segment_tail_overlap_hi",
    "t0_usb_count",
    "t0_usb_total_lo",
    "t0_usb_total_hi",
    "t0_usb_max_cycles",
    "t0_usb_over1200_count",
    "t0_no_usb_count",
    "t0_no_usb_total_lo",
    "t0_no_usb_total_hi",
    "t0_no_usb_max_cycles",
    "t0_no_usb_over1200_count",
    "t0_unknown_count",
    "t0_unknown_total_lo",
    "t0_unknown_total_hi",
    "t0_unknown_max_cycles",
    "t0_unknown_over1200_count",
    "t0_over_count",
    "usb_log_max_cycles",
    "adc_finalize_max_cycles",
    "adc_finalize_last_cycles",
    "ring_latest_seq",
    "ring_consumed_seq",
) + tuple(
    f"{kind}_{name}"
    for kind in MUX_DIAG1_EVIDENCE_KINDS
    for name in (
        MUX_DIAG1_V1_EVIDENCE_HEADER_FIELDS
        + tuple(
            f"attempt{a}_{name}" for a in range(3)
            for name in MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS
        )
        + tuple(
            f"usb{u}_{name}" for u in range(4)
            for name in MUX_DIAG1_V1_EVIDENCE_USB_FIELDS
        )
    )
)
MUX_PHASE_DIAG1_V1_BYTES = len(MUX_PHASE_DIAG1_V1_FIELDS) * 4
MUX_PHASE_DIAG1_V1_PAGE_COUNT = -(
    -MUX_PHASE_DIAG1_V1_BYTES // MUX_PAGE_DATA_SIZE)

# Diag1 v2 (Fix1): handler/occupied separation, inclusive
# counters, C1 config snapshot, NVIC contradiction fields.
# Mirrors include/mux_diag1.h / src/mux_diag1.c assemble order.
MUX_DIAG1_V2_EVIDENCE_HEADER_FIELDS = (
    MUX_DIAG1_V1_EVIDENCE_HEADER_FIELDS + (
        "t0_handler_overlap_cycles",
        "t0_occupied_overlap_cycles",
        "t0_handler_residual_valid",
        "t0_occupied_residual_valid",
        "t0_residual_reason",
        "usb_unknown_reason",
        "contradiction_event_count",
        "t0_handler_event_count",
        "t0_occupied_event_count",
        "core_cycles",
        "post_core_cycles",
        "inclusive_cycles",
        "finalize_cycles",
        "route",
        "retry",
        "prev_good_inclusive_cycles",
        "unresolved_deadline_next_start",
        "segment_unknown",
        "c1_config_start_serial",
        "c1_config_reset_id",
        "c1_config_start_cycle",
        "c1_config_hclk_hz",
        "c1_config_pclk1_hz",
        "c1_config_pclk2_hz",
        "c1_config_tmr2_hz",
        "c1_config_adc_hz",
        "c1_config_period_n",
        "c1_config_compare_k",
        "c1_config_requested_delay_us",
        "c1_config_valid",
        "valid_mask_2",
    )
)
# Diag1 v3 (Fix2): separated evidence counts and the
# occupied completeness split.  t0_occupied_overlap_cycles
# is the confirmed value (header-mask clear = null when
# incomplete); the raw union of obtained intervals and the
# completeness flag are explicit.  v1/v2 layouts above are
# byte-identical to their firmware.
MUX_DIAG1_EVIDENCE_HEADER_FIELDS = (
    MUX_DIAG1_V2_EVIDENCE_HEADER_FIELDS + (
        "usb_evidence_candidate_count",
        "usb_stored_count",
        "usb_evidence_omitted_count",
        "t0_occupied_overlap_raw_cycles",
        "t0_occupied_complete",
    )
)
MUX_DIAG1_EVIDENCE_USB_FIELDS = MUX_DIAG1_V1_EVIDENCE_USB_FIELDS + (
    "log_end_cycle",
    "overlap_t0_handler_cycles",
    "overlap_t0_occupied_cycles",
)


# Diag1 v4 (Fix4): v3 prefix byte-identical, then a 71-field
# tail with its own 3 mask words (main 39 masks cover only
# the 1222-field v3 prefix).  finalize_cycles in evidence is
# masked out (null) in v4; ISR capture and deferred times
# are separate tail/evidence-extension fields.
MUX_PHASE_DIAG1_V4_TAIL_FIELDS = (
    "deferred_tail_mask_0", "deferred_tail_mask_1",
    "deferred_tail_mask_2",
    "deferred_queue_capacity", "deferred_per_call_max",
    "deferred_budget_cycles", "deferred_enqueued_count",
    "deferred_processed_count", "deferred_pending_count",
    "deferred_dropped_count", "deferred_pool_incomplete_count",
    "deferred_expired_count", "deferred_cutoff_count",
    "deferred_cutoff_start_seq", "deferred_fast_no_count",
    "deferred_prio_unknown_count", "deferred_queue_max_depth",
    "deferred_processed_through_seq", "deferred_final_adc_seq",
    "deferred_calls", "deferred_budget_exhausted_count",
    "deferred_max_cycles", "deferred_last_cycles",
    "deferred_total_lo", "deferred_total_hi",
    "deferred_max_residence_cycles",
    "deferred_max_residence_seq_diff",
    "deferred_capture_max_cycles", "deferred_capture_last_cycles",
    "first_ht_valid", "first_ht_adc_seq", "first_ht_reset_id",
    "first_ht_start_serial", "first_ht_entry_cycle",
    "first_ht_first_t0_cycle", "first_ht_exit_cycle",
    "first_ht_t0_cycles", "first_ht_core_cycles",
    "first_ht_post_core_cycles", "first_ht_inclusive_cycles",
    "first_ht_outcome", "first_ht_route", "first_ht_usb_class",
    "first_ht_capture_cycles", "first_ht_deferred_cycles",
    "first_ht_reason_mask", "first_ht_processed",
    "first_ht_period_n", "first_ht_compare_k",
    "first_ht_requested_delay_us",
    "first_ht_prev_good_inclusive_cycles",
) + tuple(
    f"{kind}_{name}" for kind in MUX_DIAG1_EVIDENCE_KINDS
    for name in ("capture_cycles", "deferred_cycles",
                 "reason_mask", "usb_captured_count")
)

# Diag1 v5 (Fix6): v4 prefix byte-identical, then a
# 100-field tail with its own 4 mask words: per-path cost
# aggregates (6 paths x count/max_inclusive+seq/
# max_capture+seq/over_count) and same-event records
# (serial first HT, normal inclusive max, normal before
# primary fault, primary fault; 15 fields each, unmeasured
# next-entry interval is null, next_state 0 none /
# 1 immediate / 2 intervening).  ADC sequences wrap
# through 0 in v5; comparisons are modular (< 2^31 span).
MUX_DIAG1_PATH_NAMES = (
    "startup_ht", "restart_ht", "normal_fast_no",
    "normal_detailed", "primary_fault", "secondary_fault",
)
MUX_DIAG1_EVENT_NAMES = (
    "serial_first_ht", "normal_max",
    "normal_before_primary", "primary_fault",
)
MUX_PHASE_DIAG1_V5_TAIL_FIELDS = (
    "path_tail_mask_0", "path_tail_mask_1",
    "path_tail_mask_2", "path_tail_mask_3",
) + tuple(
    f"path_{path}_{name}" for path in MUX_DIAG1_PATH_NAMES
    for name in ("count", "max_inclusive_cycles",
                 "max_inclusive_seq", "max_capture_cycles",
                 "max_capture_seq", "over_period_count")
) + tuple(
    f"event_{event}_{name}" for event in MUX_DIAG1_EVENT_NAMES
    for name in ("valid", "start_serial", "reset_id",
                 "adc_seq", "path", "reason_mask",
                 "disposition", "t0_cycles", "core_cycles",
                 "capture_cycles", "post_core_cycles",
                 "inclusive_cycles", "next_entry_interval",
                 "next_state", "entry_cycle")
)

# Diag1 v6 (Fix7): v5 prefix byte-identical, then a
# 267-field tail with its own 9 mask words.  Dedicated
# occurrence events keep identity when timing is invalid
# (timing fields null); per-path validity counts separate
# occurrence from measurement; post-a2 fields are all null
# in the OFF build.  Max page index 141 fits the u16LE
# page_index comm spec.
MUX_DIAG1_OCC_EVENT_NAMES = (
    "startup_ht", "restart_ht",
    "normal_before_primary_occurrence",
    "primary_fault_occurrence",
)
MUX_DIAG1_PRIMARY_RELATION_NAMES = {
    0: "none", 1: "unknown", 2: "immediate",
    3: "intervening", 4: "no_preceding_normal",
}
MUX_DIAG1_POST_RECORD_NAMES = (
    "max_inclusive", "max_entry_to_a3",
)
MUX_PHASE_DIAG1_V6_TAIL_FIELDS = tuple(
    f"fix7_tail_mask_{i}" for i in range(9)
) + (
    "post_a2_enabled", "restart_ht_replacement_count",
    "primary_relation_state",
    "primary_relation_intervening_count",
    "primary_relation_generation_change",
    "primary_relation_previous_path",
    "primary_relation_previous_adc_seq",
    "primary_relation_previous_start_serial",
    "primary_relation_previous_reset_id",
    "primary_relation_previous_timing_valid",
) + tuple(
    f"occ_{event}_{name}" for event in MUX_DIAG1_OCC_EVENT_NAMES
    for name in ("valid", "timing_valid", "capture_valid",
                 "start_serial", "reset_id", "adc_seq", "path",
                 "reason_mask", "disposition", "t0_cycles",
                 "core_cycles", "capture_cycles",
                 "post_core_cycles", "inclusive_cycles",
                 "next_entry_interval", "next_state",
                 "entry_cycle")
) + tuple(
    f"path_{path}_{name}" for path in MUX_DIAG1_PATH_NAMES
    for name in ("inclusive_valid_count",
                 "inclusive_invalid_count",
                 "capture_valid_count",
                 "capture_invalid_count")
) + tuple(
    f"post_a2_{path}_{name}" for path in MUX_DIAG1_PATH_NAMES
    for name in ("count", "invalid_count", "missing_count",
                 "over_period_count", "max_post_a2_cycles",
                 "max_post_a2_seq", "max_entry_to_a3_cycles",
                 "max_entry_to_a3_seq")
) + tuple(
    f"post_a2_{path}_{record}_{name}"
    for path in MUX_DIAG1_PATH_NAMES
    for record in MUX_DIAG1_POST_RECORD_NAMES
    for name in ("valid", "reset_id", "start_serial",
                 "adc_seq", "inclusive_cycles",
                 "post_a2_cycles", "entry_to_a3_cycles",
                 "remaining_cycles", "next_entry_interval")
)

def _diag1_fields(mask_words, evidence_header_fields):
    fields = ["version", "byte_length", "snapshot_id"]
    fields += [f"valid_mask_{i}" for i in range(mask_words)]
    fields += [
        "diag_enabled", "allow_one_step", "allow_step0_complete",
        "profile_enabled", "reset_id", "start_serial",
        "hclk_hz", "pclk1_hz", "pclk2_hz", "tmr2_hz", "adc_hz",
        "period_n", "compare_k", "requested_delay_us",
    ]
    fields += [f"current_config_{n}" for n in (
        "start_serial", "reset_id", "hclk_hz", "pclk1_hz",
        "pclk2_hz", "tmr2_hz", "adc_hz", "period_n", "compare_k",
        "requested_delay_us", "valid")]
    fields += [f"c1_config_{n}" for n in (
        "start_serial", "reset_id", "start_cycle", "start_ms",
        "hclk_hz", "pclk1_hz", "pclk2_hz", "tmr2_hz", "adc_hz",
        "period_n", "compare_k", "requested_delay_us", "valid")]
    fields += [
        "c1_active", "c1_start_count", "c1_end_count",
        "c1_start_cycle", "c1_start_ms", "c1_latest_start_cycle",
        "c1_latest_start_ms", "c1_end_cycle", "c1_end_ms",
        "c1_end_reason", "last_adc_exit_cycle",
        "last_adc_uptime_ms", "last_adc_seq",
        "nvic_prigroup", "nvic_prio_otghs", "nvic_prio_wkup",
        "nvic_prio_dma1_ch1", "nvic_prio_dma2_ch1",
        "nvic_prio_systick", "nvic_enable_otghs",
        "nvic_enable_wkup", "nvic_enable_dma1_ch1",
        "nvic_enable_dma2_ch1", "nvic_systick_tickint",
        "nvic_systick_enable", "nvic_unexpected_mask",
        "nvic_snapshot_cycle", "nvic_snapshot_ms",
        "otghs_clock_enabled", "gint_read_enabled",
        "crm_ahben1", "crm_apb2en", "first_mount_cycle",
        "first_mount_ms", "first_mount_before_diag_init",
        "mount_count", "suspend_count", "resume_count",
        "transition_total", "transition_overwritten",
    ]
    for i in range(8):
        fields += [f"transition{i}_{n}" for n in (
            "type", "cycle", "ms", "valid_flags")]
    for prefix in ("usb", "usb_c1"):
        fields += [f"{prefix}_{n}" for n in (
            "hs_count", "wkup_count", "total_count", "max_cycles",
            "max_irq_id", "max_pending", "max_gintsts",
            "cumulative_lo", "cumulative_hi",
            "band_1500_1900_count")]
        fields += [f"{prefix}_cause_{c}_count"
                   for c in MUX_DIAG1_CAUSE_NAMES]
        fields += [f"{prefix}_{n}" for n in (
            "first_usbrst_seq", "first_usbrst_cycle",
            "first_usbrst_ms", "first_enumdne_seq",
            "first_enumdne_cycle", "first_enumdne_ms",
            "gint_not_acquired_count", "dma1_active_count",
            "retto_base_count", "occupied_max_cycles",
            "event_log_max_cycles", "occupied_cumulative_lo",
            "occupied_cumulative_hi", "log_cumulative_lo",
            "log_cumulative_hi")]
    fields += [
        "adc_isr_count", "usb_events_overlapping",
        "adc_isr_with_usb", "adc_isr_unknown",
        "missing_event_count", "incomplete_event_count",
        "generation_mismatch_count", "ring_overwrite_count",
        "read_race_count", "total_overlap_lo", "total_overlap_hi",
        "unclassified_lo", "unclassified_hi",
    ]
    for seg in MUX_DIAG1_SEGMENT_NAMES:
        fields += [f"segment_{seg}_{n}" for n in (
            "event_count", "isr_count", "overlap_lo", "overlap_hi")]
    for group in ("usb", "no_usb", "unknown"):
        fields += [f"t0_{group}_{n}" for n in (
            "count", "total_lo", "total_hi", "max_cycles",
            "over1200_count")]
    fields += [
        "t0_over_count", "usb_log_max_cycles",
        "adc_finalize_max_cycles", "adc_finalize_last_cycles",
        "ring_latest_seq", "ring_consumed_seq",
        "contradiction_event_count",
        "contradiction_adc_isr_count",
        "t0_raw_overlap_isr_count",
        "t0_raw_overlap_event_count",
        "unresolved_deadline_next_start_count",
        "segment_unknown_count", "adc_timing_invalid_count",
        "adc_core_max_cycles", "adc_inclusive_max_cycles",
        "adc_inclusive_over_period_count", "adc_retry_count",
        "adc_retry_inclusive_max_cycles",
        "adc_retry_inclusive_over_period_count",
        "adc_inclusive_max_adc_seq",
        "adc_inclusive_max_core_cycles",
        "adc_inclusive_max_post_core_cycles",
        "adc_inclusive_max_route",
    ]
    for route in MUX_DIAG1_ROUTE_NAMES:
        fields += [f"adc_route_{route}_{n}" for n in (
            "count", "inclusive_over_period_count",
            "inclusive_max_cycles")]
    for kind in MUX_DIAG1_EVIDENCE_KINDS:
        fields += [f"{kind}_{n}"
                   for n in evidence_header_fields]
        for a in range(3):
            fields += [f"{kind}_attempt{a}_{n}" for n in
                       MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS]
        for u in range(4):
            fields += [f"{kind}_usb{u}_{n}" for n in
                       MUX_DIAG1_EVIDENCE_USB_FIELDS]
    return tuple(fields)


MUX_PHASE_DIAG1_V2_FIELDS = _diag1_fields(
    38, MUX_DIAG1_V2_EVIDENCE_HEADER_FIELDS)
MUX_PHASE_DIAG1_V2_BYTES = len(MUX_PHASE_DIAG1_V2_FIELDS) * 4
MUX_PHASE_DIAG1_V2_PAGE_COUNT = -(
    -MUX_PHASE_DIAG1_V2_BYTES // MUX_PAGE_DATA_SIZE)
MUX_PHASE_DIAG1_V3_FIELDS = _diag1_fields(
    39, MUX_DIAG1_EVIDENCE_HEADER_FIELDS)
MUX_PHASE_DIAG1_V3_BYTES = len(MUX_PHASE_DIAG1_V3_FIELDS) * 4
MUX_PHASE_DIAG1_V3_PAGE_COUNT = -(
    -MUX_PHASE_DIAG1_V3_BYTES // MUX_PAGE_DATA_SIZE)
MUX_PHASE_DIAG1_V4_FIELDS = (
    MUX_PHASE_DIAG1_V3_FIELDS + MUX_PHASE_DIAG1_V4_TAIL_FIELDS)
MUX_PHASE_DIAG1_V4_BYTES = len(MUX_PHASE_DIAG1_V4_FIELDS) * 4
MUX_PHASE_DIAG1_V4_PAGE_COUNT = -(
    -MUX_PHASE_DIAG1_V4_BYTES // MUX_PAGE_DATA_SIZE)
MUX_PHASE_DIAG1_V5_FIELDS = (
    MUX_PHASE_DIAG1_V4_FIELDS + MUX_PHASE_DIAG1_V5_TAIL_FIELDS)
MUX_PHASE_DIAG1_V5_BYTES = len(MUX_PHASE_DIAG1_V5_FIELDS) * 4
MUX_PHASE_DIAG1_V5_PAGE_COUNT = -(
    -MUX_PHASE_DIAG1_V5_BYTES // MUX_PAGE_DATA_SIZE)
MUX_PHASE_DIAG1_V6_FIELDS = (
    MUX_PHASE_DIAG1_V5_FIELDS + MUX_PHASE_DIAG1_V6_TAIL_FIELDS)
MUX_PHASE_DIAG1_V6_BYTES = len(MUX_PHASE_DIAG1_V6_FIELDS) * 4
MUX_PHASE_DIAG1_V6_PAGE_COUNT = -(
    -MUX_PHASE_DIAG1_V6_BYTES // MUX_PAGE_DATA_SIZE)
MUX_PHASE_DIAG1_FIELDS = MUX_PHASE_DIAG1_V6_FIELDS
MUX_PHASE_DIAG1_BYTES = MUX_PHASE_DIAG1_V6_BYTES
MUX_PHASE_DIAG1_PAGE_COUNT = MUX_PHASE_DIAG1_V6_PAGE_COUNT
# version -> (fields, bytes, pages, valid-mask words,
#             evidence header fields, evidence usb fields)
MUX_PHASE_DIAG1_LAYOUTS = {
    1: (MUX_PHASE_DIAG1_V1_FIELDS, MUX_PHASE_DIAG1_V1_BYTES,
        MUX_PHASE_DIAG1_V1_PAGE_COUNT, 28,
        MUX_DIAG1_V1_EVIDENCE_HEADER_FIELDS,
        MUX_DIAG1_V1_EVIDENCE_USB_FIELDS),
    2: (MUX_PHASE_DIAG1_V2_FIELDS, MUX_PHASE_DIAG1_V2_BYTES,
        MUX_PHASE_DIAG1_V2_PAGE_COUNT, 38,
        MUX_DIAG1_V2_EVIDENCE_HEADER_FIELDS,
        MUX_DIAG1_EVIDENCE_USB_FIELDS),
    3: (MUX_PHASE_DIAG1_V3_FIELDS, MUX_PHASE_DIAG1_V3_BYTES,
        MUX_PHASE_DIAG1_V3_PAGE_COUNT, 39,
        MUX_DIAG1_EVIDENCE_HEADER_FIELDS,
        MUX_DIAG1_EVIDENCE_USB_FIELDS),
    4: (MUX_PHASE_DIAG1_V4_FIELDS, MUX_PHASE_DIAG1_V4_BYTES,
        MUX_PHASE_DIAG1_V4_PAGE_COUNT, 39,
        MUX_DIAG1_EVIDENCE_HEADER_FIELDS,
        MUX_DIAG1_EVIDENCE_USB_FIELDS),
    5: (MUX_PHASE_DIAG1_V5_FIELDS, MUX_PHASE_DIAG1_V5_BYTES,
        MUX_PHASE_DIAG1_V5_PAGE_COUNT, 39,
        MUX_DIAG1_EVIDENCE_HEADER_FIELDS,
        MUX_DIAG1_EVIDENCE_USB_FIELDS),
    6: (MUX_PHASE_DIAG1_V6_FIELDS, MUX_PHASE_DIAG1_V6_BYTES,
        MUX_PHASE_DIAG1_V6_PAGE_COUNT, 39,
        MUX_DIAG1_EVIDENCE_HEADER_FIELDS,
        MUX_DIAG1_EVIDENCE_USB_FIELDS),
}

HISTOGRAM_NAMES = (
    "fast_duration",
    "fast_period",
    "dma_isr",
    "timer_isr",
    "usb_task",
    "layout_task",
    "xinput_task",
    "joystick_task",
    "rgb_task",
    "command_task",
)

CSV_COLUMNS = (
    "sample_index",
    "timestamp_mid_s",
    "round_trip_ms",
    "generation",
    "matrix_scan_count",
    "overload_missed",
    "divider",
    "window_dt_s",
    "window_dG",
    "window_dM",
    "window_dL",
    "raw_hz",
    "actual_hz",
    "expected_hz",
    "effective_divider",
    "missed_rate",
    "valid",
    "invalid_reason",
)

# Columns appended after the legacy CSV columns above.  The legacy columns
# (including "valid" and "invalid_reason") stay first and unchanged so old
# parsers keep working; these stay blank in legacy (non---profile) mode.
PROFILE_CSV_COLUMNS = (
    "reset_id",
    "snapshot_id",
    "elapsed_cycles",
    "clock_hz",
    "dma_irq_count",
    "dma_cycles",
    "dma_pct",
    "fast_count",
    "fast_wall_cycles",
    "fast_net_cycles",
    "gap_cycles",
    "gap_irq_cycles",
    "period_gt_62p5_count",
    "budget_breaks",
    "unclassified_pct",
    "exclude_reason",
)

# Columns appended after the profile columns for --lite windows.  The
# legacy and profile column order is unchanged; these stay blank in
# legacy/profile mode, and the Full-only profile diff columns above
# (dma_pct, fast_net_cycles, gap_irq_cycles, unclassified_pct, ...)
# stay blank in lite mode.  reset_id/snapshot_id/elapsed_cycles/
# clock_hz reuse the profile columns.  "lite_note" records why an
# estimate was withheld (e.g. a missing DMA step) on a valid window.
LITE_CSV_COLUMNS = (
    "lite_build_mode",
    "dma_sample_count",
    "dma_sample_cycles_sum",
    "dma_mean_sample_cycles",
    "dma_sample_max_since_reset",
    "dma_completions_est",
    "dma_body_pct_est",
    "dma_step_sample_counts",
    "fast_sample_count",
    "fast_wall_us_sample_mean",
    "period_gt_62p5_sample_frac",
    "actual_hz_device",
    "raw_hz_device",
    "lite_note",
)

# Columns appended after the lite columns for --mux-dma windows.  The
# legacy/profile/lite column order is unchanged; these stay blank in
# other modes.  reset_id/snapshot_id/clock_hz reuse the profile columns
# (elapsed_cycles carries the raw device_cycle_count), and valid /
# exclude_reason reuse the legacy/profile columns.  The snapshot fields
# come first, then the host-time window deltas and rates.
# observed_wait_cycles is blank when the firmware reports 0 (unmeasured),
# never a measured zero.
MUX_CSV_COLUMNS = (
    "mode",
    "state_flags",
    "device_cycle_count",
    "adc_hz",
    "adc_div_field",
    "cctrl_after_reset",
    "cctrl_runtime",
    "tmr_period_n",
    "tmr_compare_k",
    "requested_delay_us",
    "observed_wait_cycles",
    "gpio_dma_remaining",
    "adc_dma_remaining",
    "half_count",
    "full_count",
    "irq_entries",
    "published_generations",
    "rejected_frames",
    "error_count",
    "fallback_count",
    "fault_reason",
    "max_isr_cycles",
    "full_scan_generation",
    "adc_start_path",
    "delta_published",
    "delta_half",
    "delta_full",
    "delta_irq",
    "published_hz",
    "half_hz",
    "full_hz",
    "irq_hz",
)
# Snapshot-backed prefix of MUX_CSV_COLUMNS; the rest are window diffs.
MUX_SNAPSHOT_CSV_FIELDS = MUX_CSV_COLUMNS[:24]
MUX_WINDOW_CSV_FIELDS = MUX_CSV_COLUMNS[24:]

ALL_CSV_COLUMNS = (
    CSV_COLUMNS + PROFILE_CSV_COLUMNS + LITE_CSV_COLUMNS + MUX_CSV_COLUMNS
)

# Longitudinal per-task CSV (--task-csv).  "calls" and the other count
# columns without a suffix are window deltas; maximum values are never
# subtracted and carry "_since_reset" in their name.
TASK_CSV_COLUMNS = (
    "window_id",
    "task_id",
    "task_name",
    "calls",
    "calls_since_reset",
    "wall_cycles_window",
    "wall_cycles_since_reset",
    "net_cycles_window",
    "net_cycles_since_reset",
    "max_wall_cycles_since_reset",
    "max_net_cycles_since_reset",
    "delay_total_us_window",
    "delay_max_us_since_reset",
    "delay_ge_period_count",
    "matrix_deadline_crossed_count",
    "matrix_overdue_at_start_count",
    "budget_break_count",
    # Appended for --lite task rows; blank in profile rows.
    "sample_count_window",
    "mean_wall_cycles_sample",
    "measured",
)


def find_raw_hid_device(vid: int | None, pid: int | None):
    import hid

    candidates = []
    for dev in hid.enumerate():
        if vid is not None and dev["vendor_id"] != vid:
            continue
        if pid is not None and dev["product_id"] != pid:
            continue
        if dev.get("usage_page") != RAW_HID_USAGE_PAGE:
            continue
        if dev.get("usage") != RAW_HID_USAGE:
            continue
        candidates.append(dev)

    if not candidates:
        return None
    if len(candidates) > 1:
        print("Multiple Raw HID interfaces found; using the first one.", file=sys.stderr)
    return candidates[0]


def open_device(vid: int | None, pid: int | None):
    import hid

    dev_info = find_raw_hid_device(vid, pid)
    if dev_info is None:
        raise RuntimeError(
            "Raw HID interface not found. "
            "Is the keyboard connected and enumerated?"
        )

    device = hid.device()
    device.open_path(dev_info["path"])
    device.set_nonblocking(False)
    return device, dev_info


def send_command(device, command_id: int, payload: bytes = b""):
    report = bytes([command_id]) + payload
    report = report.ljust(RAW_HID_EP_SIZE, b"\x00")
    if len(report) != RAW_HID_EP_SIZE:
        raise ValueError(f"Report length {len(report)} != {RAW_HID_EP_SIZE}")
    # Prepend report ID 0 for Windows hidapi. TinyUSB Raw HID uses report ID 0
    # but the descriptor does not declare a report ID, so the report ID byte
    # must be included in the write call and is stripped by the OS on read.
    written = device.write(bytes([0]) + report)
    if written != 1 + RAW_HID_EP_SIZE:
        raise RuntimeError(
            f"Incomplete write: {written} bytes (expected {1 + RAW_HID_EP_SIZE})"
        )


def read_response(device, expected_command_id: int, timeout_ms: int = 1000) -> bytes:
    data = device.read(RAW_HID_EP_SIZE, timeout_ms)
    if not data:
        raise RuntimeError("No response from device (timeout)")
    if len(data) < RAW_HID_EP_SIZE:
        raise RuntimeError(f"Short response: {len(data)} bytes")
    response = bytes(data)
    if response[0] != expected_command_id:
        raise RuntimeError(
            f"Unexpected response command id: {response[0]} (expected {expected_command_id})"
        )
    return response


def send_command_and_read_response(
    device, command_id: int, payload: bytes = b"", timeout_ms: int = 1000
) -> bytes:
    send_command(device, command_id, payload)
    return read_response(device, command_id, timeout_ms)


def parse_matrix_diagnostics(response: bytes):
    # command_id (1) + payload (63)
    if response[0] != COMMAND_GET_MATRIX_SCAN_DIAGNOSTICS:
        raise RuntimeError(f"Unexpected response command id: {response[0]}")

    payload = response[1:]
    fmt = "<" + "I" * 15 + "H" + "B"  # 15 uint32 + 1 uint16 + 1 uint8 = 63 bytes
    fields = struct.unpack(fmt, payload[: struct.calcsize(fmt)])
    return {
        "scan_count": fields[0],
        "matrix_scan_hz": fields[1],
        "last_matrix_scan_us": fields[2],
        "max_matrix_scan_us": fields[3],
        "raw_scan_hz": fields[4],
        "last_raw_scan_us": fields[5],
        "max_raw_scan_us": fields[6],
        "full_scan_generation": fields[7],
        "missed_generation_count": fields[8],
        "matrix_processing_divider": fields[9],
        "intentional_skip_count": fields[10],
        "coalesced_generation_count": fields[11],
        "overload_missed_generation_count": fields[12],
        "scheduler_budget_exhausted_count": fields[13],
        "matrix_catchup_scan_count": fields[14],
        "expected_matrix_scan_hz": fields[15],
        "matrix_fast_overrun_count": fields[16],
    }


def parse_analog_diagnostics(response: bytes):
    if response[0] != COMMAND_GET_ANALOG_SCAN_DIAGNOSTICS:
        raise RuntimeError(f"Unexpected response command id: {response[0]}")

    payload = response[1:]
    # Phase-2 firmware appends dma_error_count, hw_fallback_count and
    # adc_start_path (0=TMR6, 1=TMR2 HW trigger, 2=TMR6 after HW fallback).
    fmt = "<" + "H" * 2 + "I" * 14  # 2 uint16 + 14 uint32 = 60 bytes
    if len(payload) < struct.calcsize(fmt):
        fmt = "<" + "H" * 2 + "I" * 11  # legacy 48-byte layout
    fields = struct.unpack(fmt, payload[: struct.calcsize(fmt)])
    diag = {
        "mux_sample_delay_us": fields[0],
        "mux_step_count": fields[1],
        "scan_count": fields[2],
        "last_scan_cycles": fields[3],
        "max_scan_cycles": fields[4],
        "last_scan_us": fields[5],
        "max_scan_us": fields[6],
        "estimated_scan_hz": fields[7],
        "bad_channel_id_count": fields[8],
        "dma_overrun_count": fields[9],
        "overrun_count": fields[10],
        "spi_error_count": fields[11],
        "missed_scan_count": fields[12],
        "dma_error_count": fields[13] if len(fields) > 13 else None,
        "hw_fallback_count": fields[14] if len(fields) > 14 else None,
        "adc_start_path": fields[15] if len(fields) > 15 else None,
    }
    return diag


def parse_histogram_response(response: bytes):
    if response[0] == COMMAND_UNKNOWN:
        return None
    if response[0] != COMMAND_GET_SCAN_TIMING_HISTOGRAM:
        raise RuntimeError(f"Unexpected response command id: {response[0]}")

    payload = response[1:]
    fmt = "<B3x6I"
    fields = struct.unpack(fmt, payload[: struct.calcsize(fmt)])
    return {
        "index": fields[0],
        "count": fields[1],
        "median_cycles": fields[2],
        "p95_cycles": fields[3],
        "p99_cycles": fields[4],
        "max_cycles": fields[5],
        "cpu_hz": fields[6],
    }


def query_histograms(device):
    histograms = []
    for index in range(len(HISTOGRAM_NAMES)):
        send_command(device, COMMAND_GET_SCAN_TIMING_HISTOGRAM, bytes([index]))
        data = device.read(RAW_HID_EP_SIZE, 1000)
        if not data:
            raise RuntimeError("No response from device (timeout)")
        if len(data) < RAW_HID_EP_SIZE:
            raise RuntimeError(f"Short response: {len(data)} bytes")
        response = bytes(data)
        if response[0] == COMMAND_UNKNOWN:
            return None
        if response[0] != COMMAND_GET_SCAN_TIMING_HISTOGRAM:
            raise RuntimeError(
                f"Unexpected response command id: {response[0]} "
                f"(expected {COMMAND_GET_SCAN_TIMING_HISTOGRAM})"
            )
        histograms.append(parse_histogram_response(response))
    return histograms


class ProfileError(RuntimeError):
    """A scan-profile protocol failure with a machine-readable reason.

    The reason doubles as the window exclude_reason when the failure
    happens while fetching a window snapshot.
    """

    def __init__(self, reason: str, message: str | None = None):
        self.reason = reason
        # Failure location, filled in by the phase fetch boundary
        # (stage/op/page/direction/byte counts/known IDs) so a
        # partial JSON can say exactly where acquisition stopped.
        self.stage = None
        self.op = None
        self.page = None
        self.direction = None
        self.expected_bytes = None
        self.actual_bytes = None
        self.snapshot_id = None
        self.reset_id = None
        self.exception_reason = None
        self.original_reason = None
        super().__init__(message or reason)


class ProfileUnsupportedError(ProfileError):
    """Firmware answered 255 to command 170: no scan profile support."""

    def __init__(self):
        super().__init__(
            "profile_unsupported",
            "firmware does not support the scan profile command "
            f"{COMMAND_SCAN_PROFILE} (answered {COMMAND_UNKNOWN})",
        )


def _profile_read_response(device, timeout_ms: int = 1000,
                           op: int = PROFILE_OP_QUERY) -> bytes:
    data = device.read(RAW_HID_EP_SIZE, timeout_ms)
    if not data:
        raise ProfileError(
            "timeout", "No response from device (timeout) for scan profile"
        )
    if len(data) < RAW_HID_EP_SIZE:
        raise ProfileError(
            "short_response", f"Short scan profile response: {len(data)} bytes"
        )
    response = bytes(data)
    if response[0] == COMMAND_UNKNOWN:
        # 255 to the initial query means the firmware has no scan profile
        # support.  After a successful query the same answer means that
        # specific operation failed (e.g. a page read whose expected
        # snapshot_id no longer matches), which excludes the window
        # instead of aborting the measurement as "unsupported".
        if op == PROFILE_OP_QUERY:
            raise ProfileUnsupportedError()
        reasons = {
            PROFILE_OP_RESET: "reset_failed",
            PROFILE_OP_COMMIT: "commit_failed",
            PROFILE_OP_PAGE: "page_read_failed",
        }
        raise ProfileError(
            reasons.get(op, "profile_op_failed"),
            f"Scan profile op {op} failed (firmware answered "
            f"{COMMAND_UNKNOWN})",
        )
    if response[0] != COMMAND_SCAN_PROFILE:
        raise ProfileError(
            "unexpected_command",
            f"Unexpected response command id: {response[0]} "
            f"(expected {COMMAND_SCAN_PROFILE})",
        )
    return response


def parse_profile_header(response: bytes) -> dict:
    """Parse the 16-byte page header inside the 63-byte payload."""
    if len(response) < RAW_HID_EP_SIZE:
        raise ProfileError(
            "short_response", f"Short scan profile response: {len(response)} bytes"
        )
    if response[0] == COMMAND_UNKNOWN:
        raise ProfileUnsupportedError()
    if response[0] != COMMAND_SCAN_PROFILE:
        raise ProfileError(
            "unexpected_command",
            f"Unexpected response command id: {response[0]} "
            f"(expected {COMMAND_SCAN_PROFILE})",
        )
    payload = response[1:]
    version, op, page_index, page_count, data_bytes, snapshot_id, reset_id = (
        struct.unpack_from("<BBHHHII", payload, 0)
    )
    if version != PROFILE_VERSION:
        raise ProfileError(
            "unsupported_profile_version",
            f"Unsupported scan profile version: {version} "
            f"(expected {PROFILE_VERSION})",
        )
    if data_bytes > PROFILE_PAGE_DATA_SIZE:
        raise ProfileError(
            "page_data_too_large",
            f"Scan profile page claims {data_bytes} data bytes "
            f"(max {PROFILE_PAGE_DATA_SIZE})",
        )
    return {
        "version": version,
        "op": op,
        "page_index": page_index,
        "page_count": page_count,
        "data_bytes": data_bytes,
        "snapshot_id": snapshot_id,
        "reset_id": reset_id,
        "data": payload[PROFILE_HEADER_SIZE : PROFILE_HEADER_SIZE + data_bytes],
    }


def parse_profile_control(response: bytes, expected_op: int) -> dict:
    """Parse a query/reset/commit response (control data in the page data)."""
    header = parse_profile_header(response)
    if header["op"] != expected_op:
        raise ProfileError(
            "op_mismatch",
            f"Scan profile op mismatch: got {header['op']} "
            f"(expected {expected_op})",
        )
    if header["data_bytes"] < 20:
        raise ProfileError(
            "short_control_data",
            f"Scan profile control data too short: {header['data_bytes']} bytes",
        )
    features, clock_hz, state_flags, snapshot_bytes = struct.unpack_from(
        "<IIII", header["data"], 0
    )
    max_pages, task_count, record_size = struct.unpack_from(
        "<HBB", header["data"], 16
    )
    control = {
        "op": header["op"],
        "page_index": header["page_index"],
        "page_count": header["page_count"],
        "snapshot_id": header["snapshot_id"],
        "reset_id": header["reset_id"],
        "features": features,
        "clock_hz": clock_hz,
        "state_flags": state_flags,
        "snapshot_bytes": snapshot_bytes,
        "max_pages": max_pages,
        "task_count": task_count,
        "record_size": record_size,
    }
    if (
        snapshot_bytes != PROFILE_SNAPSHOT_BYTES
        or max_pages < PROFILE_PAGE_COUNT
        or task_count != PROFILE_TASK_COUNT
        or record_size != PROFILE_TASK_RECORD_SIZE
    ):
        raise ProfileError(
            "unsupported_profile_layout",
            "Unsupported scan profile layout: "
            f"snapshot_bytes={snapshot_bytes} max_pages={max_pages} "
            f"task_count={task_count} record_size={record_size} "
            f"(expected {PROFILE_SNAPSHOT_BYTES} bytes, "
            f"{PROFILE_PAGE_COUNT} pages, {PROFILE_TASK_COUNT} tasks, "
            f"{PROFILE_TASK_RECORD_SIZE}-byte records)",
        )
    return control


def profile_control(device, op: int, timeout_ms: int = 1000) -> dict:
    send_command(device, COMMAND_SCAN_PROFILE, bytes([op]))
    return parse_profile_control(
        _profile_read_response(device, timeout_ms, op), op
    )


class LiteUnsupportedError(ProfileError):
    """Firmware answered 255 to command 171: no Lite profile support."""

    def __init__(self):
        super().__init__(
            "lite_unsupported",
            "firmware does not support the Lite scan profile command "
            f"{COMMAND_SCAN_PROFILE_LITE} (answered {COMMAND_UNKNOWN})",
        )


def lite_build_mode_label(build_mode) -> str:
    return LITE_BUILD_MODE_LABELS.get(build_mode, f"unknown({build_mode})")


def lite_build_mode_description(build_mode, features=None) -> str:
    """I/F/L identification from build_mode, cross-checked by features."""
    description = LITE_BUILD_MODE_DESCRIPTIONS.get(
        build_mode, f"unknown build_mode {build_mode}"
    )
    if features is not None:
        sampled = []
        if features & LITE_FEATURE_IRQ:
            sampled.append("irq")
        if features & LITE_FEATURE_FG:
            sampled.append("fg")
        description += (
            f" [features: {'+'.join(sampled) if sampled else 'none'}]"
        )
    return description


def _lite_read_response(device, timeout_ms: int = 1000,
                        op: int = LITE_OP_QUERY) -> bytes:
    data = device.read(RAW_HID_EP_SIZE, timeout_ms)
    if not data:
        raise ProfileError(
            "timeout", "No response from device (timeout) for Lite profile"
        )
    if len(data) < RAW_HID_EP_SIZE:
        raise ProfileError(
            "short_response", f"Short Lite profile response: {len(data)} bytes"
        )
    response = bytes(data)
    if response[0] == COMMAND_UNKNOWN:
        # 255 to the initial query means no Lite support (old firmware
        # and D/Full builds alike).  After a successful query the same
        # answer means that operation failed (e.g. a page read whose
        # expected snapshot_id no longer matches), which excludes the
        # window instead of aborting as "unsupported".
        if op == LITE_OP_QUERY:
            raise LiteUnsupportedError()
        reasons = {
            LITE_OP_RESET: "reset_failed",
            LITE_OP_COMMIT: "commit_failed",
            LITE_OP_PAGE: "page_read_failed",
        }
        raise ProfileError(
            reasons.get(op, "lite_op_failed"),
            f"Lite profile op {op} failed (firmware answered "
            f"{COMMAND_UNKNOWN})",
        )
    if response[0] != COMMAND_SCAN_PROFILE_LITE:
        raise ProfileError(
            "unexpected_command",
            f"Unexpected response command id: {response[0]} "
            f"(expected {COMMAND_SCAN_PROFILE_LITE})",
        )
    return response


def parse_lite_header(response: bytes) -> dict:
    """Parse the 16-byte page header inside the 63-byte payload."""
    if len(response) < RAW_HID_EP_SIZE:
        raise ProfileError(
            "short_response", f"Short Lite profile response: {len(response)} bytes"
        )
    if response[0] == COMMAND_UNKNOWN:
        raise LiteUnsupportedError()
    if response[0] != COMMAND_SCAN_PROFILE_LITE:
        raise ProfileError(
            "unexpected_command",
            f"Unexpected response command id: {response[0]} "
            f"(expected {COMMAND_SCAN_PROFILE_LITE})",
        )
    payload = response[1:]
    version, op, page_index, page_count, data_bytes, snapshot_id, reset_id = (
        struct.unpack_from("<BBHHHII", payload, 0)
    )
    if version != LITE_VERSION:
        raise ProfileError(
            "unsupported_lite_version",
            f"Unsupported Lite profile version: {version} "
            f"(expected {LITE_VERSION})",
        )
    if data_bytes > LITE_PAGE_DATA_SIZE:
        raise ProfileError(
            "page_data_too_large",
            f"Lite profile page claims {data_bytes} data bytes "
            f"(max {LITE_PAGE_DATA_SIZE})",
        )
    return {
        "version": version,
        "op": op,
        "page_index": page_index,
        "page_count": page_count,
        "data_bytes": data_bytes,
        "snapshot_id": snapshot_id,
        "reset_id": reset_id,
        "data": payload[LITE_HEADER_SIZE : LITE_HEADER_SIZE + data_bytes],
    }


def parse_lite_control(response: bytes, expected_op: int) -> dict:
    """Parse a query/reset/commit response (control data in the page data)."""
    header = parse_lite_header(response)
    if header["op"] != expected_op:
        raise ProfileError(
            "op_mismatch",
            f"Lite profile op mismatch: got {header['op']} "
            f"(expected {expected_op})",
        )
    if header["data_bytes"] < 24:
        raise ProfileError(
            "short_control_data",
            f"Lite profile control data too short: {header['data_bytes']} bytes",
        )
    features, clock_hz, state_flags, snapshot_bytes = struct.unpack_from(
        "<IIII", header["data"], 0
    )
    (
        max_pages,
        task_count,
        record_size,
        build_mode,
        dma_stride,
        fg_stride,
        reserved,
    ) = struct.unpack_from("<HBBBBBB", header["data"], 16)
    control = {
        "op": header["op"],
        "page_index": header["page_index"],
        "page_count": header["page_count"],
        "snapshot_id": header["snapshot_id"],
        "reset_id": header["reset_id"],
        "features": features,
        "clock_hz": clock_hz,
        "state_flags": state_flags,
        "snapshot_bytes": snapshot_bytes,
        "max_pages": max_pages,
        "task_count": task_count,
        "record_size": record_size,
        "build_mode": build_mode,
        "dma_stride": dma_stride,
        "fg_stride": fg_stride,
        "reserved": reserved,
    }
    if (
        snapshot_bytes != LITE_SNAPSHOT_BYTES
        or max_pages < LITE_PAGE_COUNT
        or task_count != LITE_TASK_COUNT
        or record_size != LITE_TASK_RECORD_SIZE
        or build_mode not in LITE_BUILD_MODE_LABELS
        or dma_stride != LITE_DMA_STRIDE
        or fg_stride != LITE_FG_STRIDE
    ):
        raise ProfileError(
            "unsupported_lite_layout",
            "Unsupported Lite profile layout: "
            f"snapshot_bytes={snapshot_bytes} max_pages={max_pages} "
            f"task_count={task_count} record_size={record_size} "
            f"build_mode={build_mode} dma_stride={dma_stride} "
            f"fg_stride={fg_stride} "
            f"(expected {LITE_SNAPSHOT_BYTES} bytes, "
            f"{LITE_PAGE_COUNT} pages, {LITE_TASK_COUNT} tasks, "
            f"{LITE_TASK_RECORD_SIZE}-byte records, build_mode 1/2/3, "
            f"dma_stride {LITE_DMA_STRIDE}, fg_stride {LITE_FG_STRIDE})",
        )
    return control


def lite_control(device, op: int, timeout_ms: int = 1000) -> dict:
    send_command(device, COMMAND_SCAN_PROFILE_LITE, bytes([op]))
    return parse_lite_control(_lite_read_response(device, timeout_ms, op), op)


def parse_lite_snapshot(data: bytes) -> dict:
    """Parse the reassembled 364-byte Lite snapshot (all u32 LE)."""
    if len(data) < LITE_SNAPSHOT_BYTES:
        raise ProfileError(
            "short_snapshot",
            f"Lite profile snapshot too short: {len(data)} bytes "
            f"(expected {LITE_SNAPSHOT_BYTES})",
        )
    data = data[:LITE_SNAPSHOT_BYTES]

    def u32(offset):
        return struct.unpack_from("<I", data, offset)[0]

    snapshot = {
        "cycle": u32(0),
        # Alias so the profile CSV columns (elapsed_cycles, ...) and the
        # sample plumbing can be reused; this is the raw u32 cycle.
        "elapsed_cycles": u32(0),
        "generation": u32(4),
        "matrix_scan_count": u32(8),
        "overload_missed": u32(12),
        "divider": u32(16),
        "clock_hz": u32(20),
        "state_flags": u32(24),
        "reset_id": u32(28),
        "snapshot_id": u32(32),
        "adc_start_path": u32(36),
        "hw_fallback_count": u32(40),
        "analog_dma_error_count": u32(44),
        "read_width_cycles": u32(48),
        "diagnostic_mode": u32(52),
        "dma_sample_count": u32(56),
        "dma_sample_cycles_sum": u32(60),
        "dma_sample_max_since_reset": u32(64),
        "dma_step_sample_counts": [
            u32(68 + 4 * step) for step in range(LITE_DMA_STEP_COUNT)
        ],
        "dma_step_sample_cycles_sums": [
            u32(100 + 4 * step) for step in range(LITE_DMA_STEP_COUNT)
        ],
        "dma_anomaly_count": u32(132),
        "fast_sample_count": u32(136),
        "fast_duration_cycles_sum": u32(140),
        "fast_duration_max_since_reset": u32(144),
        "fast_pair_count": u32(148),
        "fast_period_cycles_sum": u32(152),
        "fast_period_max_since_reset": u32(156),
        "fast_gap_cycles_sum": u32(160),
        "fast_gap_max_since_reset": u32(164),
        "fast_period_gt_62p5_count": u32(168),
        # Filled from the commit control by fetch_lite_snapshot.
        "build_mode": None,
        "host_timestamp_mid": None,
        "tasks": [],
    }
    for task_id in range(LITE_TASK_COUNT):
        base = LITE_TASK_OFFSET + task_id * LITE_TASK_RECORD_SIZE

        def tu32(offset, base=base):
            return struct.unpack_from("<I", data, base + offset)[0]

        flags = tu32(20)
        snapshot["tasks"].append(
            {
                "task_id": task_id,
                "task_name": LITE_TASK_NAMES[task_id],
                "calls": tu32(0),
                "sample_count": tu32(4),
                "sample_cycles_sum": tu32(8),
                "sample_max_since_reset": tu32(12),
                "budget_breaks": tu32(16),
                "flags": flags,
                "measured": bool(flags & 1),
            }
        )
    return snapshot


def fetch_lite_snapshot(device, timeout_ms: int = 1000) -> dict:
    """Commit one Lite snapshot and read all of its pages.

    Every page must belong to the committed snapshot_id/reset_id; mixed,
    missing or short pages raise ProfileError with the exclude reason.
    The returned snapshot carries host_timestamp_mid (midpoint of the
    commit request/response) and fetch_round_trip_s for host-time rates.
    """
    fetch_start = time.monotonic()
    send_command(device, COMMAND_SCAN_PROFILE_LITE, bytes([LITE_OP_COMMIT]))
    commit_response = _lite_read_response(device, timeout_ms, LITE_OP_COMMIT)
    commit_receive = time.monotonic()
    control = parse_lite_control(commit_response, LITE_OP_COMMIT)
    snapshot_id = control["snapshot_id"]
    reset_id = control["reset_id"]

    pages = []
    for page_index in range(LITE_PAGE_COUNT):
        payload = struct.pack("<BHI", LITE_OP_PAGE, page_index, snapshot_id)
        send_command(device, COMMAND_SCAN_PROFILE_LITE, payload)
        header = parse_lite_header(
            _lite_read_response(device, timeout_ms, LITE_OP_PAGE)
        )
        if header["op"] != LITE_OP_PAGE:
            raise ProfileError(
                "op_mismatch",
                f"Lite profile page op mismatch: got {header['op']} "
                f"(expected {LITE_OP_PAGE})",
            )
        if header["snapshot_id"] != snapshot_id:
            raise ProfileError(
                "snapshot_id_mismatch",
                f"Lite profile page {page_index} belongs to snapshot "
                f"{header['snapshot_id']} (expected {snapshot_id}); "
                "pages from different snapshots must not be mixed",
            )
        if header["reset_id"] != reset_id:
            raise ProfileError(
                "reset_id_mismatch",
                f"Lite profile page {page_index} belongs to reset "
                f"{header['reset_id']} (expected {reset_id})",
            )
        if header["page_count"] != LITE_PAGE_COUNT:
            raise ProfileError(
                "page_count_mismatch",
                f"Lite profile page_count {header['page_count']} "
                f"(expected {LITE_PAGE_COUNT})",
            )
        if header["page_index"] != page_index:
            raise ProfileError(
                "page_missing",
                f"Lite profile page missing/out of order: requested "
                f"{page_index}, got {header['page_index']}",
            )
        expected_bytes = min(
            LITE_PAGE_DATA_SIZE,
            LITE_SNAPSHOT_BYTES - page_index * LITE_PAGE_DATA_SIZE,
        )
        if header["data_bytes"] != expected_bytes:
            raise ProfileError(
                "page_short",
                f"Lite profile page {page_index} has "
                f"{header['data_bytes']} data bytes "
                f"(expected {expected_bytes})",
            )
        pages.append(header["data"])

    snapshot = parse_lite_snapshot(b"".join(pages))
    if snapshot["snapshot_id"] != snapshot_id:
        raise ProfileError(
            "snapshot_id_mismatch",
            f"Lite snapshot body id {snapshot['snapshot_id']} does not "
            f"match committed snapshot {snapshot_id}",
        )
    if snapshot["reset_id"] != reset_id:
        raise ProfileError(
            "reset_id_mismatch",
            f"Lite snapshot body reset_id {snapshot['reset_id']} does "
            f"not match committed reset {reset_id}",
        )
    if control["clock_hz"] and snapshot["clock_hz"] != control["clock_hz"]:
        raise ProfileError(
            "clock_hz_mismatch",
            f"Lite snapshot clock_hz {snapshot['clock_hz']} does not "
            f"match commit clock_hz {control['clock_hz']}",
        )
    snapshot["build_mode"] = control["build_mode"]
    snapshot["host_timestamp_mid"] = (fetch_start + commit_receive) / 2.0
    snapshot["fetch_round_trip_s"] = time.monotonic() - fetch_start
    snapshot["control"] = control
    return snapshot


def lite_snapshot_intrinsic_issue(snapshot: dict) -> str | None:
    """Reason a Lite snapshot cannot serve as a baseline, or None.

    Sticky error flags do not make a baseline unusable by themselves;
    window validation localizes them by counter/flag transitions.  A
    missing snapshot/clock validity flag or a zero clock means the
    values themselves cannot be trusted.  The u32 cycle may legitimately
    be near zero right after a reset, so it is not checked here.
    """
    flags = snapshot["state_flags"]
    # READ_FAILED describes this capture, so neither endpoint of a
    # delta (including the initial baseline) may carry it.
    if flags & LITE_STATE_READ_FAILED:
        return "read_failed"
    if not flags & LITE_STATE_SNAPSHOT_VALID:
        return "snapshot_invalid"
    if not flags & LITE_STATE_CLOCK_VALID:
        return "clock_invalid"
    if snapshot["clock_hz"] <= 0:
        return "clock_hz_zero"
    return None


class MuxUnsupportedError(ProfileError):
    """Firmware answered 255 to command 172: no mux DMA support."""

    def __init__(self):
        super().__init__(
            "mux_dma_unsupported",
            "firmware does not support the mux DMA command "
            f"{COMMAND_GET_MUX_DMA} (answered {COMMAND_UNKNOWN})",
        )


def mux_mode_label(mode) -> str:
    return MUX_MODE_LABELS.get(mode, f"unknown({mode})")


def mux_mode_description(mode, features=None) -> str:
    """C0/C1 identification from mode, cross-checked by features."""
    description = MUX_MODE_DESCRIPTIONS.get(mode, f"unknown mode {mode}")
    if features is not None:
        kinds = []
        if features & MUX_FEATURE_AUDIT:
            kinds.append("audit")
        if features & MUX_FEATURE_MUX_DMA:
            kinds.append("mux_dma")
        description += (
            f" [features: {'+'.join(kinds) if kinds else 'none'}]"
        )
    return description


def _mux_read_response(device, timeout_ms: int = 1000,
                       op: int = MUX_OP_QUERY) -> bytes:
    data = device.read(RAW_HID_EP_SIZE, timeout_ms)
    return _mux_parse_response(data, op)


def _mux_parse_response(data, op: int = MUX_OP_QUERY) -> bytes:
    if not data:
        raise ProfileError(
            "timeout", "No response from device (timeout) for mux DMA"
        )
    if len(data) < RAW_HID_EP_SIZE:
        raise ProfileError(
            "short_response", f"Short mux DMA response: {len(data)} bytes"
        )
    response = bytes(data)
    if response[0] == COMMAND_UNKNOWN:
        # 255 to the initial query means no mux DMA support.  After a
        # successful query the same answer means that operation failed
        # (e.g. a page read whose expected snapshot_id no longer
        # matches), which excludes the window instead of aborting as
        # "unsupported".
        if op == MUX_OP_QUERY:
            raise MuxUnsupportedError()
        if op == MUX_OP_FAULT_EXT_INFO:
            raise ProfileError(
                "mux_fault_ext_unsupported",
                "firmware does not support the mux DMA fault extension "
                f"record (command {COMMAND_GET_MUX_DMA} op "
                f"{MUX_OP_FAULT_EXT_INFO} answered {COMMAND_UNKNOWN}); "
                "the v1 fault record was kept.",
            )
        if op == MUX_OP_PHASE_EXT_SNAPSHOT:
            # Judgement deferred: 255 here is either old firmware
            # without ops 10/11 or a snapshot invalidated by a
            # diagnostic RESET after op 8.  fetch_mux_phase_ext()
            # resolves it with one read-only QUERY.
            return response
        if op == MUX_OP_PHASE_RETRY_SNAPSHOT:
            # Deferred likewise: fetch_mux_phase_retry() only sends
            # op 12 after QUERY advertised the retry feature, so a
            # 255 there is a supported-firmware failure (RESET /
            # unavailable snapshot), never old firmware.
            return response
        if op == MUX_OP_PHASE_B13_SNAPSHOT:
            # Deferred likewise for op 14 (fetch_mux_phase_b13).
            return response
        if op == MUX_OP_PHASE_DIAG1_SNAPSHOT:
            # Deferred likewise for op 16 (fetch_mux_phase_diag1);
            # op 16 is only sent after QUERY advertised Diag1.
            return response
        if op == MUX_OP_PHASE_SNAPSHOT:
            raise ProfileError(
                "mux_phase_unsupported",
                "firmware does not support the mux DMA phase aggregate "
                f"(command {COMMAND_GET_MUX_DMA} op "
                f"{MUX_OP_PHASE_SNAPSHOT} answered {COMMAND_UNKNOWN}); "
                "flash a Phase 3-C1.2 unit B build. No phase counters "
                "were treated as zero.",
            )
        if op == MUX_OP_FAULT_INFO:
            raise ProfileError(
                "mux_fault_unsupported",
                "firmware does not support the mux DMA fault record "
                f"(command {COMMAND_GET_MUX_DMA} op {MUX_OP_FAULT_INFO} "
                f"answered {COMMAND_UNKNOWN}); flash a Phase 3-C1.1 "
                "build. No fault values were treated as zero.",
            )
        reasons = {
            MUX_OP_RESET: "reset_failed",
            MUX_OP_COMMIT: "commit_failed",
            MUX_OP_PAGE: "page_read_failed",
            MUX_OP_FAULT_PAGE: "fault_page_read_failed",
            MUX_OP_FAULT_EXT_PAGE: "fault_ext_page_read_failed",
            MUX_OP_PHASE_PAGE: "phase_page_read_failed",
            MUX_OP_PHASE_EXT_PAGE: "phase_ext_page_read_failed",
            MUX_OP_PHASE_RETRY_PAGE: "phase_retry_page_read_failed",
            MUX_OP_PHASE_B13_PAGE: "phase_b13_page_read_failed",
            MUX_OP_PHASE_DIAG1_PAGE: "phase_diag1_page_read_failed",
        }
        raise ProfileError(
            reasons.get(op, "mux_op_failed"),
            f"Mux DMA op {op} failed (firmware answered "
            f"{COMMAND_UNKNOWN})",
        )
    if response[0] != COMMAND_GET_MUX_DMA:
        raise ProfileError(
            "unexpected_command",
            f"Unexpected response command id: {response[0]} "
            f"(expected {COMMAND_GET_MUX_DMA})",
        )
    return response


def parse_mux_header(response: bytes) -> dict:
    """Parse the 16-byte page header inside the 63-byte payload."""
    if len(response) < RAW_HID_EP_SIZE:
        raise ProfileError(
            "short_response", f"Short mux DMA response: {len(response)} bytes"
        )
    if response[0] == COMMAND_UNKNOWN:
        raise MuxUnsupportedError()
    if response[0] != COMMAND_GET_MUX_DMA:
        raise ProfileError(
            "unexpected_command",
            f"Unexpected response command id: {response[0]} "
            f"(expected {COMMAND_GET_MUX_DMA})",
        )
    payload = response[1:]
    version, op, page_index, page_count, data_bytes, snapshot_id, reset_id = (
        struct.unpack_from("<BBHHHII", payload, 0)
    )
    if version != MUX_VERSION:
        raise ProfileError(
            "unsupported_mux_version",
            f"Unsupported mux DMA version: {version} "
            f"(expected {MUX_VERSION})",
        )
    if data_bytes > MUX_PAGE_DATA_SIZE:
        raise ProfileError(
            "page_data_too_large",
            f"Mux DMA page claims {data_bytes} data bytes "
            f"(max {MUX_PAGE_DATA_SIZE})",
        )
    return {
        "version": version,
        "op": op,
        "page_index": page_index,
        "page_count": page_count,
        "data_bytes": data_bytes,
        "snapshot_id": snapshot_id,
        "reset_id": reset_id,
        "data": payload[MUX_HEADER_SIZE : MUX_HEADER_SIZE + data_bytes],
    }


def parse_mux_control(response: bytes, expected_op: int) -> dict:
    """Parse a query/reset/commit response (24-byte control data).

    Layout, mode, feature/mode consistency and the frozen snapshot
    geometry (192 bytes, 5 pages) are validated strictly; anything else
    is a different protocol than the one frozen for Phase 3-C.
    """
    header = parse_mux_header(response)
    if header["op"] != expected_op:
        raise ProfileError(
            "op_mismatch",
            f"Mux DMA op mismatch: got {header['op']} "
            f"(expected {expected_op})",
        )
    if header["data_bytes"] != MUX_CONTROL_BYTES:
        raise ProfileError(
            "unsupported_mux_layout",
            f"Mux DMA control data is {header['data_bytes']} bytes "
            f"(expected {MUX_CONTROL_BYTES})",
        )
    features, clock_hz, state_flags, snapshot_bytes = struct.unpack_from(
        "<IIII", header["data"], 0
    )
    max_pages, mode, reserved = struct.unpack_from(
        "<HBB", header["data"], 16
    )
    period_n = struct.unpack_from("<I", header["data"], 20)[0]
    control = {
        "op": header["op"],
        "page_index": header["page_index"],
        "page_count": header["page_count"],
        "snapshot_id": header["snapshot_id"],
        "reset_id": header["reset_id"],
        "features": features,
        "clock_hz": clock_hz,
        "state_flags": state_flags,
        "snapshot_bytes": snapshot_bytes,
        "max_pages": max_pages,
        "mode": mode,
        "reserved": reserved,
        "period_n": period_n,
    }
    if mode not in MUX_MODE_LABELS:
        raise ProfileError(
            "unsupported_mux_mode",
            f"Unsupported mux DMA mode: {mode} (expected 0=C0 or 1=C1)",
        )
    # The mode must be backed by its feature bit: C0 needs audit, C1
    # needs mux_dma.  Both bits may be set; neither may contradict.
    mode_feature = (
        MUX_FEATURE_AUDIT if mode == 0 else MUX_FEATURE_MUX_DMA
    )
    required_features = (
        MUX_FEATURE_SUPPORTED | MUX_FEATURE_SNAPSHOT | mode_feature
    )
    if (
        snapshot_bytes != MUX_SNAPSHOT_BYTES
        or max_pages != MUX_PAGE_COUNT
        or features & required_features != required_features
    ):
        raise ProfileError(
            "unsupported_mux_layout",
            "Unsupported mux DMA layout: "
            f"features=0x{features:08X} mode={mode} "
            f"snapshot_bytes={snapshot_bytes} max_pages={max_pages} "
            f"(expected features including 0x{required_features:08X}, "
            f"{MUX_SNAPSHOT_BYTES} bytes, {MUX_PAGE_COUNT} pages)",
        )
    return control


def mux_control(device, op: int, timeout_ms: int = 1000) -> dict:
    send_command(device, COMMAND_GET_MUX_DMA, bytes([op]))
    return parse_mux_control(_mux_read_response(device, timeout_ms, op), op)


# --- Phase-fetch HID boundary (B1.2 Fix1 P2) --------------------------------
# Only the phase fetch (ops 8-13 and its read-only QUERY) converts
# HID read/write OSError and short writes into reasoned
# ProfileErrors.  A short write is detected at the write return
# value; unrelated RuntimeErrors are never blanket-caught
# (ProfileError itself derives from RuntimeError).

def _phase_stage(op, page, direction) -> str:
    stage = f"op{op}"
    if page is not None:
        stage += f"_page_{page}"
    return f"{stage}_{direction}"


def _hid_profile_error(reason, op, page, direction, expected_bytes,
                       actual_bytes, exc, snapshot_id, reset_id):
    stage = _phase_stage(op, page, direction)
    if exc is not None:
        detail = str(exc) or exc.__class__.__name__
    else:
        detail = (f"short write: {actual_bytes} bytes "
                  f"(expected {expected_bytes})")
    error = ProfileError(
        reason,
        f"Mux DMA phase {stage} failed ({reason}): {detail} "
        f"(expected {expected_bytes} bytes, "
        f"actual {actual_bytes} bytes, "
        f"snapshot_id={snapshot_id}, reset_id={reset_id})",
    )
    error.stage = stage
    error.op = op
    error.page = page
    error.direction = direction
    error.expected_bytes = expected_bytes
    error.actual_bytes = actual_bytes
    error.snapshot_id = snapshot_id
    error.reset_id = reset_id
    error.exception_reason = detail
    error.failure = {
        "stage": stage,
        "reason": reason,
        "error": str(error),
        "op": op,
        "page": page,
        "direction": direction,
        "expected_bytes": expected_bytes,
        "actual_bytes": actual_bytes,
        "exception_reason": detail,
        "snapshot_id": snapshot_id,
        "reset_id": reset_id,
    }
    return error


def _phase_send(device, op, payload=b"", page=None, snapshot_id=None,
                reset_id=None):
    report = (bytes([COMMAND_GET_MUX_DMA]) + payload).ljust(
        RAW_HID_EP_SIZE, b"\x00")
    if len(report) != RAW_HID_EP_SIZE:
        raise ValueError(
            f"Report length {len(report)} != {RAW_HID_EP_SIZE}")
    try:
        written = device.write(bytes([0]) + report)
    except OSError as exc:
        raise _hid_profile_error(
            "hid_write_failed", op, page, "write",
            1 + RAW_HID_EP_SIZE, None, exc, snapshot_id,
            reset_id) from exc
    if written != 1 + RAW_HID_EP_SIZE:
        raise _hid_profile_error(
            "hid_short_write", op, page, "write",
            1 + RAW_HID_EP_SIZE, written, None, snapshot_id, reset_id)


def _phase_read(device, op, timeout_ms=1000, page=None,
                snapshot_id=None, reset_id=None) -> bytes:
    try:
        data = device.read(RAW_HID_EP_SIZE, timeout_ms)
    except OSError as exc:
        raise _hid_profile_error(
            "hid_read_failed", op, page, "read", RAW_HID_EP_SIZE,
            None, exc, snapshot_id, reset_id) from exc
    return _mux_parse_response(data, op)


def _phase_control(device, op, timeout_ms=1000, snapshot_id=None,
                   reset_id=None) -> dict:
    _phase_send(device, op, bytes([op]), snapshot_id=snapshot_id,
                reset_id=reset_id)
    return parse_mux_control(
        _phase_read(device, op, timeout_ms, snapshot_id=snapshot_id,
                    reset_id=reset_id),
        op)


def _attach_failure(exc, stage=None) -> dict:
    """Ensure exc carries a JSON-ready failure dict."""
    failure = getattr(exc, "failure", None)
    if not isinstance(failure, dict):
        failure = {
            "stage": getattr(exc, "stage", None) or stage,
            "reason": exc.reason,
            "error": str(exc),
            "op": getattr(exc, "op", None),
            "page": getattr(exc, "page", None),
            "direction": getattr(exc, "direction", None),
            "expected_bytes": getattr(exc, "expected_bytes", None),
            "actual_bytes": getattr(exc, "actual_bytes", None),
            "exception_reason": getattr(
                exc, "exception_reason", None),
            "snapshot_id": getattr(exc, "snapshot_id", None),
            "reset_id": getattr(exc, "reset_id", None),
        }
        if getattr(exc, "original_reason", None):
            failure["original_reason"] = exc.original_reason
        exc.failure = failure
    elif stage and not failure.get("stage"):
        failure["stage"] = stage
    if not getattr(exc, "stage", None):
        exc.stage = failure.get("stage")
    return failure


def _is_hid_failure(exc) -> bool:
    failure = getattr(exc, "failure", None) or {}
    return (exc.reason.startswith("hid_")
            or str(failure.get("original_reason", "")).startswith(
                "hid_")
            or str(getattr(exc, "original_reason", "") or "")
            .startswith("hid_"))


def _wrap_query_failure(reason, message, exc, phase_info):
    """Wrap a QUERY failure, keeping the original comm error."""
    original = _attach_failure(exc, "op0_query")
    error = ProfileError(reason, message)
    error.stage = "op0_query"
    error.op = MUX_OP_QUERY
    error.page = original.get("page")
    error.direction = original.get("direction")
    error.expected_bytes = original.get("expected_bytes")
    error.actual_bytes = original.get("actual_bytes")
    error.snapshot_id = phase_info["snapshot_id"]
    error.reset_id = phase_info["reset_id"]
    error.exception_reason = original.get("exception_reason")
    error.original_reason = exc.reason
    error.failure = {
        "stage": "op0_query",
        "reason": reason,
        "error": str(error),
        "op": MUX_OP_QUERY,
        "page": original.get("page"),
        "direction": original.get("direction"),
        "expected_bytes": original.get("expected_bytes"),
        "actual_bytes": original.get("actual_bytes"),
        "exception_reason": original.get("exception_reason"),
        "snapshot_id": phase_info["snapshot_id"],
        "reset_id": phase_info["reset_id"],
        "original_reason": exc.reason,
        "original_error": str(exc),
    }
    return error


def parse_mux_snapshot(data: bytes) -> dict:
    """Parse the reassembled 192-byte mux DMA snapshot (48 u32LE)."""
    if len(data) < MUX_SNAPSHOT_BYTES:
        raise ProfileError(
            "short_snapshot",
            f"Mux DMA snapshot too short: {len(data)} bytes "
            f"(expected {MUX_SNAPSHOT_BYTES})",
        )
    values = struct.unpack_from(
        "<" + "I" * len(MUX_SNAPSHOT_FIELDS), data, 0
    )
    snapshot = dict(zip(MUX_SNAPSHOT_FIELDS, values))
    if snapshot["version"] != MUX_VERSION:
        raise ProfileError(
            "unsupported_mux_version",
            f"Unsupported mux DMA snapshot version: "
            f"{snapshot['version']} (expected {MUX_VERSION})",
        )
    if snapshot["mode"] not in MUX_MODE_LABELS:
        raise ProfileError(
            "unsupported_mux_mode",
            f"Unsupported mux DMA snapshot mode: {snapshot['mode']} "
            "(expected 0=C0 or 1=C1)",
        )
    # Aliases so the common/profile CSV columns can be reused; these
    # are the raw values, not derived estimates.
    snapshot["elapsed_cycles"] = snapshot["device_cycle_count"]
    snapshot["generation"] = snapshot["full_scan_generation"]
    snapshot["overload_missed"] = snapshot["missed_generation_count"]
    snapshot["host_timestamp_mid"] = None
    snapshot["fetch_round_trip_s"] = 0.0
    snapshot["control"] = None
    return snapshot


def fetch_mux_snapshot(device, timeout_ms: int = 1000) -> dict:
    """Commit one mux DMA snapshot and read all of its pages.

    Every page must belong to the committed snapshot_id/reset_id;
    mixed, missing, short or stale pages raise ProfileError with the
    exclude reason.  The returned snapshot carries host_timestamp_mid
    (midpoint of the commit request/response) and fetch_round_trip_s
    for host-time rates.
    """
    fetch_start = time.monotonic()
    send_command(device, COMMAND_GET_MUX_DMA, bytes([MUX_OP_COMMIT]))
    commit_response = _mux_read_response(device, timeout_ms, MUX_OP_COMMIT)
    commit_receive = time.monotonic()
    control = parse_mux_control(commit_response, MUX_OP_COMMIT)
    snapshot_id = control["snapshot_id"]
    reset_id = control["reset_id"]

    pages = []
    for page_index in range(MUX_PAGE_COUNT):
        payload = struct.pack("<BHI", MUX_OP_PAGE, page_index, snapshot_id)
        send_command(device, COMMAND_GET_MUX_DMA, payload)
        header = parse_mux_header(
            _mux_read_response(device, timeout_ms, MUX_OP_PAGE)
        )
        if header["op"] != MUX_OP_PAGE:
            raise ProfileError(
                "op_mismatch",
                f"Mux DMA page op mismatch: got {header['op']} "
                f"(expected {MUX_OP_PAGE})",
            )
        if header["snapshot_id"] != snapshot_id:
            raise ProfileError(
                "snapshot_id_mismatch",
                f"Mux DMA page {page_index} belongs to snapshot "
                f"{header['snapshot_id']} (expected {snapshot_id}); "
                "pages from different snapshots must not be mixed",
            )
        if header["reset_id"] != reset_id:
            raise ProfileError(
                "reset_id_mismatch",
                f"Mux DMA page {page_index} belongs to reset "
                f"{header['reset_id']} (expected {reset_id})",
            )
        if header["page_count"] != MUX_PAGE_COUNT:
            raise ProfileError(
                "page_count_mismatch",
                f"Mux DMA page_count {header['page_count']} "
                f"(expected {MUX_PAGE_COUNT})",
            )
        if header["page_index"] != page_index:
            raise ProfileError(
                "page_missing",
                f"Mux DMA page missing/out of order: requested "
                f"{page_index}, got {header['page_index']}",
            )
        expected_bytes = min(
            MUX_PAGE_DATA_SIZE,
            MUX_SNAPSHOT_BYTES - page_index * MUX_PAGE_DATA_SIZE,
        )
        if header["data_bytes"] != expected_bytes:
            raise ProfileError(
                "page_short",
                f"Mux DMA page {page_index} has "
                f"{header['data_bytes']} data bytes "
                f"(expected {expected_bytes})",
            )
        pages.append(header["data"])

    snapshot = parse_mux_snapshot(b"".join(pages))
    if snapshot["snapshot_id"] != snapshot_id:
        raise ProfileError(
            "snapshot_id_mismatch",
            f"Mux DMA snapshot body id {snapshot['snapshot_id']} does "
            f"not match committed snapshot {snapshot_id}",
        )
    if snapshot["reset_id"] != reset_id:
        raise ProfileError(
            "reset_id_mismatch",
            f"Mux DMA snapshot body reset_id {snapshot['reset_id']} "
            f"does not match committed reset {reset_id}",
        )
    if snapshot["mode"] != control["mode"]:
        raise ProfileError(
            "mode_mismatch",
            f"Mux DMA snapshot mode {snapshot['mode']} does not match "
            f"commit mode {control['mode']}",
        )
    if snapshot["clock_hz"] != control["clock_hz"]:
        raise ProfileError(
            "clock_hz_mismatch",
            f"Mux DMA snapshot clock_hz {snapshot['clock_hz']} does "
            f"not match commit clock_hz {control['clock_hz']}",
        )
    snapshot["host_timestamp_mid"] = (fetch_start + commit_receive) / 2.0
    snapshot["fetch_round_trip_s"] = time.monotonic() - fetch_start
    snapshot["control"] = control
    return snapshot


def _mux_fault_unit(field: str) -> str:
    if field.endswith("_ms"):
        return "ms"
    if field.endswith("_hz"):
        return "Hz"
    if field.endswith("_us"):
        return "us"
    if field.endswith("_cycle") or field.endswith("_cycles"):
        return "cycles"
    if field in ("byte_length",):
        return "bytes"
    return "count"


def parse_mux_fault_info(response: bytes) -> dict:
    """Parse a FAULT_INFO response (no COMMIT involved)."""
    header = parse_mux_header(response)
    if header["op"] != MUX_OP_FAULT_INFO:
        raise ProfileError(
            "op_mismatch",
            f"Mux DMA op mismatch: got {header['op']} "
            f"(expected {MUX_OP_FAULT_INFO})",
        )
    if header["data_bytes"] != MUX_FAULT_INFO_BYTES:
        raise ProfileError(
            "unsupported_fault_layout",
            f"Mux DMA fault info data is {header['data_bytes']} bytes "
            f"(expected {MUX_FAULT_INFO_BYTES})",
        )
    (state, version, byte_length, record_id, page_count,
     secondary_count, current_reset_id, current_path, fault_reason,
     detail_reason) = struct.unpack_from("<IIIIIIIIII", header["data"], 0)
    if version != MUX_FAULT_RECORD_VERSION:
        raise ProfileError(
            "unsupported_fault_version",
            f"Unsupported mux DMA fault record version: {version} "
            f"(expected {MUX_FAULT_RECORD_VERSION})",
        )
    if state not in MUX_FAULT_STATE_NAMES:
        raise ProfileError(
            "corrupt_fault_info",
            f"Mux DMA fault record state {state} is not EMPTY/WRITING/VALID",
        )
    if byte_length != MUX_FAULT_RECORD_BYTES or \
            page_count != MUX_FAULT_PAGE_COUNT:
        raise ProfileError(
            "unsupported_fault_layout",
            f"Unsupported mux DMA fault record layout: "
            f"byte_length={byte_length} page_count={page_count} "
            f"(expected {MUX_FAULT_RECORD_BYTES} bytes, "
            f"{MUX_FAULT_PAGE_COUNT} pages)",
        )
    expected_header_pages = (
        MUX_FAULT_PAGE_COUNT if state == MUX_FAULT_STATE_VALID else 0
    )
    if header["page_index"] != 0 or \
            header["page_count"] != expected_header_pages or \
            header["snapshot_id"] != record_id or \
            header["reset_id"] != current_reset_id:
        raise ProfileError(
            "corrupt_fault_info",
            "Mux DMA fault info header disagrees with its body: "
            f"page={header['page_index']}/{header['page_count']} "
            f"record_id={header['snapshot_id']} vs {record_id} "
            f"reset_id={header['reset_id']} vs {current_reset_id}",
        )
    if state == MUX_FAULT_STATE_EMPTY and record_id != 0:
        raise ProfileError(
            "corrupt_fault_info",
            f"EMPTY fault record claims record_id {record_id}",
        )
    if state == MUX_FAULT_STATE_VALID and record_id == 0:
        raise ProfileError(
            "corrupt_fault_info",
            "VALID fault record claims record_id 0",
        )
    return {
        "state": state,
        "state_name": MUX_FAULT_STATE_NAMES[state],
        "version": version,
        "byte_length": byte_length,
        "record_id": record_id,
        "page_count": page_count,
        "secondary_fault_count": secondary_count,
        "current_reset_id": current_reset_id,
        "current_adc_start_path": current_path,
        "fault_reason": fault_reason,
        "detail_reason": detail_reason,
    }


def parse_mux_fault_record(data: bytes, expected_record_id: int) -> dict:
    """Parse the reassembled 384-byte fault record (96 u32LE fields).

    Fields whose valid-mask bit is clear were not observed and become
    None (JSON null), never a measured zero.
    """
    if len(data) != MUX_FAULT_RECORD_BYTES:
        raise ProfileError(
            "corrupt_fault_record",
            f"Mux DMA fault record is {len(data)} bytes "
            f"(expected {MUX_FAULT_RECORD_BYTES})",
        )
    values = struct.unpack_from(
        "<" + "I" * len(MUX_FAULT_FIELDS), data, 0
    )
    raw = dict(zip(MUX_FAULT_FIELDS, values))
    if raw["version"] != MUX_FAULT_RECORD_VERSION:
        raise ProfileError(
            "unsupported_fault_version",
            f"Unsupported mux DMA fault record version: {raw['version']} "
            f"(expected {MUX_FAULT_RECORD_VERSION})",
        )
    if raw["byte_length"] != MUX_FAULT_RECORD_BYTES:
        raise ProfileError(
            "corrupt_fault_record",
            f"Mux DMA fault record byte_length is {raw['byte_length']} "
            f"(expected {MUX_FAULT_RECORD_BYTES})",
        )
    if raw["record_id"] != expected_record_id:
        raise ProfileError(
            "fault_record_id_mismatch",
            f"Mux DMA fault record body id {raw['record_id']} does not "
            f"match FAULT_INFO record_id {expected_record_id}",
        )
    masks = (raw["valid_mask_0"], raw["valid_mask_1"], raw["valid_mask_2"])
    fields = {}
    for index, name in enumerate(MUX_FAULT_FIELDS):
        observed = (masks[index // 32] >> (index % 32)) & 1
        fields[name] = raw[name] if observed else None
    for name in ("version", "byte_length", "record_id",
                 "valid_mask_0", "valid_mask_1", "valid_mask_2"):
        if fields[name] is None:
            raise ProfileError(
                "corrupt_fault_record",
                f"Mux DMA fault record identity field {name} is not "
                "marked valid",
            )
    for name, names in (
        ("fault_reason", MUX_FAULT_REASON_NAMES),
        ("detail_reason", MUX_FAULT_DETAIL_NAMES),
        ("source", MUX_FAULT_SOURCE_NAMES),
        ("stage", MUX_FAULT_STAGE_NAMES),
    ):
        if fields[name] is not None and fields[name] not in names:
            raise ProfileError(
                "corrupt_fault_record",
                f"Mux DMA fault record {name}={fields[name]} is unknown",
            )
    return fields


def parse_mux_fault_ext_info(response: bytes) -> dict:
    """Parse a FAULT_EXT_INFO response (op 6)."""
    header = parse_mux_header(response)
    if header["op"] != MUX_OP_FAULT_EXT_INFO:
        raise ProfileError(
            "op_mismatch",
            f"Mux DMA op mismatch: got {header['op']} "
            f"(expected {MUX_OP_FAULT_EXT_INFO})",
        )
    if header["data_bytes"] != MUX_FAULT_EXT_INFO_BYTES:
        raise ProfileError(
            "unsupported_fault_ext_layout",
            f"Mux DMA fault extension info data is "
            f"{header['data_bytes']} bytes "
            f"(expected {MUX_FAULT_EXT_INFO_BYTES})",
        )
    (state, version, byte_length, record_id, page_count,
     secondary_count, current_reset_id, match_detect_cycle,
     match_start_serial, match_isr_entry_cycle) = struct.unpack_from(
        "<IIIIIIIIII", header["data"], 0)
    if version != MUX_FAULT_EXT_VERSION:
        raise ProfileError(
            "unsupported_fault_ext_version",
            f"Unsupported mux DMA fault extension version: {version} "
            f"(expected {MUX_FAULT_EXT_VERSION})",
        )
    if state not in MUX_FAULT_STATE_NAMES:
        raise ProfileError(
            "corrupt_fault_ext_info",
            f"Mux DMA fault extension state {state} is not "
            "EMPTY/WRITING/VALID",
        )
    if byte_length != MUX_FAULT_EXT_BYTES or \
            page_count != MUX_FAULT_EXT_PAGE_COUNT:
        raise ProfileError(
            "unsupported_fault_ext_layout",
            f"Unsupported mux DMA fault extension layout: "
            f"byte_length={byte_length} page_count={page_count} "
            f"(expected {MUX_FAULT_EXT_BYTES} bytes, "
            f"{MUX_FAULT_EXT_PAGE_COUNT} pages)",
        )
    expected_header_pages = (
        MUX_FAULT_EXT_PAGE_COUNT if state == MUX_FAULT_STATE_VALID else 0
    )
    if header["page_index"] != 0 or \
            header["page_count"] != expected_header_pages or \
            header["snapshot_id"] != record_id or \
            header["reset_id"] != current_reset_id:
        raise ProfileError(
            "corrupt_fault_ext_info",
            "Mux DMA fault extension info header disagrees with its "
            f"body: page={header['page_index']}/{header['page_count']} "
            f"record_id={header['snapshot_id']} vs {record_id} "
            f"reset_id={header['reset_id']} vs {current_reset_id}",
        )
    return {
        "state": state,
        "state_name": MUX_FAULT_STATE_NAMES[state],
        "version": version,
        "byte_length": byte_length,
        "record_id": record_id,
        "page_count": page_count,
        "secondary_fault_count": secondary_count,
        "current_reset_id": current_reset_id,
        "match_detect_cycle": match_detect_cycle,
        "match_start_serial": match_start_serial,
        "match_isr_entry_cycle": match_isr_entry_cycle,
    }


def parse_mux_fault_ext_record(data: bytes, expected_record_id: int,
                               v1_record: dict) -> dict:
    """Parse the reassembled extension record and prove same-fault
    identity against the v1 record (record_id alone is not identity:
    detect cycle, start_serial and uptime must also agree, and the
    entry cycle whenever both sides observed it)."""
    if len(data) != MUX_FAULT_EXT_BYTES:
        raise ProfileError(
            "corrupt_fault_ext_record",
            f"Mux DMA fault extension record is {len(data)} bytes "
            f"(expected {MUX_FAULT_EXT_BYTES})",
        )
    values = struct.unpack_from(
        "<" + "I" * len(MUX_FAULT_EXT_FIELDS), data, 0
    )
    raw = dict(zip(MUX_FAULT_EXT_FIELDS, values))
    if raw["version"] != MUX_FAULT_EXT_VERSION:
        raise ProfileError(
            "unsupported_fault_ext_version",
            f"Unsupported mux DMA fault extension version: "
            f"{raw['version']} (expected {MUX_FAULT_EXT_VERSION})",
        )
    if raw["byte_length"] != MUX_FAULT_EXT_BYTES:
        raise ProfileError(
            "corrupt_fault_ext_record",
            f"Mux DMA fault extension byte_length is "
            f"{raw['byte_length']} (expected {MUX_FAULT_EXT_BYTES})",
        )
    if raw["record_id"] != expected_record_id:
        raise ProfileError(
            "fault_ext_record_id_mismatch",
            f"Mux DMA fault extension body id {raw['record_id']} does "
            f"not match FAULT_EXT_INFO record_id {expected_record_id}",
        )
    masks = (raw["valid_mask_0"], raw["valid_mask_1"],
             raw["valid_mask_2"])
    fields = {}
    for index, name in enumerate(MUX_FAULT_EXT_FIELDS):
        observed = (masks[index // 32] >> (index % 32)) & 1
        fields[name] = raw[name] if observed else None
    for name in ("version", "byte_length", "record_id",
                 "valid_mask_0", "valid_mask_1", "valid_mask_2",
                 "match_detect_cycle", "match_start_serial",
                 "match_uptime_ms"):
        if fields[name] is None:
            raise ProfileError(
                "corrupt_fault_ext_record",
                f"Mux DMA fault extension identity field {name} is "
                "not marked valid",
            )
    mismatches = []
    if fields["match_detect_cycle"] != v1_record.get("detect_cycle"):
        mismatches.append(
            f"detect_cycle ext={fields['match_detect_cycle']} "
            f"v1={v1_record.get('detect_cycle')}")
    if fields["match_start_serial"] != v1_record.get("start_serial"):
        mismatches.append(
            f"start_serial ext={fields['match_start_serial']} "
            f"v1={v1_record.get('start_serial')}")
    if fields["match_uptime_ms"] != v1_record.get("uptime_ms"):
        mismatches.append(
            f"uptime_ms ext={fields['match_uptime_ms']} "
            f"v1={v1_record.get('uptime_ms')}")
    if fields["match_isr_entry_cycle"] is not None and \
            v1_record.get("isr_entry_cycle") is not None and \
            fields["match_isr_entry_cycle"] != \
            v1_record["isr_entry_cycle"]:
        mismatches.append(
            f"isr_entry_cycle ext={fields['match_isr_entry_cycle']} "
            f"v1={v1_record['isr_entry_cycle']}")
    if mismatches:
        raise ProfileError(
            "fault_ext_mismatch",
            "Mux DMA fault extension belongs to a different fault "
            "than the v1 record: " + "; ".join(mismatches),
        )
    for name, names in (
        ("old_fault_reason", MUX_FAULT_REASON_NAMES),
        ("old_detail_reason", MUX_FAULT_DETAIL_NAMES),
        ("new_fault_reason", MUX_FAULT_REASON_NAMES),
        ("new_detail_reason", MUX_FAULT_DETAIL_NAMES),
        ("retry_reason0", MUX_FAULT_RETRY_REASON_NAMES),
        ("retry_reason1", MUX_FAULT_RETRY_REASON_NAMES),
        ("retry_reason2", MUX_FAULT_RETRY_REASON_NAMES),
        ("reconfig_source", MUX_FAULT_RECONFIG_SOURCE_NAMES),
        ("initial_ht_state", MUX_FAULT_INITIAL_HT_STATE_NAMES),
    ):
        if fields[name] is not None and fields[name] not in names:
            raise ProfileError(
                "corrupt_fault_ext_record",
                f"Mux DMA fault extension {name}={fields[name]} is "
                "unknown",
            )
    return fields


def fetch_mux_fault_extension(device, v1_record: dict,
                              timeout_ms: int = 1000) -> dict:
    """Fetch the extension for an already-VALID v1 record.

    Returns {"status": "ok", "info": ..., "record": ...}.  Raises
    ProfileError with reason mux_fault_ext_unsupported for old
    firmware and a corrupt/mismatch reason otherwise; the caller
    keeps the v1 record in both cases.
    """
    send_command(device, COMMAND_GET_MUX_DMA,
                 bytes([MUX_OP_FAULT_EXT_INFO]))
    info = parse_mux_fault_ext_info(
        _mux_read_response(device, timeout_ms, MUX_OP_FAULT_EXT_INFO)
    )
    if info["state"] != MUX_FAULT_STATE_VALID:
        raise ProfileError(
            "corrupt_fault_ext_info",
            f"Mux DMA fault extension state is {info['state_name']} "
            "while the v1 record is VALID; the pair must be "
            "determined in the same reservation",
        )
    if info["record_id"] != v1_record.get("record_id"):
        raise ProfileError(
            "fault_ext_mismatch",
            f"Mux DMA fault extension record_id {info['record_id']} "
            f"does not match v1 record_id "
            f"{v1_record.get('record_id')}",
        )
    if info["match_detect_cycle"] != v1_record.get("detect_cycle") or \
            info["match_start_serial"] != v1_record.get("start_serial"):
        raise ProfileError(
            "fault_ext_mismatch",
            "Mux DMA fault extension info belongs to a different "
            f"fault: detect_cycle ext={info['match_detect_cycle']} "
            f"v1={v1_record.get('detect_cycle')}, start_serial "
            f"ext={info['match_start_serial']} "
            f"v1={v1_record.get('start_serial')}",
        )
    pages = []
    for page_index in range(MUX_FAULT_EXT_PAGE_COUNT):
        payload = struct.pack(
            "<BHI", MUX_OP_FAULT_EXT_PAGE, page_index, info["record_id"]
        )
        send_command(device, COMMAND_GET_MUX_DMA, payload)
        header = parse_mux_header(
            _mux_read_response(device, timeout_ms,
                               MUX_OP_FAULT_EXT_PAGE)
        )
        if header["op"] != MUX_OP_FAULT_EXT_PAGE:
            raise ProfileError(
                "op_mismatch",
                f"Mux DMA op mismatch: got {header['op']} "
                f"(expected {MUX_OP_FAULT_EXT_PAGE})",
            )
        if header["snapshot_id"] != info["record_id"]:
            raise ProfileError(
                "fault_ext_record_id_mismatch",
                f"Mux DMA fault extension page {page_index} belongs "
                f"to record {header['snapshot_id']} (expected "
                f"{info['record_id']}); pages from different records "
                "must not be mixed",
            )
        if header["page_count"] != MUX_FAULT_EXT_PAGE_COUNT:
            raise ProfileError(
                "page_count_mismatch",
                f"Mux DMA fault extension page_count "
                f"{header['page_count']} (expected "
                f"{MUX_FAULT_EXT_PAGE_COUNT})",
            )
        if header["page_index"] != page_index:
            raise ProfileError(
                "page_missing",
                f"Mux DMA fault extension page missing/out of order: "
                f"requested {page_index}, got {header['page_index']}",
            )
        expected_bytes = min(
            MUX_PAGE_DATA_SIZE,
            MUX_FAULT_EXT_BYTES - page_index * MUX_PAGE_DATA_SIZE,
        )
        if header["data_bytes"] != expected_bytes:
            raise ProfileError(
                "page_short",
                f"Mux DMA fault extension page {page_index} has "
                f"{header['data_bytes']} data bytes (expected "
                f"{expected_bytes})",
            )
        pages.append(header["data"])
    record = parse_mux_fault_ext_record(
        b"".join(pages), info["record_id"], v1_record
    )
    return {"status": "ok", "info": info, "record": record}


def fetch_mux_fault(device, timeout_ms: int = 1000,
                    writing_retries: int = MUX_FAULT_WRITING_RETRIES,
                    retry_sleep_s: float = MUX_FAULT_WRITING_RETRY_S) -> dict:
    """Fetch the first-fault record, starting from FAULT_INFO.

    No QUERY/COMMIT/RESET is sent first.  EMPTY is a successful explicit
    result; WRITING is re-read a finite number of times; unsupported
    firmware, corruption, mixed record ids and communication errors
    raise ProfileError.
    """
    info = None
    for attempt in range(writing_retries + 1):
        send_command(device, COMMAND_GET_MUX_DMA,
                     bytes([MUX_OP_FAULT_INFO]))
        info = parse_mux_fault_info(
            _mux_read_response(device, timeout_ms, MUX_OP_FAULT_INFO)
        )
        if info["state"] != MUX_FAULT_STATE_WRITING:
            break
        if attempt < writing_retries and retry_sleep_s > 0:
            time.sleep(retry_sleep_s)
    if info["state"] == MUX_FAULT_STATE_WRITING:
        raise ProfileError(
            "fault_record_writing",
            f"Mux DMA fault record still WRITING after "
            f"{writing_retries + 1} FAULT_INFO reads",
        )
    result = {"info": info, "record": None, "extension": None}
    if info["state"] == MUX_FAULT_STATE_EMPTY:
        # No extension traffic for EMPTY.
        result["extension"] = {"status": "not_fetched_empty"}
        return result
    pages = []
    for page_index in range(MUX_FAULT_PAGE_COUNT):
        payload = struct.pack(
            "<BHI", MUX_OP_FAULT_PAGE, page_index, info["record_id"]
        )
        send_command(device, COMMAND_GET_MUX_DMA, payload)
        header = parse_mux_header(
            _mux_read_response(device, timeout_ms, MUX_OP_FAULT_PAGE)
        )
        if header["op"] != MUX_OP_FAULT_PAGE:
            raise ProfileError(
                "op_mismatch",
                f"Mux DMA op mismatch: got {header['op']} "
                f"(expected {MUX_OP_FAULT_PAGE})",
            )
        if header["snapshot_id"] != info["record_id"]:
            raise ProfileError(
                "fault_record_id_mismatch",
                f"Mux DMA fault page {page_index} belongs to record "
                f"{header['snapshot_id']} (expected {info['record_id']}); "
                "pages from different records must not be mixed",
            )
        if header["page_count"] != MUX_FAULT_PAGE_COUNT:
            raise ProfileError(
                "page_count_mismatch",
                f"Mux DMA fault page_count {header['page_count']} "
                f"(expected {MUX_FAULT_PAGE_COUNT})",
            )
        if header["page_index"] != page_index:
            raise ProfileError(
                "page_missing",
                f"Mux DMA fault page missing/out of order: requested "
                f"{page_index}, got {header['page_index']}",
            )
        expected_bytes = min(
            MUX_PAGE_DATA_SIZE,
            MUX_FAULT_RECORD_BYTES - page_index * MUX_PAGE_DATA_SIZE,
        )
        if header["data_bytes"] != expected_bytes:
            raise ProfileError(
                "page_short",
                f"Mux DMA fault page {page_index} has "
                f"{header['data_bytes']} data bytes "
                f"(expected {expected_bytes})",
            )
        pages.append(header["data"])
    result["record"] = parse_mux_fault_record(
        b"".join(pages), info["record_id"]
    )
    # Extension (ops 6/7) only for a VALID v1 record.  Unsupported
    # old firmware and corruption are distinguished, and neither
    # discards the v1 record already fetched.
    try:
        result["extension"] = fetch_mux_fault_extension(
            device, result["record"], timeout_ms
        )
    except ProfileError as exc:
        status = (
            "unsupported"
            if exc.reason == "mux_fault_ext_unsupported"
            else "corrupt"
        )
        result["extension"] = {
            "status": status,
            "error_reason": exc.reason,
            "error": str(exc),
            "info": None,
            "record": None,
        }
    return result


def mux_fault_json_obj(result: dict) -> dict:
    """JSON form: raw integers, units, reason names, state, nulls."""
    info = result["info"]
    record = result["record"]
    obj = {
        "schema": "libhmk-mux-fault-v1",
        "state": info["state_name"],
        "state_code": info["state"],
        "fault_detected": info["state"] == MUX_FAULT_STATE_VALID,
        "record_id": info["record_id"],
        "record_version": info["version"],
        "byte_length": info["byte_length"],
        "page_count": info["page_count"],
        "secondary_fault_count": info["secondary_fault_count"],
        "current_reset_id": info["current_reset_id"],
        "current_adc_start_path": info["current_adc_start_path"],
        "current_adc_start_path_name": MUX_ADC_PATH_NAMES.get(
            info["current_adc_start_path"],
            f"unknown({info['current_adc_start_path']})",
        ),
        "record": None,
        "extension": None,
    }
    extension = result.get("extension")
    if extension is not None:
        ext_obj = {
            "status": extension["status"],
            "error_reason": extension.get("error_reason"),
            "error": extension.get("error"),
            "record": None,
        }
        if extension.get("record") is not None:
            ext_record = extension["record"]
            ext_obj["record"] = {
                "fields": ext_record,
                "units": {
                    name: _mux_fault_unit(name)
                    for name in MUX_FAULT_EXT_FIELDS
                },
                "old_fault_reason_name": MUX_FAULT_REASON_NAMES.get(
                    ext_record["old_fault_reason"],
                    f"unknown({ext_record['old_fault_reason']})",
                ),
                "new_fault_reason_name": MUX_FAULT_REASON_NAMES.get(
                    ext_record["new_fault_reason"],
                    f"unknown({ext_record['new_fault_reason']})",
                ),
                "new_detail_reason_name": MUX_FAULT_DETAIL_NAMES.get(
                    ext_record["new_detail_reason"],
                    f"unknown({ext_record['new_detail_reason']})",
                ),
                "retry_reason_names": [
                    MUX_FAULT_RETRY_REASON_NAMES.get(
                        ext_record[f"retry_reason{i}"],
                        f"unknown({ext_record[f'retry_reason{i}']})",
                    )
                    if ext_record[f"retry_reason{i}"] is not None
                    else None
                    for i in range(3)
                ],
                "reconfig_source_name":
                    MUX_FAULT_RECONFIG_SOURCE_NAMES.get(
                        ext_record["reconfig_source"],
                        f"unknown({ext_record['reconfig_source']})",
                    ),
                "initial_ht_state_name":
                    MUX_FAULT_INITIAL_HT_STATE_NAMES.get(
                        ext_record["initial_ht_state"],
                        f"unknown({ext_record['initial_ht_state']})",
                    ),
            }
        obj["extension"] = ext_obj
    if record is not None:
        fail_mask = record["fail_mask"] or 0
        obj["record"] = {
            "fields": record,
            "units": {
                name: _mux_fault_unit(name) for name in MUX_FAULT_FIELDS
            },
            "fault_reason_name": MUX_FAULT_REASON_NAMES.get(
                record["fault_reason"], f"unknown({record['fault_reason']})"
            ),
            "detail_reason_name": MUX_FAULT_DETAIL_NAMES.get(
                record["detail_reason"],
                f"unknown({record['detail_reason']})",
            ),
            "fail_bits": [
                name
                for bit, name in enumerate(MUX_FAULT_FAIL_BIT_NAMES)
                if fail_mask & (1 << bit)
            ],
            "source_name": MUX_FAULT_SOURCE_NAMES.get(
                record["source"], f"unknown({record['source']})"
            ),
            "stage_name": MUX_FAULT_STAGE_NAMES.get(
                record["stage"], f"unknown({record['stage']})"
            ),
            "adc_start_path_at_fault_name": MUX_ADC_PATH_NAMES.get(
                record["adc_start_path_at_fault"],
                f"unknown({record['adc_start_path_at_fault']})",
            ),
        }
    return obj


def print_mux_fault(result: dict):
    info = result["info"]
    if info["state"] == MUX_FAULT_STATE_EMPTY:
        print(
            "[mux-fault] EMPTY: no first-fault record since boot "
            f"(secondary_fault_count={info['secondary_fault_count']}, "
            f"current_reset_id={info['current_reset_id']}, "
            f"current_path={info['current_adc_start_path']} "
            f"({MUX_ADC_PATH_NAMES.get(info['current_adc_start_path'], 'unknown')}))"
        )
        return
    record = result["record"]
    fail_mask = record["fail_mask"] or 0
    fail_bits = [
        name for bit, name in enumerate(MUX_FAULT_FAIL_BIT_NAMES)
        if fail_mask & (1 << bit)
    ]
    print(
        "[mux-fault] VALID: a fault was detected and the first record "
        f"is kept (record_id={info['record_id']}, "
        f"secondary_fault_count={info['secondary_fault_count']})"
    )
    print(
        f"  reason={record['fault_reason']} "
        f"({MUX_FAULT_REASON_NAMES.get(record['fault_reason'], 'unknown')}) "
        f"detail={record['detail_reason']} "
        f"({MUX_FAULT_DETAIL_NAMES.get(record['detail_reason'], 'unknown')}) "
        f"fail_bits={','.join(fail_bits) if fail_bits else 'none'}"
    )
    print(
        f"  source={MUX_FAULT_SOURCE_NAMES.get(record['source'], 'unknown')} "
        f"stage={MUX_FAULT_STAGE_NAMES.get(record['stage'], 'unknown')} "
        f"uptime_ms={record['uptime_ms']} "
        f"reset_id_at_fault={record['reset_id_at_fault']} "
        f"current_reset_id={info['current_reset_id']}"
    )
    print(
        f"  path_at_fault={record['adc_start_path_at_fault']} "
        f"({MUX_ADC_PATH_NAMES.get(record['adc_start_path_at_fault'], 'unknown')}) "
        f"current_path={info['current_adc_start_path']} "
        f"({MUX_ADC_PATH_NAMES.get(info['current_adc_start_path'], 'unknown')}) "
        f"delay_us={record['requested_delay_us']} "
        f"N={record['tmr_period_n']} K={record['tmr_compare_k']}"
    )
    print(
        f"  adc_remaining={record['adc_dma_remaining']} "
        f"boundary={record['expected_boundary']} "
        f"gpio_raw={record['gpio_remaining_raw']} "
        f"gpio_normalized={record['gpio_remaining_normalized']} "
        f"attempts={record['gpio_attempt_count']}"
    )
    for i in range(3):
        before = record[f"attempt{i}_before"]
        if before is None:
            continue
        print(
            f"    attempt{i}: before={before} "
            f"after={record[f'attempt{i}_after']} "
            f"odt={record[f'attempt{i}_odt']} "
            f"cnt={record[f'attempt{i}_cnt']}"
        )
    print(
        f"  half={record['half_count']} full={record['full_count']} "
        f"irq={record['irq_entries']} "
        f"published={record['published_generations']} "
        f"rejected={record['rejected_frames']}"
    )
    extension = result.get("extension")
    if extension is not None:
        if extension["status"] == "ok":
            ext = extension["record"]
            print(
                "  extension=ok "
                f"entry_to_first_gpio_cycles="
                f"{ext['entry_to_first_gpio_cycles']} "
                f"span_cycles={ext['observation_span_cycles']} "
                f"adc_changed={ext['adc_changed_during_attempts']} "
                f"timer_wrap={ext['timer_wrap_suspected']} "
                f"time_limit_exceeded="
                f"{ext['time_limit_exceeded_count']}"
            )
            for i in range(3):
                if ext[f"attempt{i}_t0_delta"] is None:
                    continue
                print(
                    f"    ext attempt{i}: "
                    f"t0={ext[f'attempt{i}_t0_delta']} "
                    f"t1={ext[f'attempt{i}_t1_delta']} "
                    f"adc={ext[f'attempt{i}_adc_before']}->"
                    f"{ext[f'attempt{i}_adc_after']} "
                    f"cnt={ext[f'attempt{i}_cnt_before']}->"
                    f"{ext[f'attempt{i}_cnt_after']} "
                    f"gpio={ext[f'attempt{i}_gpio_before']}->"
                    f"{ext[f'attempt{i}_gpio_after']} "
                    f"odt={ext[f'attempt{i}_odt']} "
                    f"flags={ext[f'attempt{i}_flags_before']}->"
                    f"{ext[f'attempt{i}_flags_after']} "
                    f"retry={MUX_FAULT_RETRY_REASON_NAMES.get(ext[f'retry_reason{i}'], ext[f'retry_reason{i}'])}"
                )
            print(
                f"  old_verdict={ext['old_fault_reason']}/"
                f"{ext['old_detail_reason']} "
                f"new_verdict={ext['new_fault_reason']}/"
                f"{ext['new_detail_reason']} (record only) "
                f"reconfig_source="
                f"{MUX_FAULT_RECONFIG_SOURCE_NAMES.get(ext['reconfig_source'], ext['reconfig_source'])} "
                f"published_since_restart="
                f"{ext['published_since_restart']}"
            )
        else:
            print(
                f"  extension={extension['status']} "
                f"({extension.get('error_reason')}): "
                f"{extension.get('error')} "
                "[v1 record kept]"
            )


def _mux_phase_signed(value):
    return value - 0x100000000 if value >= 0x80000000 else value


def parse_mux_phase_info(response: bytes) -> dict:
    """Parse a PHASE_SNAPSHOT response (op 8)."""
    header = parse_mux_header(response)
    if header["op"] != MUX_OP_PHASE_SNAPSHOT:
        raise ProfileError(
            "op_mismatch",
            f"Mux DMA op mismatch: got {header['op']} "
            f"(expected {MUX_OP_PHASE_SNAPSHOT})",
        )
    if header["data_bytes"] != MUX_PHASE_INFO_BYTES:
        raise ProfileError(
            "unsupported_phase_layout",
            f"Mux DMA phase info data is {header['data_bytes']} bytes "
            f"(expected {MUX_PHASE_INFO_BYTES})",
        )
    version, byte_length, page_count, snapshot_id, allow, mode = \
        struct.unpack_from("<IIIIII", header["data"], 0)
    if version != MUX_PHASE_AGG_VERSION:
        raise ProfileError(
            "unsupported_phase_version",
            f"Unsupported mux DMA phase aggregate version: {version} "
            f"(expected {MUX_PHASE_AGG_VERSION})",
        )
    if byte_length != MUX_PHASE_AGG_BYTES or \
            page_count != MUX_PHASE_AGG_PAGE_COUNT or \
            header["page_count"] != MUX_PHASE_AGG_PAGE_COUNT:
        raise ProfileError(
            "unsupported_phase_layout",
            f"Unsupported mux DMA phase aggregate layout: "
            f"byte_length={byte_length} page_count={page_count} "
            f"(expected {MUX_PHASE_AGG_BYTES} bytes, "
            f"{MUX_PHASE_AGG_PAGE_COUNT} pages)",
        )
    if snapshot_id != header["snapshot_id"] or snapshot_id == 0:
        raise ProfileError(
            "corrupt_phase_info",
            "Mux DMA phase info snapshot_id disagrees with its header",
        )
    if allow not in (0, 1) or mode not in MUX_MODE_LABELS:
        raise ProfileError(
            "corrupt_phase_info",
            f"Mux DMA phase info allow_one_step={allow} mode={mode} "
            "is unknown",
        )
    return {
        "version": version,
        "byte_length": byte_length,
        "page_count": page_count,
        "snapshot_id": snapshot_id,
        "allow_one_step": allow,
        "mode": mode,
        "reset_id": header["reset_id"],
    }


def parse_mux_phase_record(data: bytes, info: dict) -> dict:
    """Parse and cross-check the reassembled phase aggregate table."""
    if len(data) != MUX_PHASE_AGG_BYTES:
        raise ProfileError(
            "corrupt_phase_record",
            f"Mux DMA phase aggregate is {len(data)} bytes "
            f"(expected {MUX_PHASE_AGG_BYTES})",
        )
    values = struct.unpack_from(
        "<" + "I" * len(MUX_PHASE_FIELDS), data, 0
    )
    raw = dict(zip(MUX_PHASE_FIELDS, values))
    if raw["version"] != MUX_PHASE_AGG_VERSION:
        raise ProfileError(
            "unsupported_phase_version",
            f"Unsupported mux DMA phase aggregate version: "
            f"{raw['version']} (expected {MUX_PHASE_AGG_VERSION})",
        )
    if raw["byte_length"] != MUX_PHASE_AGG_BYTES or \
            raw["snapshot_id"] != info["snapshot_id"] or \
            raw["allow_one_step"] != info["allow_one_step"] or \
            raw["mode"] != info["mode"]:
        raise ProfileError(
            "corrupt_phase_record",
            "Mux DMA phase aggregate body disagrees with its info",
        )
    masks = [raw[f"valid_mask_{i}"] for i in range(5)]
    fields = {}
    for index, name in enumerate(MUX_PHASE_FIELDS):
        observed = masks[index // 32] & (1 << (index % 32))
        fields[name] = raw[name] if observed else None
    # Signed block values and the selected-attempt sentinel.
    for prefix in ("first_mismatch", "first_phase_fault", "last_reject"):
        for name in ("prev_position", "curr_position",
                     "expected_elapsed_ticks", "allowed_lo_ticks",
                     "allowed_hi_ticks"):
            key = f"{prefix}_{name}"
            if fields[key] is not None:
                fields[key] = _mux_phase_signed(fields[key])
        key = f"{prefix}_selected_attempt"
        if fields[key] == 0xFFFFFFFF:
            fields[key] = None

    def corrupt(message):
        raise ProfileError("corrupt_phase_record", message)

    if fields["allow_one_step"] not in (0, 1) or \
            fields["legacy_comparison_active"] not in (0, 1) or \
            fields["allow_one_step"] + \
            fields["legacy_comparison_active"] != 1:
        corrupt("Mux DMA phase allow/legacy flags are inconsistent")
    if fields["legacy_comparison_active"]:
        cross = (fields["both_accept"] + fields["both_reject"] +
                 fields["old_only_accept"] + fields["new_only_accept"])
        if cross != fields["total_comparisons"]:
            corrupt(
                f"Mux DMA phase cross counts sum to {cross}, not "
                f"total_comparisons={fields['total_comparisons']}")
        if fields["additional_observation_needed"] > \
                fields["old_only_accept"]:
            corrupt("Mux DMA phase additional-observation count "
                    "exceeds old-only accepts")
    # Normal continuity counters are ONE_STEP-only, so each is
    # bounded by the one-step candidate count.  A record exceeding
    # it (e.g. STEP0 continuity leaking into the normal record) is
    # corrupt and stays rejected.
    if fields["one_step_selected"] > \
            fields["one_step_phase_candidates"] or \
            fields["one_step_adopted"] > fields["one_step_selected"] or \
            fields["continuity_confirmed"] > \
            fields["one_step_phase_candidates"]:
        corrupt("Mux DMA phase one-step counts are inconsistent")
    for prefix in ("first_mismatch", "first_phase_fault", "last_reject"):
        valid = fields[f"{prefix}_valid"]
        if valid not in (0, 1):
            corrupt(f"Mux DMA phase {prefix}_valid={valid} is unknown")
        if not valid:
            continue
        if fields[f"{prefix}_new_classification"] not in \
                MUX_PHASE_CLASS_NAMES or \
                fields[f"{prefix}_new_reject_reason"] not in \
                MUX_PHASE_REJECT_REASON_NAMES or \
                fields[f"{prefix}_boundary"] not in (56, 112) or \
                fields[f"{prefix}_half_flag"] not in (0, 1) or \
                fields[f"{prefix}_selected_attempt"] not in \
                (None, 0, 1, 2):
            corrupt(f"Mux DMA phase {prefix} block is inconsistent")
    return fields


def fetch_mux_phase(device, timeout_ms: int = 1000) -> dict:
    """Snapshot and fetch the phase aggregate (ops 8/9, no RESET).

    Fix1 P2: any failure keeps everything obtained so far in
    ``exc.partial`` (info/record/ext/retry as available, plus a
    failure dict); unobtained records are never fabricated or
    zero-filled, and a physical HID disconnect stops all further
    queries instead of resending.
    """
    result = {}
    try:
        _phase_send(device, MUX_OP_PHASE_SNAPSHOT,
                    bytes([MUX_OP_PHASE_SNAPSHOT]))
        info = parse_mux_phase_info(
            _phase_read(device, MUX_OP_PHASE_SNAPSHOT, timeout_ms)
        )
        result["info"] = info
        pages = []
        for page_index in range(MUX_PHASE_AGG_PAGE_COUNT):
            payload = struct.pack(
                "<BHI", MUX_OP_PHASE_PAGE, page_index,
                info["snapshot_id"]
            )
            _phase_send(device, MUX_OP_PHASE_PAGE, payload,
                        page=page_index,
                        snapshot_id=info["snapshot_id"],
                        reset_id=info["reset_id"])
            header = parse_mux_header(
                _phase_read(device, MUX_OP_PHASE_PAGE, timeout_ms,
                            page=page_index,
                            snapshot_id=info["snapshot_id"],
                            reset_id=info["reset_id"])
            )
            if header["op"] != MUX_OP_PHASE_PAGE:
                raise ProfileError(
                    "op_mismatch",
                    f"Mux DMA op mismatch: got {header['op']} "
                    f"(expected {MUX_OP_PHASE_PAGE})",
                )
            if header["reset_id"] != info["reset_id"]:
                raise ProfileError(
                    "phase_reset_id_mismatch",
                    f"Mux DMA phase page {page_index} belongs to "
                    f"reset_id {header['reset_id']} (expected "
                    f"{info['reset_id']}); pages from different "
                    "snapshots must not be mixed",
                )
            if header["snapshot_id"] != info["snapshot_id"]:
                raise ProfileError(
                    "phase_snapshot_id_mismatch",
                    f"Mux DMA phase page {page_index} belongs to snapshot "
                    f"{header['snapshot_id']} (expected "
                    f"{info['snapshot_id']}); pages from different "
                    "snapshots must not be mixed",
                )
            if header["page_count"] != MUX_PHASE_AGG_PAGE_COUNT or \
                    header["page_index"] != page_index:
                raise ProfileError(
                    "page_missing",
                    f"Mux DMA phase page missing/out of order: requested "
                    f"{page_index}, got {header['page_index']} of "
                    f"{header['page_count']}",
                )
            expected_bytes = min(
                MUX_PAGE_DATA_SIZE,
                MUX_PHASE_AGG_BYTES - page_index * MUX_PAGE_DATA_SIZE,
            )
            if header["data_bytes"] != expected_bytes:
                raise ProfileError(
                    "page_short",
                    f"Mux DMA phase page {page_index} has "
                    f"{header['data_bytes']} data bytes (expected "
                    f"{expected_bytes})",
                )
            pages.append(header["data"])
        record = parse_mux_phase_record(b"".join(pages), info)
        result["record"] = record
    except ProfileError as exc:
        failure = _attach_failure(
            exc, "op8" if "info" not in result else "op9")
        if failure.get("snapshot_id") is None and "info" in result:
            failure["snapshot_id"] = result["info"]["snapshot_id"]
            failure["reset_id"] = result["info"]["reset_id"]
        partial = dict(result)
        partial.update(status="error", reason=exc.reason,
                       error=str(exc), failure=failure)
        exc.partial = partial
        raise
    # B1.2 order: ops 8-11 first, then one read-only QUERY (the
    # op-10-failure QUERY result is reused) decides whether the
    # retry record (ops 12/13) is fetched.  Either fetch failing
    # keeps everything obtained for the JSON save and still fails
    # (nonzero exit); unsupported old firmware is not a failure.
    query_holder = {}
    errors = []
    try:
        result["ext"] = fetch_mux_phase_ext(
            device, info, timeout_ms, query_holder)
        if result["ext"].get("status") == "ok":
            _mux_phase_cross_check(result)
    except ProfileError as exc:
        failure = _attach_failure(exc, "phase_ext")
        if result.get("ext", {}).get("status") != "ok":
            ext = getattr(exc, "ext", None)
            if not isinstance(ext, dict):
                ext = {"status": "error" if _is_hid_failure(exc)
                       else "corrupt",
                       "reason": exc.reason, "error": str(exc)}
            ext.setdefault("failure", failure)
            if _is_hid_failure(exc):
                ext["status"] = "error"
            result["ext"] = ext
        errors.append(exc)
    if errors and _is_hid_failure(errors[0]):
        # Physical disconnect: no further QUERY/resend, and the
        # first exception stays the reported one.
        result["retry"] = {
            "status": "error",
            "reason": errors[0].reason,
            "error": str(errors[0]),
            "failure": _attach_failure(errors[0]),
            "attempted": False,
            "snapshot_id": info["snapshot_id"],
            "snapshot_reset_id": info["reset_id"],
        }
    else:
        try:
            result["retry"] = fetch_mux_phase_retry(
                device, info, timeout_ms, query_holder)
            if result["retry"].get("status") == "ok":
                _mux_phase_retry_cross_check(result)
        except ProfileError as exc:
            failure = _attach_failure(exc, "phase_retry")
            if result.get("retry", {}).get("status") != "ok":
                retry = getattr(exc, "retry", None)
                if not isinstance(retry, dict):
                    retry = {"status": "error"
                             if _is_hid_failure(exc) else "corrupt",
                             "reason": exc.reason,
                             "error": str(exc)}
                retry.setdefault("failure", failure)
                if _is_hid_failure(exc):
                    retry["status"] = "error"
                result["retry"] = retry
            errors.append(exc)
    # B1.3: same QUERY holder decides the profile/retry-follow
    # record (ops 14/15).  A physical HID disconnect in any earlier
    # fetch stops further queries and keeps the first exception.
    if any(_is_hid_failure(exc) for exc in errors):
        first_hid = next(exc for exc in errors
                         if _is_hid_failure(exc))
        result["b13"] = {
            "status": "error",
            "reason": first_hid.reason,
            "error": str(first_hid),
            "failure": _attach_failure(first_hid),
            "attempted": False,
            "snapshot_id": info["snapshot_id"],
            "snapshot_reset_id": info["reset_id"],
        }
    else:
        try:
            result["b13"] = fetch_mux_phase_b13(
                device, info, timeout_ms, query_holder)
            if result["b13"].get("status") == "ok":
                _mux_phase_b13_cross_check(result)
        except ProfileError as exc:
            failure = _attach_failure(exc, "phase_b13")
            if result.get("b13", {}).get("status") != "ok":
                b13 = getattr(exc, "b13", None)
                if not isinstance(b13, dict):
                    b13 = {"status": "error"
                           if _is_hid_failure(exc) else "corrupt",
                           "reason": exc.reason,
                           "error": str(exc)}
                b13.setdefault("failure", failure)
                if _is_hid_failure(exc):
                    b13["status"] = "error"
                result["b13"] = b13
            errors.append(exc)
    # B1.3-Diag1: same QUERY holder decides the D01 USB
    # correlation record (ops 16/17).  A physical HID
    # disconnect in any earlier fetch stops further queries.
    if any(_is_hid_failure(exc) for exc in errors):
        first_hid = next(exc for exc in errors
                         if _is_hid_failure(exc))
        result["diag1"] = {
            "status": "error",
            "reason": first_hid.reason,
            "error": str(first_hid),
            "failure": _attach_failure(first_hid),
            "attempted": False,
            "snapshot_id": info["snapshot_id"],
            "snapshot_reset_id": info["reset_id"],
        }
    else:
        try:
            result["diag1"] = fetch_mux_phase_diag1(
                device, info, timeout_ms, query_holder)
            if result["diag1"].get("status") == "ok":
                _mux_phase_diag1_cross_check(result)
        except ProfileError as exc:
            failure = _attach_failure(exc, "phase_diag1")
            if result.get("diag1", {}).get("status") != "ok":
                diag1 = getattr(exc, "diag1", None)
                if not isinstance(diag1, dict):
                    diag1 = {"status": "error"
                             if _is_hid_failure(exc) else "corrupt",
                             "reason": exc.reason,
                             "error": str(exc)}
                diag1.setdefault("failure", failure)
                if _is_hid_failure(exc):
                    diag1["status"] = "error"
                result["diag1"] = diag1
            errors.append(exc)
    if errors:
        partial = dict(result)
        partial.update(
            status="error", reason=errors[0].reason,
            error=str(errors[0]),
            failure=_attach_failure(errors[0]))
        errors[0].partial = partial
        raise errors[0]
    return result


def _mux_phase_cross_check(result: dict):
    """Normal and extension records must be one generation.

    Same snapshot_id/reset_id and, where both sides are valid, the
    common one-step counters agree.  A same-id pair that disagrees
    (e.g. old firmware re-aggregating the extension at op 10) is
    corruption: the obtained JSON is kept and the caller exits
    nonzero with the reason.  Continuity equality between the
    normal record and the extension ONE_STEP counters is not
    enforced here: pre-Fix2 firmware mixed STEP0 continuity into
    the normal record, and the success path does not QUERY for the
    feature bit.  The C integration test asserts the equality on
    fixed firmware.
    """
    info, record = result["info"], result["record"]
    ext_info = result["ext"]["info"]
    ext_record = result["ext"]["record"]
    if ext_info["snapshot_id"] != info["snapshot_id"] or \
            ext_info["reset_id"] != info["reset_id"]:
        raise ProfileError(
            "phase_ext_inconsistent",
            "Mux DMA phase ext snapshot/reset id disagrees with "
            f"the normal record (ext {ext_info['snapshot_id']}/"
            f"{ext_info['reset_id']}, normal "
            f"{info['snapshot_id']}/{info['reset_id']})",
        )
    common = (
        ("one_step_phase_candidates", "one_step_candidates"),
        ("one_step_selected", "one_step_selected"),
        ("one_step_adopted", "one_step_adopted"),
    )
    for normal_name, ext_name in common:
        normal_value = record.get(normal_name)
        ext_value = ext_record.get(ext_name)
        if normal_value is not None and ext_value is not None and \
                normal_value != ext_value:
            raise ProfileError(
                "phase_ext_inconsistent",
                f"Mux DMA phase {normal_name}={normal_value} but "
                f"ext {ext_name}={ext_value} under snapshot_id "
                f"{info['snapshot_id']}; records from different "
                "generations must not be mixed",
            )

def _mux_phase_entry_gpio_quantile(fields, fraction):
    """Bucket upper bound at a quantile, or None if unmeasured/open."""
    count = fields.get("entry_gpio_count") or 0
    if not count:
        return None
    target = max(1, int(count * fraction + 0.999999))
    seen = 0
    for i, upper in enumerate(MUX_PHASE_ENTRY_GPIO_BUCKET_UPPERS):
        seen += fields.get(f"entry_gpio_bucket{i}") or 0
        if seen >= target:
            return upper
    return None


def parse_mux_phase_ext_info(response: bytes, phase_info: dict) -> dict:
    """Parse a PHASE_EXT_SNAPSHOT response (op 10)."""
    header = parse_mux_header(response)
    if header["op"] != MUX_OP_PHASE_EXT_SNAPSHOT:
        raise ProfileError(
            "op_mismatch",
            f"Mux DMA op mismatch: got {header['op']} "
            f"(expected {MUX_OP_PHASE_EXT_SNAPSHOT})",
        )
    if header["data_bytes"] != MUX_PHASE_INFO_BYTES:
        raise ProfileError(
            "unsupported_phase_ext_layout",
            f"Mux DMA phase ext info data is {header['data_bytes']} "
            f"bytes (expected {MUX_PHASE_INFO_BYTES})",
        )
    version, byte_length, page_count, snapshot_id, allow, mode = \
        struct.unpack_from("<IIIIII", header["data"], 0)
    if version != MUX_PHASE_EXT_AGG_VERSION:
        raise ProfileError(
            "unsupported_phase_ext_version",
            f"Unsupported mux DMA phase ext version: {version} "
            f"(expected {MUX_PHASE_EXT_AGG_VERSION})",
        )
    if byte_length != MUX_PHASE_EXT_AGG_BYTES or \
            page_count != MUX_PHASE_EXT_AGG_PAGE_COUNT or \
            header["page_count"] != MUX_PHASE_EXT_AGG_PAGE_COUNT:
        raise ProfileError(
            "unsupported_phase_ext_layout",
            f"Unsupported mux DMA phase ext layout: "
            f"byte_length={byte_length} page_count={page_count} "
            f"(expected {MUX_PHASE_EXT_AGG_BYTES} bytes, "
            f"{MUX_PHASE_EXT_AGG_PAGE_COUNT} pages)",
        )
    if snapshot_id != header["snapshot_id"] or snapshot_id == 0 or \
            snapshot_id != phase_info["snapshot_id"]:
        raise ProfileError(
            "corrupt_phase_ext_info",
            "Mux DMA phase ext snapshot_id disagrees with the phase "
            f"snapshot ({snapshot_id} != {phase_info['snapshot_id']}); "
            "snapshots must not be mixed",
        )
    if header["reset_id"] != phase_info["reset_id"]:
        raise ProfileError(
            "phase_ext_inconsistent",
            "Mux DMA phase ext reset_id disagrees with the phase "
            f"snapshot ({header['reset_id']} != "
            f"{phase_info['reset_id']}); snapshots must not be "
            "mixed",
        )
    if allow not in (0, 1) or mode != phase_info["mode"]:
        raise ProfileError(
            "corrupt_phase_ext_info",
            f"Mux DMA phase ext allow_step0_complete={allow} "
            f"mode={mode} is inconsistent",
        )
    return {
        "version": version,
        "byte_length": byte_length,
        "page_count": page_count,
        "snapshot_id": snapshot_id,
        "allow_step0_complete": allow,
        "mode": mode,
        "reset_id": header["reset_id"],
    }


def parse_mux_phase_ext_record(data: bytes, info: dict) -> dict:
    """Parse and cross-check the reassembled B1.1 extension table."""
    if len(data) != MUX_PHASE_EXT_AGG_BYTES:
        raise ProfileError(
            "corrupt_phase_ext_record",
            f"Mux DMA phase ext aggregate is {len(data)} bytes "
            f"(expected {MUX_PHASE_EXT_AGG_BYTES})",
        )
    values = struct.unpack_from(
        "<" + "I" * len(MUX_PHASE_EXT_FIELDS), data, 0
    )
    raw = dict(zip(MUX_PHASE_EXT_FIELDS, values))
    if raw["version"] != MUX_PHASE_EXT_AGG_VERSION:
        raise ProfileError(
            "unsupported_phase_ext_version",
            f"Unsupported mux DMA phase ext version: {raw['version']} "
            f"(expected {MUX_PHASE_EXT_AGG_VERSION})",
        )
    if raw["byte_length"] != MUX_PHASE_EXT_AGG_BYTES or \
            raw["snapshot_id"] != info["snapshot_id"] or \
            raw["allow_step0_complete"] != info["allow_step0_complete"]:
        raise ProfileError(
            "corrupt_phase_ext_record",
            "Mux DMA phase ext body disagrees with its info",
        )
    masks = [raw[f"valid_mask_{i}"] for i in range(3)]
    fields = {}
    for index, name in enumerate(MUX_PHASE_EXT_FIELDS):
        observed = masks[index // 32] & (1 << (index % 32))
        fields[name] = raw[name] if observed else None
    for name in ("prev_position", "curr_position",
                 "expected_elapsed_ticks", "allowed_lo_ticks",
                 "allowed_hi_ticks"):
        key = f"first_step0_{name}"
        if fields[key] is not None:
            fields[key] = _mux_phase_signed(fields[key])
    if fields["first_step0_selected_attempt"] == 0xFFFFFFFF:
        fields["first_step0_selected_attempt"] = None

    def corrupt(message):
        raise ProfileError("corrupt_phase_ext_record", message)

    for prefix in ("step0", "one_step"):
        if fields[f"{prefix}_selected"] > \
                fields[f"{prefix}_candidates"] or \
                fields[f"{prefix}_adopted"] > \
                fields[f"{prefix}_selected"]:
            corrupt(f"Mux DMA phase ext {prefix} counts are "
                    "inconsistent")
    if fields["additional_observation_recovered"] + \
            fields["additional_observation_unconfirmed"] > \
            fields["additional_observation_executed"]:
        corrupt("Mux DMA phase ext additional-observation counts "
                "are inconsistent")
    buckets = sum(fields[f"entry_gpio_bucket{i}"]
                  for i in range(len(MUX_PHASE_ENTRY_GPIO_BUCKET_UPPERS)))
    if buckets != fields["entry_gpio_count"]:
        corrupt("Mux DMA phase ext entry-GPIO buckets do not sum "
                "to the count")
    if fields["first_step0_valid"] not in (0, 1):
        corrupt("Mux DMA phase ext first_step0_valid is unknown")
    fields["entry_gpio_median_bucket_upper_cycles"] = \
        _mux_phase_entry_gpio_quantile(fields, 0.5)
    fields["entry_gpio_p99_bucket_upper_cycles"] = \
        _mux_phase_entry_gpio_quantile(fields, 0.99)
    return fields


def _mux_phase_ext_op10_unknown(device, phase_info: dict,
                                timeout_ms: int,
                                query_holder: dict | None = None) -> dict:
    """Resolve a 255 answer to op 10 with one read-only QUERY.

    Returns the unsupported ext dict for old firmware; raises
    ProfileError (with an ``ext`` dict attached) for a RESET that
    invalidated the snapshot, an unavailable snapshot on firmware
    that has the extension, or a failed/invalid QUERY.  The QUERY
    reset_id is compared with the op-8 value; its snapshot_id is
    the normal mux snapshot's and is never compared with the phase
    snapshot id.  No op-8 reissue, RESET or retry happens here.
    """
    base = {
        "snapshot_id": phase_info["snapshot_id"],
        "snapshot_reset_id": phase_info["reset_id"],
    }
    try:
        control = _phase_control(
            device, MUX_OP_QUERY, timeout_ms,
            snapshot_id=phase_info["snapshot_id"],
            reset_id=phase_info["reset_id"])
    except ProfileError as exc:
        if query_holder is not None:
            query_holder["error"] = exc
        error = _wrap_query_failure(
            "phase_ext_query_failed",
            "Mux DMA phase ext op "
            f"{MUX_OP_PHASE_EXT_SNAPSHOT} answered {COMMAND_UNKNOWN} "
            f"and the follow-up QUERY failed ({exc.reason}): {exc}; "
            "cannot tell old firmware from a reset-invalidated "
            "snapshot, so the normal record is kept and the "
            "extension is reported unmeasured",
            exc, phase_info)
        error.ext = {"status": "error", "reason": error.reason,
                     "error": str(error), "failure": error.failure,
                     **base}
        raise error from exc
    if query_holder is not None:
        # Reused by the B1.2 retry fetch: one QUERY total.
        query_holder["control"] = control
    if control["reset_id"] != phase_info["reset_id"]:
        error = ProfileError(
            "phase_snapshot_invalidated_by_reset",
            "Mux DMA phase snapshot was invalidated by a diagnostic "
            f"RESET between op 8/9 and op "
            f"{MUX_OP_PHASE_EXT_SNAPSHOT} (snapshot reset_id "
            f"{phase_info['reset_id']}, current reset_id "
            f"{control['reset_id']}); the normal record is kept and "
            "no extension counters were treated as zero",
        )
        error.ext = {
            "status": "error", "reason": error.reason,
            "error": str(error), **base,
            "current_reset_id": control["reset_id"],
        }
        raise error
    if control["features"] & MUX_FEATURE_PHASE_EXT:
        error = ProfileError(
            "phase_ext_snapshot_unavailable",
            "Mux DMA phase ext op "
            f"{MUX_OP_PHASE_EXT_SNAPSHOT} answered {COMMAND_UNKNOWN} "
            "although the firmware advertises the phase extension "
            f"and reset_id {phase_info['reset_id']} is unchanged; "
            "the committed extension snapshot is unavailable for an "
            "unknown reason (not attributed to RESET)",
        )
        error.ext = {
            "status": "error", "reason": error.reason,
            "error": str(error), **base,
            "current_reset_id": control["reset_id"],
        }
        raise error
    # Same reset generation and no extension feature bit: old
    # firmware compatibility estimate.  A same-generation fetch
    # failure on such firmware cannot be fully distinguished from
    # "unsupported"; the extension stays unmeasured either way.
    # B1.1 firmware without the bit still returns the extension
    # above, so the bit alone never skips op 10.
    return {
        "status": "unsupported",
        "reason": "mux_phase_ext_unsupported",
        "error": "firmware does not support the B1.1 phase "
                 "extension aggregate (op "
                 f"{MUX_OP_PHASE_EXT_SNAPSHOT} answered "
                 f"{COMMAND_UNKNOWN}, QUERY shows no phase-ext "
                 "feature and an unchanged reset_id); no extension "
                 "counters were treated as zero",
        **base,
        "current_reset_id": control["reset_id"],
    }


def fetch_mux_phase_ext(device, phase_info: dict,
                        timeout_ms: int = 1000,
                        query_holder: dict | None = None) -> dict:
    """Fetch the B1.1 extension (ops 10/11) for a phase snapshot.

    A 255 answer to op 10 is resolved by _mux_phase_ext_op10_unknown
    (unsupported old firmware vs RESET invalidation); any other
    failure raises, with the already-obtained phase result attached
    by the caller.
    """
    _phase_send(device, MUX_OP_PHASE_EXT_SNAPSHOT,
                bytes([MUX_OP_PHASE_EXT_SNAPSHOT]),
                snapshot_id=phase_info["snapshot_id"],
                reset_id=phase_info["reset_id"])
    response = _phase_read(
        device, MUX_OP_PHASE_EXT_SNAPSHOT, timeout_ms,
        snapshot_id=phase_info["snapshot_id"],
        reset_id=phase_info["reset_id"])
    if response[0] == COMMAND_UNKNOWN:
        return _mux_phase_ext_op10_unknown(
            device, phase_info, timeout_ms, query_holder)
    info = parse_mux_phase_ext_info(response, phase_info)
    try:
        pages = []
        for page_index in range(MUX_PHASE_EXT_AGG_PAGE_COUNT):
            payload = struct.pack(
                "<BHI", MUX_OP_PHASE_EXT_PAGE, page_index,
                info["snapshot_id"],
            )
            _phase_send(device, MUX_OP_PHASE_EXT_PAGE, payload,
                        page=page_index,
                        snapshot_id=info["snapshot_id"],
                        reset_id=info["reset_id"])
            header = parse_mux_header(
                _phase_read(device, MUX_OP_PHASE_EXT_PAGE, timeout_ms,
                            page=page_index,
                            snapshot_id=info["snapshot_id"],
                            reset_id=info["reset_id"])
            )
            if header["op"] != MUX_OP_PHASE_EXT_PAGE:
                raise ProfileError(
                    "op_mismatch",
                    f"Mux DMA op mismatch: got {header['op']} "
                    f"(expected {MUX_OP_PHASE_EXT_PAGE})",
                )
            if header["reset_id"] != info["reset_id"]:
                raise ProfileError(
                    "phase_ext_reset_id_mismatch",
                    f"Mux DMA phase ext page {page_index} belongs to "
                    f"reset_id {header['reset_id']} (expected "
                    f"{info['reset_id']}); pages from different "
                    "snapshots must not be mixed",
                )
            if header["snapshot_id"] != info["snapshot_id"]:
                raise ProfileError(
                    "phase_ext_snapshot_id_mismatch",
                    f"Mux DMA phase ext page {page_index} belongs to "
                    f"snapshot {header['snapshot_id']} (expected "
                    f"{info['snapshot_id']}); pages from different "
                    "snapshots must not be mixed",
                )
            if header["page_count"] != MUX_PHASE_EXT_AGG_PAGE_COUNT or \
                    header["page_index"] != page_index:
                raise ProfileError(
                    "page_missing",
                    f"Mux DMA phase ext page missing/out of order: "
                    f"requested {page_index}, got {header['page_index']} "
                    f"of {header['page_count']}",
                )
            expected_bytes = min(
                MUX_PAGE_DATA_SIZE,
                MUX_PHASE_EXT_AGG_BYTES - page_index * MUX_PAGE_DATA_SIZE,
            )
            if header["data_bytes"] != expected_bytes:
                raise ProfileError(
                    "page_short",
                    f"Mux DMA phase ext page {page_index} has "
                    f"{header['data_bytes']} data bytes (expected "
                    f"{expected_bytes})",
                )
            pages.append(header["data"])
        record = parse_mux_phase_ext_record(b"".join(pages), info)
    except ProfileError as exc:
        # Keep the obtained extension info with the failure
        # (e.g. RESET mid-op-11); no record is fabricated.  An HID
        # disconnect is status=error, not corruption.
        if not hasattr(exc, "ext"):
            exc.ext = {"status": "error" if _is_hid_failure(exc)
                       else "corrupt",
                       "reason": exc.reason,
                       "error": str(exc), "info": info,
                       "failure": _attach_failure(exc, "op11")}
        raise
    return {"status": "ok", "info": info, "record": record}



def parse_mux_phase_retry_info(response: bytes, phase_info: dict) -> dict:
    """Parse a PHASE_RETRY_SNAPSHOT response (op 12)."""
    header = parse_mux_header(response)
    if header["op"] != MUX_OP_PHASE_RETRY_SNAPSHOT:
        raise ProfileError(
            "op_mismatch",
            f"Mux DMA op mismatch: got {header['op']} "
            f"(expected {MUX_OP_PHASE_RETRY_SNAPSHOT})",
        )
    if header["data_bytes"] != MUX_PHASE_INFO_BYTES:
        raise ProfileError(
            "unsupported_phase_retry_layout",
            f"Mux DMA phase retry info data is "
            f"{header['data_bytes']} bytes "
            f"(expected {MUX_PHASE_INFO_BYTES})",
        )
    version, byte_length, page_count, snapshot_id, enabled, mode = \
        struct.unpack_from("<IIIIII", header["data"], 0)
    if version != MUX_PHASE_RETRY_AGG_VERSION:
        raise ProfileError(
            "unsupported_phase_retry_version",
            f"Unsupported mux DMA phase retry version: {version} "
            f"(expected {MUX_PHASE_RETRY_AGG_VERSION})",
        )
    if byte_length != MUX_PHASE_RETRY_AGG_BYTES or \
            page_count != MUX_PHASE_RETRY_AGG_PAGE_COUNT or \
            header["page_count"] != MUX_PHASE_RETRY_AGG_PAGE_COUNT:
        raise ProfileError(
            "unsupported_phase_retry_layout",
            f"Unsupported mux DMA phase retry layout: "
            f"byte_length={byte_length} page_count={page_count} "
            f"(expected {MUX_PHASE_RETRY_AGG_BYTES} bytes, "
            f"{MUX_PHASE_RETRY_AGG_PAGE_COUNT} pages)",
        )
    if snapshot_id != header["snapshot_id"] or snapshot_id == 0 or \
            snapshot_id != phase_info["snapshot_id"]:
        raise ProfileError(
            "corrupt_phase_retry_info",
            "Mux DMA phase retry snapshot_id disagrees with the "
            f"phase snapshot ({snapshot_id} != "
            f"{phase_info['snapshot_id']}); snapshots must not be "
            "mixed",
        )
    if header["reset_id"] != phase_info["reset_id"]:
        raise ProfileError(
            "phase_retry_inconsistent",
            "Mux DMA phase retry reset_id disagrees with the phase "
            f"snapshot ({header['reset_id']} != "
            f"{phase_info['reset_id']}); snapshots must not be "
            "mixed",
        )
    if enabled not in (0, 1) or mode != phase_info["mode"]:
        raise ProfileError(
            "corrupt_phase_retry_info",
            f"Mux DMA phase retry comparison_retry_enabled={enabled} "
            f"mode={mode} is inconsistent",
        )
    return {
        "version": version,
        "byte_length": byte_length,
        "page_count": page_count,
        "snapshot_id": snapshot_id,
        "comparison_retry_enabled": enabled,
        "mode": mode,
        "reset_id": header["reset_id"],
    }


def parse_mux_phase_retry_record(data: bytes, info: dict) -> dict:
    """Parse and identity-check the reassembled B1.2 retry table.

    Identities (also checked in C at assembly): requested =
    executed + sum(skipped_*); executed = recovered + unresolved =
    recovered + sum(unresolved_*); executed <= attempts <=
    2*executed; recovered = normal + step0 + one_step; pre/post
    old-only breakdowns sum to their totals.  Cross-record
    identities (post_old_only, ext executed) are checked by the
    caller.  Rates use None for a zero denominator (N/A, never 0).
    """
    if len(data) != MUX_PHASE_RETRY_AGG_BYTES:
        raise ProfileError(
            "corrupt_phase_retry_record",
            f"Mux DMA phase retry aggregate is {len(data)} bytes "
            f"(expected {MUX_PHASE_RETRY_AGG_BYTES})",
        )
    values = struct.unpack_from(
        "<" + "I" * len(MUX_PHASE_RETRY_FIELDS), data, 0
    )
    raw = dict(zip(MUX_PHASE_RETRY_FIELDS, values))
    if raw["version"] != MUX_PHASE_RETRY_AGG_VERSION:
        raise ProfileError(
            "unsupported_phase_retry_version",
            f"Unsupported mux DMA phase retry version: "
            f"{raw['version']} (expected "
            f"{MUX_PHASE_RETRY_AGG_VERSION})",
        )
    if raw["byte_length"] != MUX_PHASE_RETRY_AGG_BYTES or \
            raw["snapshot_id"] != info["snapshot_id"] or \
            raw["comparison_retry_enabled"] != \
            info["comparison_retry_enabled"]:
        raise ProfileError(
            "corrupt_phase_retry_record",
            "Mux DMA phase retry body disagrees with its info",
        )
    masks = [raw[f"valid_mask_{i}"] for i in range(9)]
    fields = {}
    for index, name in enumerate(MUX_PHASE_RETRY_FIELDS):
        observed = masks[index // 32] & (1 << (index % 32))
        fields[name] = raw[name] if observed else None

    def corrupt(message):
        raise ProfileError("corrupt_phase_retry_record", message)

    required = (
        "allow_one_step", "allow_step0_complete",
        "comparison_retry_enabled", "pre_old_only", "post_old_only",
        "requested", "executed", "attempts", "recovered",
        "unresolved", "unexpected_extra", "identities_ok",
    )
    for name in required:
        if fields[name] is None:
            corrupt(f"Mux DMA phase retry {name} is unmeasured")
    if fields["allow_one_step"] not in (0, 1) or \
            fields["allow_step0_complete"] not in (0, 1) or \
            fields["comparison_retry_enabled"] not in (0, 1) or \
            fields["comparison_retry_enabled"] != \
            1 - fields["allow_one_step"]:
        corrupt("Mux DMA phase retry allow flags are inconsistent")
    if fields["identities_ok"] != 1:
        corrupt("Mux DMA phase retry identities_ok is not 1; the "
                "firmware-side identity check failed")
    skipped = sum(fields[f"skipped_{name}"] or 0 for name in (
        "global", "not_reobservable", "stable", "cap",
        "deadline_before_start", "other"))
    unresolved = sum(fields[f"unresolved_{name}"] or 0 for name in (
        "global", "deadline_during", "deadline_next_start",
        "stable_reject", "cap", "other"))
    if fields["requested"] != fields["executed"] + skipped:
        corrupt("Mux DMA phase retry requested != executed + "
                "sum(skipped_*)")
    if fields["executed"] != fields["recovered"] + \
            fields["unresolved"] or \
            fields["unresolved"] != unresolved:
        corrupt("Mux DMA phase retry executed != recovered + "
                "unresolved")
    if not fields["executed"] <= fields["attempts"] <= \
            2 * fields["executed"]:
        corrupt("Mux DMA phase retry attempts outside "
                "[executed, 2*executed]")
    if fields["recovered"] != fields["recovered_normal"] + \
            fields["recovered_step0"] + fields["recovered_one_step"]:
        corrupt("Mux DMA phase retry recovered kinds do not sum")
    for side in ("pre", "post"):
        breakdown = sum(
            fields[f"{side}_old_only_reject_"
                   f"{MUX_PHASE_REJECT_REASON_NAMES[i].lower()}"] or 0
            for i in range(len(MUX_PHASE_REJECT_REASON_NAMES)))
        if breakdown != fields[f"{side}_old_only"]:
            corrupt(f"Mux DMA phase retry {side}_old_only "
                    "breakdown does not sum to its total")
    for prefix in ("first_skipped", "first_unresolved",
                   "first_recovered"):
        valid = fields[f"{prefix}_valid"]
        if valid is None:
            continue
        if valid != 1 or fields[f"{prefix}_half_flag"] not in (0, 1) \
                or not 0 <= fields[f"{prefix}_legacy_count"] <= 3 \
                or not fields[f"{prefix}_legacy_count"] <= \
                fields[f"{prefix}_phase_count"] <= 3 \
                or fields[f"{prefix}_pre_reject_reason"] not in \
                MUX_PHASE_REJECT_REASON_NAMES \
                or fields[f"{prefix}_post_reject_reason"] not in \
                MUX_PHASE_REJECT_REASON_NAMES \
                or fields[f"{prefix}_post_classification"] not in \
                MUX_PHASE_CLASS_NAMES \
                or fields[f"{prefix}_main_cause"] not in \
                MUX_PHASE_RETRY_MAIN_CAUSE_NAMES:
            corrupt(f"Mux DMA phase retry {prefix} block is "
                    "inconsistent")
    # Evidence-internal valid_mask: unobtained decision / extra
    # start / final t1 and unused attempt slots read as null,
    # never as the UINT32_MAX sentinel or zero-filled values.
    for prefix in ("first_skipped", "first_unresolved",
                   "first_recovered"):
        if not fields.get(f"{prefix}_valid"):
            continue
        mask = fields.get(f"{prefix}_valid_mask") or 0
        for name, bit in (("decision_delta_cycles", 10),
                          ("extra_start_delta_cycles", 11),
                          ("final_t1_delta_cycles", 12)):
            if not mask & (1 << bit):
                fields[f"{prefix}_{name}"] = None
        for i in range(3):
            if mask & (1 << (14 + i)):
                continue
            for name in ("t0_delta", "t1_delta", "adc_before",
                         "adc_after", "gpio_before", "gpio_after",
                         "cnt_before", "cnt_after", "odt",
                         "flags_before", "flags_after"):
                fields[f"{prefix}_attempt{i}_{name}"] = None
    fields["execution_rate"] = (
        fields["executed"] / fields["requested"]
        if fields["requested"] else None)
    fields["recovery_rate"] = (
        fields["recovered"] / fields["executed"]
        if fields["executed"] else None)
    return fields


def fetch_mux_phase_retry(device, phase_info: dict,
                          timeout_ms: int = 1000,
                          query_holder: dict | None = None) -> dict:
    """Fetch the B1.2 retry record (ops 12/13) for a phase snapshot.

    One read-only QUERY (reusing the op-10-failure QUERY result
    when the caller passes it in ``query_holder``) decides support:
    no retry feature bit means old firmware -> unsupported, never
    zero counters.  A changed reset_id, a 255 answer to op 12 on
    supporting firmware, an ID mismatch, a missing page or an HID
    failure raises ProfileError with a ``retry`` dict attached so
    the caller keeps the partial JSON and exits nonzero.  The QUERY
    snapshot_id is the normal mux snapshot's and is never compared
    with the phase snapshot id.
    """
    base = {
        "snapshot_id": phase_info["snapshot_id"],
        "snapshot_reset_id": phase_info["reset_id"],
    }
    holder = query_holder if query_holder is not None else {}
    control = holder.get("control")
    if control is None and "error" in holder:
        error = _wrap_query_failure(
            "phase_retry_query_failed",
            "Mux DMA phase retry support QUERY already failed "
            f"({holder['error'].reason}): {holder['error']}; "
            "cannot tell old firmware from a reset-invalidated "
            "snapshot, so the retry record is reported unmeasured",
            holder["error"], phase_info)
        error.retry = {"status": "error", "reason": error.reason,
                       "error": str(error),
                       "failure": error.failure, **base}
        raise error
    if control is None:
        try:
            control = _phase_control(
                device, MUX_OP_QUERY, timeout_ms,
                snapshot_id=phase_info["snapshot_id"],
                reset_id=phase_info["reset_id"])
        except ProfileError as exc:
            error = _wrap_query_failure(
                "phase_retry_query_failed",
                "Mux DMA phase retry support QUERY failed "
                f"({exc.reason}): {exc}; cannot tell old firmware "
                "from a reset-invalidated snapshot, so the retry "
                "record is reported unmeasured",
                exc, phase_info)
            error.retry = {"status": "error", "reason": error.reason,
                           "error": str(error),
                           "failure": error.failure, **base}
            raise error from exc
        holder["control"] = control
    if control["reset_id"] != phase_info["reset_id"]:
        error = ProfileError(
            "phase_snapshot_invalidated_by_reset",
            "Mux DMA phase snapshot was invalidated by a diagnostic "
            "RESET before the retry readout (snapshot reset_id "
            f"{phase_info['reset_id']}, current reset_id "
            f"{control['reset_id']}); the obtained records are kept "
            "and no retry counters were treated as zero",
        )
        error.retry = {
            "status": "error", "reason": error.reason,
            "error": str(error), **base,
            "current_reset_id": control["reset_id"],
        }
        raise error
    if not control["features"] & MUX_FEATURE_PHASE_RETRY:
        return {
            "status": "unsupported",
            "reason": "mux_phase_retry_unsupported",
            "error": "firmware does not support the B1.2 phase "
                     "retry aggregate (QUERY shows no phase-retry "
                     "feature and an unchanged reset_id); no retry "
                     "counters were treated as zero",
            **base,
            "current_reset_id": control["reset_id"],
        }
    try:
        _phase_send(device, MUX_OP_PHASE_RETRY_SNAPSHOT,
                    bytes([MUX_OP_PHASE_RETRY_SNAPSHOT]),
                    snapshot_id=phase_info["snapshot_id"],
                    reset_id=phase_info["reset_id"])
        response = _phase_read(
            device, MUX_OP_PHASE_RETRY_SNAPSHOT, timeout_ms,
            snapshot_id=phase_info["snapshot_id"],
            reset_id=phase_info["reset_id"])
    except ProfileError as exc:
        if not hasattr(exc, "retry"):
            exc.retry = {"status": "error"
                         if _is_hid_failure(exc) else "corrupt",
                         "reason": exc.reason, "error": str(exc),
                         "failure": _attach_failure(exc, "op12"),
                         **base}
        raise
    if response[0] == COMMAND_UNKNOWN:
        error = ProfileError(
            "phase_retry_snapshot_unavailable",
            "Mux DMA phase retry op "
            f"{MUX_OP_PHASE_RETRY_SNAPSHOT} answered "
            f"{COMMAND_UNKNOWN} although the firmware advertises "
            "the retry record and reset_id "
            f"{phase_info['reset_id']} is unchanged; the committed "
            "retry snapshot is unavailable (not attributed to "
            "old firmware)",
        )
        error.retry = {
            "status": "error", "reason": error.reason,
            "error": str(error), **base,
            "current_reset_id": control["reset_id"],
        }
        raise error
    try:
        info = parse_mux_phase_retry_info(response, phase_info)
        pages = []
        for page_index in range(MUX_PHASE_RETRY_AGG_PAGE_COUNT):
            payload = struct.pack(
                "<BHI", MUX_OP_PHASE_RETRY_PAGE, page_index,
                info["snapshot_id"],
            )
            _phase_send(device, MUX_OP_PHASE_RETRY_PAGE, payload,
                        page=page_index,
                        snapshot_id=info["snapshot_id"],
                        reset_id=info["reset_id"])
            header = parse_mux_header(
                _phase_read(device, MUX_OP_PHASE_RETRY_PAGE,
                            timeout_ms, page=page_index,
                            snapshot_id=info["snapshot_id"],
                            reset_id=info["reset_id"])
            )
            if header["op"] != MUX_OP_PHASE_RETRY_PAGE:
                raise ProfileError(
                    "op_mismatch",
                    f"Mux DMA op mismatch: got {header['op']} "
                    f"(expected {MUX_OP_PHASE_RETRY_PAGE})",
                )
            if header["reset_id"] != info["reset_id"]:
                raise ProfileError(
                    "phase_retry_reset_id_mismatch",
                    f"Mux DMA phase retry page {page_index} belongs "
                    f"to reset_id {header['reset_id']} (expected "
                    f"{info['reset_id']}); pages from different "
                    "snapshots must not be mixed",
                )
            if header["snapshot_id"] != info["snapshot_id"]:
                raise ProfileError(
                    "phase_retry_snapshot_id_mismatch",
                    f"Mux DMA phase retry page {page_index} belongs "
                    f"to snapshot {header['snapshot_id']} (expected "
                    f"{info['snapshot_id']}); pages from different "
                    "snapshots must not be mixed",
                )
            if header["page_count"] != MUX_PHASE_RETRY_AGG_PAGE_COUNT \
                    or header["page_index"] != page_index:
                raise ProfileError(
                    "page_missing",
                    f"Mux DMA phase retry page missing/out of "
                    f"order: requested {page_index}, got "
                    f"{header['page_index']} of "
                    f"{header['page_count']}",
                )
            expected_bytes = min(
                MUX_PAGE_DATA_SIZE,
                MUX_PHASE_RETRY_AGG_BYTES
                - page_index * MUX_PAGE_DATA_SIZE,
            )
            if header["data_bytes"] != expected_bytes:
                raise ProfileError(
                    "page_short",
                    f"Mux DMA phase retry page {page_index} has "
                    f"{header['data_bytes']} data bytes (expected "
                    f"{expected_bytes})",
                )
            pages.append(header["data"])
        record = parse_mux_phase_retry_record(b"".join(pages), info)
    except ProfileError as exc:
        if not hasattr(exc, "retry"):
            # HID disconnect: status=error, retry.info kept, no
            # fabricated retry.record.
            exc.retry = {"status": "error"
                         if _is_hid_failure(exc) else "corrupt",
                         "reason": exc.reason, "error": str(exc),
                         "failure": _attach_failure(exc, "op13"),
                         **base}
            if "info" in locals():
                exc.retry["info"] = info
        raise
    return {"status": "ok", "info": info, "record": record}


def _mux_phase_retry_cross_check(result: dict):
    """Retry record must be the same generation as normal/ext.

    Same snapshot_id/reset_id, post_old_only equals the normal
    old_only_accept, and the extension additional-observation
    executed count reconciles as executed + unexpected_extra.
    Old-only ppm rates are derived here (None when the comparison
    denominator is zero).
    """
    info, record = result["info"], result["record"]
    retry_info = result["retry"]["info"]
    retry = result["retry"]["record"]
    if retry_info["snapshot_id"] != info["snapshot_id"] or \
            retry_info["reset_id"] != info["reset_id"] or \
            retry["allow_one_step"] != info["allow_one_step"]:
        raise ProfileError(
            "phase_retry_inconsistent",
            "Mux DMA phase retry snapshot/reset/allow disagrees "
            "with the normal record; records from different "
            "generations must not be mixed",
        )
    if retry["comparison_retry_enabled"] and \
            record.get("old_only_accept") is not None and \
            retry["post_old_only"] != record["old_only_accept"]:
        raise ProfileError(
            "phase_retry_inconsistent",
            f"Mux DMA phase post_old_only={retry['post_old_only']} "
            f"but normal old_only_accept="
            f"{record['old_only_accept']} under snapshot_id "
            f"{info['snapshot_id']}",
        )
    ext = result.get("ext") or {}
    if ext.get("status") == "ok":
        ext_executed = ext["record"].get(
            "additional_observation_executed")
        if ext_executed is not None and ext_executed != \
                retry["executed"] + retry["unexpected_extra"]:
            raise ProfileError(
                "phase_retry_inconsistent",
                "Mux DMA phase ext additional_observation_executed="
                f"{ext_executed} but retry executed + "
                f"unexpected_extra = {retry['executed']} + "
                f"{retry['unexpected_extra']}",
            )
    total = record.get("total_comparisons") or 0
    retry["pre_old_only_ppm"] = (
        1_000_000 * retry["pre_old_only"] / total if total else None)
    retry["post_old_only_ppm"] = (
        1_000_000 * retry["post_old_only"] / total if total else None)


def parse_mux_phase_b13_info(response: bytes, phase_info: dict) -> dict:
    """Parse a PHASE_B13_SNAPSHOT response (op 14)."""
    header = parse_mux_header(response)
    if header["op"] != MUX_OP_PHASE_B13_SNAPSHOT:
        raise ProfileError(
            "op_mismatch",
            f"Mux DMA op mismatch: got {header['op']} "
            f"(expected {MUX_OP_PHASE_B13_SNAPSHOT})",
        )
    if header["data_bytes"] != MUX_PHASE_INFO_BYTES:
        raise ProfileError(
            "unsupported_phase_b13_layout",
            f"Mux DMA phase B1.3 info data is "
            f"{header['data_bytes']} bytes "
            f"(expected {MUX_PHASE_INFO_BYTES})",
        )
    version, byte_length, page_count, snapshot_id, enabled, mode = \
        struct.unpack_from("<IIIIII", header["data"], 0)
    if version != MUX_PHASE_B13_AGG_VERSION:
        raise ProfileError(
            "unsupported_phase_b13_version",
            f"Unsupported mux DMA phase B1.3 version: {version} "
            f"(expected {MUX_PHASE_B13_AGG_VERSION})",
        )
    if byte_length != MUX_PHASE_B13_AGG_BYTES or \
            page_count != MUX_PHASE_B13_AGG_PAGE_COUNT or \
            header["page_count"] != MUX_PHASE_B13_AGG_PAGE_COUNT:
        raise ProfileError(
            "unsupported_phase_b13_layout",
            f"Unsupported mux DMA phase B1.3 layout: "
            f"byte_length={byte_length} page_count={page_count} "
            f"(expected {MUX_PHASE_B13_AGG_BYTES} bytes, "
            f"{MUX_PHASE_B13_AGG_PAGE_COUNT} pages)",
        )
    if snapshot_id != header["snapshot_id"] or snapshot_id == 0 or \
            snapshot_id != phase_info["snapshot_id"]:
        raise ProfileError(
            "corrupt_phase_b13_info",
            "Mux DMA phase B1.3 snapshot_id disagrees with the "
            f"phase snapshot ({snapshot_id} != "
            f"{phase_info['snapshot_id']}); snapshots must not be "
            "mixed",
        )
    if header["reset_id"] != phase_info["reset_id"]:
        raise ProfileError(
            "phase_b13_inconsistent",
            "Mux DMA phase B1.3 reset_id disagrees with the phase "
            f"snapshot ({header['reset_id']} != "
            f"{phase_info['reset_id']}); snapshots must not be "
            "mixed",
        )
    if enabled not in (0, 1) or mode != phase_info["mode"]:
        raise ProfileError(
            "corrupt_phase_b13_info",
            f"Mux DMA phase B1.3 profile_enabled={enabled} "
            f"mode={mode} is inconsistent",
        )
    return {
        "version": version,
        "byte_length": byte_length,
        "page_count": page_count,
        "snapshot_id": snapshot_id,
        "profile_enabled": enabled,
        "mode": mode,
        "reset_id": header["reset_id"],
    }


def parse_mux_phase_b13_record(data: bytes, info: dict) -> dict:
    """Parse and consistency-check the reassembled B1.3 table.

    Segment averages and follow rates are derived here (None for a
    zero denominator, never 0).  Unmeasured fields (segment data
    in the normal build, follow maxima before any follow, absent
    first-fault block) stay None.
    """
    if len(data) != MUX_PHASE_B13_AGG_BYTES:
        raise ProfileError(
            "corrupt_phase_b13_record",
            f"Mux DMA phase B1.3 aggregate is {len(data)} bytes "
            f"(expected {MUX_PHASE_B13_AGG_BYTES})",
        )
    values = struct.unpack_from(
        "<" + "I" * len(MUX_PHASE_B13_FIELDS), data, 0
    )
    raw = dict(zip(MUX_PHASE_B13_FIELDS, values))
    if raw["version"] != MUX_PHASE_B13_AGG_VERSION:
        raise ProfileError(
            "unsupported_phase_b13_version",
            f"Unsupported mux DMA phase B1.3 version: "
            f"{raw['version']} (expected "
            f"{MUX_PHASE_B13_AGG_VERSION})",
        )
    if raw["byte_length"] != MUX_PHASE_B13_AGG_BYTES or \
            raw["snapshot_id"] != info["snapshot_id"] or \
            raw["profile_enabled"] != info["profile_enabled"]:
        raise ProfileError(
            "corrupt_phase_b13_record",
            "Mux DMA phase B1.3 body disagrees with its info",
        )
    masks = [raw[f"valid_mask_{i}"] for i in range(4)]
    fields = {}
    for index, name in enumerate(MUX_PHASE_B13_FIELDS):
        observed = masks[index // 32] & (1 << (index % 32))
        fields[name] = raw[name] if observed else None

    def corrupt(message):
        raise ProfileError("corrupt_phase_b13_record", message)

    for name in ("profile_enabled", "allow_one_step",
                 "allow_step0_complete", "comparison_retry_enabled",
                 "retry_follow_count", "retry_follow_fault_count",
                 "retry_follow_gpio_range", "retry_follow_adc_range",
                 "retry_follow_order"):
        if fields[name] is None:
            corrupt(f"Mux DMA phase B1.3 {name} is unmeasured")
    if fields["profile_enabled"] not in (0, 1) or \
            fields["allow_one_step"] not in (0, 1) or \
            fields["allow_step0_complete"] not in (0, 1) or \
            fields["comparison_retry_enabled"] not in (0, 1) or \
            fields["comparison_retry_enabled"] != \
            1 - fields["allow_one_step"]:
        corrupt("Mux DMA phase B1.3 allow/profile flags are "
                "inconsistent")
    if fields["retry_follow_fault_count"] > \
            fields["retry_follow_count"]:
        corrupt("Mux DMA phase B1.3 follow faults exceed follows")
    for name in ("retry_follow_gpio_range", "retry_follow_adc_range",
                 "retry_follow_order"):
        if fields[name] > fields["retry_follow_fault_count"]:
            corrupt(f"Mux DMA phase B1.3 {name} exceeds follow "
                    "faults")
    if fields["retry_follow_count"] == 0:
        for name in ("retry_follow_interval_max_cycles",
                     "retry_follow_prev_isr_max_cycles",
                     "retry_follow_entry_to_gpio_max_cycles"):
            if fields[name] is not None:
                corrupt(f"Mux DMA phase B1.3 {name} measured "
                        "without any follow")
    # Segments: measured only in the profile build.  A segment
    # that never executed keeps count/max/cumulative null; the
    # at-max-ISR value is null when the segment did not run in
    # the maximum ISR.  Cumulative is a 64-bit lo/hi pair.
    if not fields["profile_enabled"]:
        for segment in MUX_PROFILE_SEGMENT_NAMES:
            if fields[f"segment_{segment}_count"] is not None:
                corrupt("Mux DMA phase B1.3 segment data present "
                        "although profile_enabled=0")
        if fields["profile_isr_count"] is not None:
            corrupt("Mux DMA phase B1.3 profile counts present "
                    "although profile_enabled=0")
    for segment in MUX_PROFILE_SEGMENT_NAMES:
        count = fields[f"segment_{segment}_count"]
        cumulative = None
        if count is not None:
            if count == 0 or \
                    fields[f"segment_{segment}_max_cycles"] is None or \
                    fields[f"segment_{segment}_cumulative_lo"] \
                    is None or \
                    fields[f"segment_{segment}_cumulative_hi"] \
                    is None:
                corrupt(f"Mux DMA phase B1.3 segment {segment} "
                        "is inconsistent")
            cumulative = (
                fields[f"segment_{segment}_cumulative_lo"]
                | (fields[f"segment_{segment}_cumulative_hi"] << 32))
            if cumulative < fields[f"segment_{segment}_max_cycles"]:
                corrupt(f"Mux DMA phase B1.3 segment {segment} "
                        "cumulative below its maximum")
        fields[f"segment_{segment}_cumulative_cycles"] = cumulative
        fields[f"segment_{segment}_average_cycles"] = (
            cumulative / count if count else None)
    # Fix1 F1 anomaly count from the spare valid_mask_3 bits.
    if fields["profile_enabled"] and masks[3] & (1 << 15):
        fields["profile_anomaly_count"] = (masks[3] >> 16) & 0xFFFF
    else:
        fields["profile_anomaly_count"] = None
    if fields["profile_enabled"] and \
            fields["profile_isr_count"]:
        if fields["profile_max_isr_total_cycles"] is None:
            corrupt("Mux DMA phase B1.3 profile maximum total "
                    "is unmeasured")
        at_max = [
            fields[f"segment_{segment}_at_max_isr_cycles"]
            for segment in MUX_PROFILE_SEGMENT_NAMES
        ]
        if sum(v for v in at_max if v is not None) != \
                fields["profile_max_isr_total_cycles"]:
            corrupt("Mux DMA phase B1.3 at-max-ISR segments do "
                    "not sum to the maximum ISR total "
                    "(segment overlap or missing segment)")
    # First follow-fault pair block: internal valid_mask marks
    # obtained fields; the rest read as null.
    if fields.get("first_follow_fault_valid") is not None:
        if fields["first_follow_fault_valid"] != 1:
            corrupt("Mux DMA phase B1.3 first follow fault block "
                    "valid flag is not 1")
        mask = fields.get("first_follow_fault_valid_mask") or 0
        for bit, name in enumerate(MUX_PHASE_B13_FOLLOW_BLOCK_FIELDS):
            if not mask & (1 << bit):
                fields[f"first_follow_fault_{name}"] = None
        if fields["retry_follow_fault_count"] == 0:
            corrupt("Mux DMA phase B1.3 first follow fault block "
                    "present without follow faults")
    fields["retry_follow_fault_rate"] = (
        fields["retry_follow_fault_count"]
        / fields["retry_follow_count"]
        if fields["retry_follow_count"] else None)
    return fields


def fetch_mux_phase_b13(device, phase_info: dict,
                        timeout_ms: int = 1000,
                        query_holder: dict | None = None) -> dict:
    """Fetch the B1.3 profile + retry-follow record (ops 14/15).

    Same support/generation rules as the retry record: one
    read-only QUERY (reused via ``query_holder``) decides support;
    no B1.3 feature bit means old firmware -> unsupported, never
    zero counters.  A changed reset_id, a 255 answer to op 14 on
    supporting firmware, an ID mismatch, a missing page or an HID
    failure raises ProfileError with a ``b13`` dict attached so
    the caller keeps the partial JSON and exits nonzero.
    """
    base = {
        "snapshot_id": phase_info["snapshot_id"],
        "snapshot_reset_id": phase_info["reset_id"],
    }
    holder = query_holder if query_holder is not None else {}
    control = holder.get("control")
    if control is None and "error" in holder:
        error = _wrap_query_failure(
            "phase_b13_query_failed",
            "Mux DMA phase B1.3 support QUERY already failed "
            f"({holder['error'].reason}): {holder['error']}; "
            "cannot tell old firmware from a reset-invalidated "
            "snapshot, so the B1.3 record is reported unmeasured",
            holder["error"], phase_info)
        error.b13 = {"status": "error", "reason": error.reason,
                     "error": str(error),
                     "failure": error.failure, **base}
        raise error
    if control is None:
        try:
            control = _phase_control(
                device, MUX_OP_QUERY, timeout_ms,
                snapshot_id=phase_info["snapshot_id"],
                reset_id=phase_info["reset_id"])
        except ProfileError as exc:
            error = _wrap_query_failure(
                "phase_b13_query_failed",
                "Mux DMA phase B1.3 support QUERY failed "
                f"({exc.reason}): {exc}; cannot tell old firmware "
                "from a reset-invalidated snapshot, so the B1.3 "
                "record is reported unmeasured",
                exc, phase_info)
            error.b13 = {"status": "error", "reason": error.reason,
                         "error": str(error),
                         "failure": error.failure, **base}
            raise error from exc
        holder["control"] = control
    if control["reset_id"] != phase_info["reset_id"]:
        error = ProfileError(
            "phase_snapshot_invalidated_by_reset",
            "Mux DMA phase snapshot was invalidated by a diagnostic "
            "RESET before the B1.3 readout (snapshot reset_id "
            f"{phase_info['reset_id']}, current reset_id "
            f"{control['reset_id']}); the obtained records are kept "
            "and no B1.3 counters were treated as zero",
        )
        error.b13 = {
            "status": "error", "reason": error.reason,
            "error": str(error), **base,
            "current_reset_id": control["reset_id"],
        }
        raise error
    if not control["features"] & MUX_FEATURE_PHASE_B13:
        return {
            "status": "unsupported",
            "reason": "mux_phase_b13_unsupported",
            "error": "firmware does not support the B1.3 phase "
                     "profile/retry-follow aggregate (QUERY shows "
                     "no phase-B1.3 feature and an unchanged "
                     "reset_id); no B1.3 counters were treated "
                     "as zero",
            **base,
            "current_reset_id": control["reset_id"],
        }
    try:
        _phase_send(device, MUX_OP_PHASE_B13_SNAPSHOT,
                    bytes([MUX_OP_PHASE_B13_SNAPSHOT]),
                    snapshot_id=phase_info["snapshot_id"],
                    reset_id=phase_info["reset_id"])
        response = _phase_read(
            device, MUX_OP_PHASE_B13_SNAPSHOT, timeout_ms,
            snapshot_id=phase_info["snapshot_id"],
            reset_id=phase_info["reset_id"])
    except ProfileError as exc:
        if not hasattr(exc, "b13"):
            exc.b13 = {"status": "error"
                       if _is_hid_failure(exc) else "corrupt",
                       "reason": exc.reason, "error": str(exc),
                       "failure": _attach_failure(exc, "op14"),
                       **base}
        raise
    if response[0] == COMMAND_UNKNOWN:
        error = ProfileError(
            "phase_b13_snapshot_unavailable",
            "Mux DMA phase B1.3 op "
            f"{MUX_OP_PHASE_B13_SNAPSHOT} answered "
            f"{COMMAND_UNKNOWN} although the firmware advertises "
            "the B1.3 record and reset_id "
            f"{phase_info['reset_id']} is unchanged; the committed "
            "B1.3 snapshot is unavailable (not attributed to "
            "old firmware)",
        )
        error.b13 = {
            "status": "error", "reason": error.reason,
            "error": str(error), **base,
            "current_reset_id": control["reset_id"],
        }
        raise error
    try:
        info = parse_mux_phase_b13_info(response, phase_info)
        pages = []
        for page_index in range(MUX_PHASE_B13_AGG_PAGE_COUNT):
            payload = struct.pack(
                "<BHI", MUX_OP_PHASE_B13_PAGE, page_index,
                info["snapshot_id"],
            )
            _phase_send(device, MUX_OP_PHASE_B13_PAGE, payload,
                        page=page_index,
                        snapshot_id=info["snapshot_id"],
                        reset_id=info["reset_id"])
            header = parse_mux_header(
                _phase_read(device, MUX_OP_PHASE_B13_PAGE,
                            timeout_ms, page=page_index,
                            snapshot_id=info["snapshot_id"],
                            reset_id=info["reset_id"])
            )
            if header["op"] != MUX_OP_PHASE_B13_PAGE:
                raise ProfileError(
                    "op_mismatch",
                    f"Mux DMA op mismatch: got {header['op']} "
                    f"(expected {MUX_OP_PHASE_B13_PAGE})",
                )
            if header["reset_id"] != info["reset_id"]:
                raise ProfileError(
                    "phase_b13_reset_id_mismatch",
                    f"Mux DMA phase B1.3 page {page_index} belongs "
                    f"to reset_id {header['reset_id']} (expected "
                    f"{info['reset_id']}); pages from different "
                    "snapshots must not be mixed",
                )
            if header["snapshot_id"] != info["snapshot_id"]:
                raise ProfileError(
                    "phase_b13_snapshot_id_mismatch",
                    f"Mux DMA phase B1.3 page {page_index} belongs "
                    f"to snapshot {header['snapshot_id']} (expected "
                    f"{info['snapshot_id']}); pages from different "
                    "snapshots must not be mixed",
                )
            if header["page_count"] != MUX_PHASE_B13_AGG_PAGE_COUNT \
                    or header["page_index"] != page_index:
                raise ProfileError(
                    "page_missing",
                    f"Mux DMA phase B1.3 page missing/out of "
                    f"order: requested {page_index}, got "
                    f"{header['page_index']} of "
                    f"{header['page_count']}",
                )
            expected_bytes = min(
                MUX_PAGE_DATA_SIZE,
                MUX_PHASE_B13_AGG_BYTES
                - page_index * MUX_PAGE_DATA_SIZE,
            )
            if header["data_bytes"] != expected_bytes:
                raise ProfileError(
                    "page_short",
                    f"Mux DMA phase B1.3 page {page_index} has "
                    f"{header['data_bytes']} data bytes (expected "
                    f"{expected_bytes})",
                )
            pages.append(header["data"])
        record = parse_mux_phase_b13_record(b"".join(pages), info)
    except ProfileError as exc:
        if not hasattr(exc, "b13"):
            exc.b13 = {"status": "error"
                       if _is_hid_failure(exc) else "corrupt",
                       "reason": exc.reason, "error": str(exc),
                       "failure": _attach_failure(exc, "op15"),
                       **base}
            if "info" in locals():
                exc.b13["info"] = info
        raise
    return {"status": "ok", "info": info, "record": record}


def _mux_phase_b13_cross_check(result: dict):
    """B1.3 record must be the same generation as normal/retry."""
    info = result["info"]
    b13_info = result["b13"]["info"]
    b13 = result["b13"]["record"]
    if b13_info["snapshot_id"] != info["snapshot_id"] or \
            b13_info["reset_id"] != info["reset_id"] or \
            b13["allow_one_step"] != info["allow_one_step"]:
        raise ProfileError(
            "phase_b13_inconsistent",
            "Mux DMA phase B1.3 snapshot/reset/allow disagrees "
            "with the normal record; records from different "
            "generations must not be mixed",
        )
    retry = result.get("retry") or {}
    if retry.get("status") == "ok":
        # Fix1 F4: the firmware arms retry-follow for every
        # executed extra observation, including unexpected_extra
        # (which stays an investigation target, never merged
        # into executed), so the bound is executed +
        # unexpected_extra.  Unmeasured values (None) are never
        # treated as zero: the check is then unobservable and
        # skipped, without weakening required-field corruption
        # checks elsewhere.  Equality is not required (RESET /
        # serial change / no next ISR can lower the follow
        # count).
        executed = retry["record"].get("executed")
        unexpected_extra = retry["record"].get("unexpected_extra")
        follow_count = b13.get("retry_follow_count")
        if executed is not None and unexpected_extra is not None \
                and follow_count is not None:
            actual_extra = executed + unexpected_extra
            if follow_count > actual_extra:
                raise ProfileError(
                    "phase_b13_inconsistent",
                    "Mux DMA phase B1.3 retry_follow_count="
                    f"{follow_count} exceeds retry "
                    f"executed={executed} + "
                    f"unexpected_extra={unexpected_extra} under "
                    f"snapshot_id {info['snapshot_id']}",
                )


def parse_mux_phase_diag1_info(response: bytes, phase_info: dict) -> dict:
    """Parse a PHASE_DIAG1_SNAPSHOT response (op 16, D01 only)."""
    header = parse_mux_header(response)
    if header["op"] != MUX_OP_PHASE_DIAG1_SNAPSHOT:
        raise ProfileError(
            "op_mismatch",
            f"Mux DMA op mismatch: got {header['op']} "
            f"(expected {MUX_OP_PHASE_DIAG1_SNAPSHOT})",
        )
    if header["data_bytes"] != MUX_PHASE_INFO_BYTES:
        raise ProfileError(
            "unsupported_phase_diag1_layout",
            f"Mux DMA phase Diag1 info data is "
            f"{header['data_bytes']} bytes "
            f"(expected {MUX_PHASE_INFO_BYTES})",
        )
    version, byte_length, page_count, snapshot_id, enabled, mode = \
        struct.unpack_from("<IIIIII", header["data"], 0)
    layout = MUX_PHASE_DIAG1_LAYOUTS.get(version)
    if layout is None:
        raise ProfileError(
            "unsupported_phase_diag1_version",
            f"Unsupported mux DMA phase Diag1 version: {version} "
            f"(supported: {sorted(MUX_PHASE_DIAG1_LAYOUTS)})",
        )
    if byte_length != layout[1] or page_count != layout[2] or \
            header["page_count"] != layout[2]:
        raise ProfileError(
            "unsupported_phase_diag1_layout",
            f"Unsupported mux DMA phase Diag1 v{version} layout: "
            f"byte_length={byte_length} page_count={page_count} "
            f"(expected {layout[1]} bytes, {layout[2]} pages)",
        )
    if snapshot_id != header["snapshot_id"] or snapshot_id == 0 or \
            snapshot_id != phase_info["snapshot_id"]:
        raise ProfileError(
            "corrupt_phase_diag1_info",
            "Mux DMA phase Diag1 snapshot_id disagrees with the "
            f"phase snapshot ({snapshot_id} != "
            f"{phase_info['snapshot_id']}); snapshots must not be "
            "mixed",
        )
    if header["reset_id"] != phase_info["reset_id"]:
        raise ProfileError(
            "phase_diag1_inconsistent",
            "Mux DMA phase Diag1 reset_id disagrees with the phase "
            f"snapshot ({header['reset_id']} != "
            f"{phase_info['reset_id']}); snapshots must not be "
            "mixed",
        )
    if enabled != 1 or mode != phase_info["mode"]:
        raise ProfileError(
            "corrupt_phase_diag1_info",
            f"Mux DMA phase Diag1 diag_enabled={enabled} "
            f"mode={mode} is inconsistent",
        )
    return {
        "version": version,
        "byte_length": byte_length,
        "page_count": page_count,
        "snapshot_id": snapshot_id,
        "diag_enabled": enabled,
        "mode": mode,
        "reset_id": header["reset_id"],
    }


def parse_mux_phase_diag1_record(data: bytes, info: dict) -> dict:
    """Parse and consistency-check the reassembled Diag1 table.

    v1 and v2 layouts are both read (info version selects);
    unknown versions are explicitly unsupported.  Unmeasured /
    not-occurred fields stay None (valid masks); a measured
    zero stays 0.  Host residuals are None -- never clamped --
    when invalid; v1 has no u2, so its occupied residual is
    None (v1_no_log_end), never u1-substituted.
    """
    version = info.get("version")
    layout = MUX_PHASE_DIAG1_LAYOUTS.get(version)
    if layout is None:
        if len(data) >= 4:
            version = struct.unpack_from("<I", data, 0)[0]
            layout = MUX_PHASE_DIAG1_LAYOUTS.get(version)
        if layout is None:
            raise ProfileError(
                "unsupported_phase_diag1_version",
                f"Unsupported mux DMA phase Diag1 version: "
                f"{version} (supported: "
                f"{sorted(MUX_PHASE_DIAG1_LAYOUTS)})",
            )
    (field_names, byte_length, _pages, mask_words,
     evidence_header_fields, evidence_usb_fields) = layout
    if len(data) != byte_length:
        raise ProfileError(
            "corrupt_phase_diag1_record",
            f"Mux DMA phase Diag1 v{version} aggregate is "
            f"{len(data)} bytes (expected {byte_length})",
        )
    values = struct.unpack_from("<" + "I" * len(field_names), data, 0)
    raw = dict(zip(field_names, values))
    if raw["version"] != version:
        raise ProfileError(
            "unsupported_phase_diag1_version",
            f"Unsupported mux DMA phase Diag1 version: "
            f"{raw['version']} (info says {version})",
        )
    if raw["byte_length"] != byte_length or \
            raw["snapshot_id"] != info["snapshot_id"]:
        raise ProfileError(
            "corrupt_phase_diag1_record",
            "Mux DMA phase Diag1 body disagrees with its info",
        )
    masks = [raw[f"valid_mask_{i}"] for i in range(mask_words)]
    # Tail segments with their own mask words: v4 tail at
    # the 1222-field prefix end, v5 tail after it.
    tail_segments = []
    if version >= 4:
        v4_start = len(MUX_PHASE_DIAG1_V3_FIELDS)
        tail_segments.append(
            (v4_start, len(MUX_PHASE_DIAG1_V4_TAIL_FIELDS),
             [raw[field_names[v4_start + i]] for i in range(3)]))
    if version >= 5:
        v5_start = len(MUX_PHASE_DIAG1_V4_FIELDS)
        tail_segments.append(
            (v5_start, len(MUX_PHASE_DIAG1_V5_TAIL_FIELDS),
             [raw[field_names[v5_start + i]] for i in range(4)]))
    if version >= 6:
        v6_start = len(MUX_PHASE_DIAG1_V5_FIELDS)
        tail_segments.append(
            (v6_start, len(MUX_PHASE_DIAG1_V6_TAIL_FIELDS),
             [raw[field_names[v6_start + i]] for i in range(9)]))
    tail_masks = tail_segments[0][2] if tail_segments else []
    fields = {}
    for index, name in enumerate(field_names):
        observed = None
        for seg_start, seg_len, seg_masks in tail_segments:
            if seg_start <= index < seg_start + seg_len:
                offset = index - seg_start
                observed = seg_masks[offset // 32] & \
                    (1 << (offset % 32))
                break
        if observed is None:
            observed = masks[index // 32] & (1 << (index % 32))
        fields[name] = raw[name] if observed else None
    fields["diag1_version"] = version

    def corrupt(message):
        raise ProfileError("corrupt_phase_diag1_record", message)

    def count_le(a, b):
        # v5 counters wrap through 0 together; a subcount
        # is within the total when the modular distance
        # from a to b is < 2^31 (comparable-distance limit).
        if a <= b:
            return True
        return version >= 5 and \
            (b - a) & 0xFFFFFFFF < 0x80000000

    required = (
        "diag_enabled", "allow_one_step", "allow_step0_complete",
        "profile_enabled", "reset_id", "start_serial", "c1_active",
        "c1_start_count", "c1_end_count", "otghs_clock_enabled",
        "gint_read_enabled", "mount_count", "suspend_count",
        "resume_count", "transition_total", "transition_overwritten",
        "adc_isr_count", "usb_events_overlapping",
        "adc_isr_with_usb", "adc_isr_unknown", "missing_event_count",
        "incomplete_event_count", "generation_mismatch_count",
        "ring_overwrite_count", "read_race_count", "t0_over_count",
        "usb_log_max_cycles", "ring_latest_seq", "ring_consumed_seq",
    )
    for name in required:
        if fields[name] is None:
            corrupt(f"Mux DMA phase Diag1 {name} is unmeasured")
    if version >= 2:
        for name in (
                "contradiction_event_count",
                "contradiction_adc_isr_count",
                "t0_raw_overlap_isr_count",
                "t0_raw_overlap_event_count",
                "unresolved_deadline_next_start_count",
                "segment_unknown_count",
                "adc_timing_invalid_count",
                "adc_inclusive_over_period_count",
                "adc_retry_count",
                "adc_retry_inclusive_over_period_count",
                "current_config_start_serial",
                "current_config_reset_id", "current_config_valid"):
            if fields[name] is None:
                corrupt(f"Mux DMA phase Diag1 {name} is "
                        "unmeasured")
    v4_unclassified = 0
    v4_prio_unknown = 0
    if version >= 4:
        # Main masks cover only the 1222-field v3 prefix;
        # spare bits and tail-mask spare bits must be zero.
        if masks[-1] >> 6:
            corrupt("Mux DMA phase Diag1 v4 main valid-mask "
                    "spare bits are set")
        if tail_masks[2] >> 7 or not tail_masks[0] & 0x7 == 0x7:
            corrupt("Mux DMA phase Diag1 v4 tail valid-mask "
                    "is inconsistent")
        tail_required = (
            "deferred_queue_capacity", "deferred_per_call_max",
            "deferred_budget_cycles", "deferred_enqueued_count",
            "deferred_processed_count", "deferred_pending_count",
            "deferred_dropped_count",
            "deferred_pool_incomplete_count",
            "deferred_expired_count", "deferred_cutoff_count",
            "deferred_cutoff_start_seq", "deferred_fast_no_count",
            "deferred_prio_unknown_count",
            "deferred_queue_max_depth",
            "deferred_processed_through_seq",
            "deferred_final_adc_seq", "deferred_calls",
            "deferred_budget_exhausted_count",
            "deferred_max_cycles", "deferred_last_cycles",
            "deferred_total_lo", "deferred_total_hi",
            "deferred_max_residence_cycles",
            "deferred_max_residence_seq_diff",
            "deferred_capture_max_cycles",
            "deferred_capture_last_cycles",
        )
        for name in tail_required:
            if fields[name] is None:
                corrupt(f"Mux DMA phase Diag1 v4 {name} is "
                        "unmeasured")
        if (fields["deferred_queue_capacity"],
                fields["deferred_per_call_max"],
                fields["deferred_budget_cycles"]) != (8, 2, 8000):
            corrupt("Mux DMA phase Diag1 v4 deferred capacity / "
                    "per-call cap / budget is inconsistent")
        enqueued = fields["deferred_enqueued_count"]
        processed = fields["deferred_processed_count"]
        pending = fields["deferred_pending_count"]
        dropped = fields["deferred_dropped_count"]
        expired = fields["deferred_expired_count"]
        cutoff = fields["deferred_cutoff_count"]
        fast_no = fields["deferred_fast_no_count"]
        v4_prio_unknown = fields["deferred_prio_unknown_count"]
        v4_unclassified = pending + dropped + cutoff + expired
        if enqueued != (processed + pending + expired) \
                & 0xFFFFFFFF:
            corrupt("Mux DMA phase Diag1 v4 enqueued != "
                    "processed + pending + expired")
        if fields["adc_isr_count"] != (fast_no + v4_prio_unknown
                                        + cutoff + dropped
                                        + enqueued) & 0xFFFFFFFF:
            corrupt("Mux DMA phase Diag1 v4 disposition counts "
                    "do not sum to the ADC ISR count")
        if fields["deferred_final_adc_seq"] != \
                fields["adc_isr_count"]:
            corrupt("Mux DMA phase Diag1 v4 final ADC seq "
                    "disagrees with the ADC ISR count")
        # Fix7 F7-3: processed-through / cutoff-start /
        # first-HT seqs are long-retained records.  v4 keeps
        # its pre-rollover ordering (seq 0 reserved, seq <=
        # final, no half-turn limit); v5+ wraps through 0,
        # so 32 bits alone cannot order them -- the valid
        # flag / counts / generation at save time are the
        # verification, and the distance is reported modulo
        # 2^32 with full-turn ambiguity explicit in JSON.
        if version < 5 and processed > 0 and (
                fields["deferred_processed_through_seq"] == 0 or
                fields["deferred_processed_through_seq"] >
                fields["deferred_final_adc_seq"]):
            corrupt("Mux DMA phase Diag1 v4 processed-through "
                    "seq exceeds the final ADC seq")
        if fields["deferred_queue_max_depth"] > 8 or pending > 10:
            corrupt("Mux DMA phase Diag1 v4 queue depth / "
                    "pending count exceeds capacity")
        if cutoff > 0 and version < 5 and \
                (fields["deferred_cutoff_start_seq"] == 0 or
                 fields["deferred_cutoff_start_seq"] >
                 fields["deferred_final_adc_seq"]):
            corrupt("Mux DMA phase Diag1 v4 cutoff start seq "
                    "is inconsistent")
        fields["deferred_total_cycles"] = (
            fields["deferred_total_lo"]
            | (fields["deferred_total_hi"] << 32))
        if fields["deferred_max_cycles"] < \
                fields["deferred_last_cycles"] or \
                fields["deferred_total_cycles"] < \
                fields["deferred_max_cycles"] or \
                fields["deferred_budget_exhausted_count"] > \
                fields["deferred_calls"] or \
                (processed > 0 and fields["deferred_calls"] == 0):
            corrupt("Mux DMA phase Diag1 v4 deferred time / "
                    "call counts are inconsistent")
        if fields["deferred_capture_max_cycles"] < \
                fields["deferred_capture_last_cycles"]:
            corrupt("Mux DMA phase Diag1 v4 capture max/last "
                    "is inconsistent")
        if fields["adc_finalize_max_cycles"] is not None and \
                (fields["adc_finalize_max_cycles"] !=
                 fields["deferred_capture_max_cycles"] or
                 fields["adc_finalize_last_cycles"] !=
                 fields["deferred_capture_last_cycles"]):
            corrupt("Mux DMA phase Diag1 v4 capture time "
                    "disagrees with the prefix finalize fields")
        # First-HT dedicated section.
        if fields["first_ht_valid"] is None:
            if any(fields[f"first_ht_{n}"] is not None for n in (
                    "adc_seq", "reset_id", "start_serial",
                    "entry_cycle", "first_t0_cycle", "exit_cycle",
                    "t0_cycles", "core_cycles", "post_core_cycles",
                    "inclusive_cycles", "outcome", "route",
                    "usb_class", "capture_cycles",
                    "deferred_cycles", "reason_mask", "processed",
                    "period_n", "compare_k", "requested_delay_us",
                    "prev_good_inclusive_cycles")):
                corrupt("Mux DMA phase Diag1 v4 first-HT fields "
                        "present without a first HT")
        else:
            if fields["first_ht_valid"] != 1:
                corrupt("Mux DMA phase Diag1 v4 first-HT valid "
                        "flag is not 1")
            for name in ("adc_seq", "reset_id", "start_serial",
                         "entry_cycle", "first_t0_cycle",
                         "exit_cycle", "t0_cycles",
                         "outcome", "route", "capture_cycles",
                         "reason_mask", "processed", "period_n",
                         "compare_k", "requested_delay_us"):
                if fields[f"first_ht_{name}"] is None:
                    corrupt(f"Mux DMA phase Diag1 v4 first-HT "
                            f"{name} is unmeasured")
            # Timing-invalid first HT: the section is filled
            # but core/post_core/inclusive are all null
            # (half-range spans are not measurements).  A
            # partial trio is corruption.
            ht_trio = [fields[f"first_ht_{n}"] for n in (
                "core_cycles", "post_core_cycles",
                "inclusive_cycles")]
            if any(v is None for v in ht_trio) and \
                    not all(v is None for v in ht_trio):
                corrupt("Mux DMA phase Diag1 v4 first-HT "
                        "timing trio is partially unmeasured")
            if ht_trio[0] is not None and \
                    ht_trio[0] + ht_trio[1] != ht_trio[2]:
                corrupt("Mux DMA phase Diag1 v4 first-HT "
                        "core+post_core disagrees with inclusive")
            if fields["first_ht_outcome"] != 2 or \
                    fields["first_ht_route"] != 2 or \
                    (version < 5 and
                     (fields["first_ht_adc_seq"] == 0 or
                      fields["first_ht_adc_seq"] >
                      fields["deferred_final_adc_seq"])) or \
                    not fields["first_ht_reason_mask"] & (1 << 1) or \
                    fields["first_ht_reason_mask"] & ~0x1FF:
                corrupt("Mux DMA phase Diag1 v4 first-HT "
                        "outcome/route/seq/reason is inconsistent")
            if fields["first_ht_processed"] not in (0, 1):
                corrupt("Mux DMA phase Diag1 v4 first-HT "
                        "processed flag is inconsistent")
            if fields["first_ht_processed"] == 1:
                if fields["first_ht_usb_class"] not in (0, 1, 2) \
                        or fields["first_ht_deferred_cycles"] \
                        is None:
                    corrupt("Mux DMA phase Diag1 v4 processed "
                            "first-HT class/deferred time is "
                            "missing")
            elif fields["first_ht_usb_class"] is not None or \
                    fields["first_ht_deferred_cycles"] is not None:
                corrupt("Mux DMA phase Diag1 v4 unprocessed "
                        "first-HT carries a class/deferred time")
        # Evidence extension presence mirrors evidence blocks.
        for kind in MUX_DIAG1_EVIDENCE_KINDS:
            ext = [fields[f"{kind}_{n}"] for n in (
                "capture_cycles", "deferred_cycles",
                "reason_mask", "usb_captured_count")]
            if fields[f"{kind}_valid"] is None:
                if any(v is not None for v in ext):
                    corrupt(f"Mux DMA phase Diag1 v4 evidence "
                            f"{kind} extension present without "
                            "evidence")
            elif any(v is None for v in ext) or \
                    ext[3] > 16 or ext[2] & ~0x1FF:
                corrupt(f"Mux DMA phase Diag1 v4 evidence "
                        f"{kind} extension is inconsistent")
    if version >= 5:
        v5_masks = [raw[f"path_tail_mask_{i}"] for i in range(4)]
        if v5_masks[3] >> 4 or v5_masks[0] & 0xF != 0xF:
            corrupt("Mux DMA phase Diag1 v5 tail valid-mask "
                    "is inconsistent")
        # Fix7 F7-4: allowed path per event kind.  A valid
        # event's reset_id must match this snapshot's RESET
        # generation; start_serial may differ (restart).
        allowed_paths = {
            "serial_first_ht": (0, 1),
            "normal_max": (2, 3),
            "normal_before_primary": (2, 3),
            "primary_fault": (4,),
            "startup_ht": (0,),
            "restart_ht": (1,),
            "normal_before_primary_occurrence": (2, 3),
            "primary_fault_occurrence": (4,),
        }
        for path in MUX_DIAG1_PATH_NAMES:
            count = fields[f"path_{path}_count"]
            over = fields[f"path_{path}_over_period_count"]
            if count is None or over is None or \
                    not count_le(over, count):
                corrupt(f"Mux DMA phase Diag1 v5 path {path} "
                        "count/over_period_count is "
                        "inconsistent")
            # Max value+seq are pair-valid (F7-2); one side
            # masked alone is corruption naming the field.
            for kind in ("max_inclusive", "max_capture"):
                value = fields[f"path_{path}_{kind}_cycles"]
                seq = fields[f"path_{path}_{kind}_seq"]
                if (value is None) != (seq is None):
                    corrupt(
                        f"Mux DMA phase Diag1 path {path} "
                        f"{kind}_cycles/{kind}_seq pair is "
                        "half-masked")
            if version == 5:
                # Old v5 has no validity counts: count>0
                # always carried both maxima (0/0 when all
                # timing was invalid, indistinguishable from
                # a valid 0 at seq 0 -- reported as a
                # limitation in JSON, never inferred null).
                maxima = [fields[f"path_{path}_{n}"] for n in (
                    "max_inclusive_cycles", "max_inclusive_seq",
                    "max_capture_cycles", "max_capture_seq")]
                if count == 0 and any(
                        v is not None for v in maxima):
                    corrupt(f"Mux DMA phase Diag1 v5 path "
                            f"{path} maxima present without "
                            "events")
                if count > 0 and any(v is None for v in maxima):
                    corrupt(f"Mux DMA phase Diag1 v5 path "
                            f"{path} maxima unmeasured")
            else:
                inc_valid = fields[
                    f"path_{path}_inclusive_valid_count"]
                inc_invalid = fields[
                    f"path_{path}_inclusive_invalid_count"]
                cap_valid = fields[
                    f"path_{path}_capture_valid_count"]
                cap_invalid = fields[
                    f"path_{path}_capture_invalid_count"]
                if None in (inc_valid, inc_invalid, cap_valid,
                            cap_invalid):
                    corrupt(f"Mux DMA phase Diag1 v6 path "
                            f"{path} validity counts are "
                            "unmeasured")
                if (inc_valid + inc_invalid) & 0xFFFFFFFF \
                        != count or \
                        (cap_valid + cap_invalid) & 0xFFFFFFFF \
                        != count:
                    corrupt(f"Mux DMA phase Diag1 v6 path "
                            f"{path} validity counts do not "
                            "sum to count")
                if not count_le(over, inc_valid):
                    corrupt(f"Mux DMA phase Diag1 v6 path "
                            f"{path} over_period_count "
                            "exceeds inclusive_valid_count")
                for kind, valid_count in (
                        ("max_inclusive", inc_valid),
                        ("max_capture", cap_valid)):
                    present = fields[
                        f"path_{path}_{kind}_cycles"] \
                        is not None
                    # Count rollover: valid_count may wrap
                    # to 0 while the pair-valid max remains;
                    # absence with a nonzero valid count is
                    # the corrupt direction.
                    if not present and valid_count != 0:
                        corrupt(
                            f"Mux DMA phase Diag1 v6 path "
                            f"{path} {kind}_cycles absent "
                            "with a nonzero valid count")
                max_inc = fields[
                    f"path_{path}_max_inclusive_cycles"]
                if max_inc is not None:
                    if max_inc >= 15552 and over == 0:
                        corrupt(f"Mux DMA phase Diag1 v6 "
                                f"path {path} max inclusive "
                                "over period with over count 0")
                    if max_inc < 15552 and over != 0:
                        corrupt(f"Mux DMA phase Diag1 v6 "
                                f"path {path} over count "
                                "without an over-period max")
        for event in MUX_DIAG1_EVENT_NAMES:
            valid = fields[f"event_{event}_valid"]
            names = ("start_serial", "reset_id", "adc_seq",
                     "path", "reason_mask", "disposition",
                     "t0_cycles", "core_cycles",
                     "capture_cycles", "post_core_cycles",
                     "inclusive_cycles", "next_state",
                     "entry_cycle")
            if valid is None:
                if any(fields[f"event_{event}_{n}"] is not None
                       for n in names) or \
                        fields[f"event_{event}_"
                               "next_entry_interval"] is not None:
                    corrupt(f"Mux DMA phase Diag1 v5 event "
                            f"{event} present without valid")
                continue
            if valid != 1:
                corrupt(f"Mux DMA phase Diag1 v5 event "
                        f"{event} valid is not 1")
            for name in names:
                if fields[f"event_{event}_{name}"] is None:
                    corrupt(f"Mux DMA phase Diag1 v5 event "
                            f"{event} {name} is unmeasured")
            if fields[f"event_{event}_reset_id"] != \
                    fields["reset_id"]:
                corrupt(f"Mux DMA phase Diag1 v5 event "
                        f"{event} reset_id disagrees with "
                        "the snapshot generation")
            if fields[f"event_{event}_path"] not in \
                    allowed_paths[event]:
                corrupt(f"Mux DMA phase Diag1 v5 event "
                        f"{event} path is not allowed for "
                        "this event kind")
            if fields[f"event_{event}_next_state"] not in \
                    (0, 1, 2):
                corrupt(f"Mux DMA phase Diag1 v5 event "
                        f"{event} next_state is unknown")
            if fields[f"event_{event}_core_cycles"] + \
                    fields[f"event_{event}_post_core_cycles"] \
                    != fields[f"event_{event}_"
                              "inclusive_cycles"]:
                corrupt(f"Mux DMA phase Diag1 v5 event "
                        f"{event} core+post_core disagrees "
                        "with inclusive_cycles")
            interval = fields[f"event_{event}_"
                              "next_entry_interval"]
            if (fields[f"event_{event}_next_state"] == 0) != \
                    (interval is None):
                corrupt(f"Mux DMA phase Diag1 v5 event "
                        f"{event} next_entry_interval/"
                        "next_state disagrees")
    if version >= 6:
        v6_masks = [raw[f"fix7_tail_mask_{i}"]
                    for i in range(9)]
        # 267 fields: last mask word covers 11 bits.
        if v6_masks[8] >> 11 or v6_masks[0] & 0x1FF != 0x1FF:
            corrupt("Mux DMA phase Diag1 v6 tail valid-mask "
                    "is inconsistent")
        for name in ("post_a2_enabled",
                     "restart_ht_replacement_count",
                     "primary_relation_state"):
            if fields[name] is None:
                corrupt(f"Mux DMA phase Diag1 v6 {name} is "
                        "unmeasured")
        if fields["post_a2_enabled"] not in (0, 1):
            corrupt("Mux DMA phase Diag1 v6 post_a2_enabled "
                    "is not 0/1")
        relation = fields["primary_relation_state"]
        if relation not in MUX_DIAG1_PRIMARY_RELATION_NAMES:
            corrupt("Mux DMA phase Diag1 v6 "
                    "primary_relation_state is unknown")
        # Dedicated occurrence events.
        for event in MUX_DIAG1_OCC_EVENT_NAMES:
            prefix = f"occ_{event}_"
            valid = fields[prefix + "valid"]
            identity = ("timing_valid", "capture_valid",
                        "start_serial", "reset_id", "adc_seq",
                        "path", "reason_mask", "disposition",
                        "t0_cycles", "next_state",
                        "entry_cycle")
            timing = ("core_cycles", "post_core_cycles",
                      "inclusive_cycles")
            if valid is None:
                if any(fields[prefix + n] is not None
                       for n in identity + timing +
                       ("capture_cycles",
                        "next_entry_interval")):
                    corrupt(f"Mux DMA phase Diag1 v6 event "
                            f"{event} present without valid")
                continue
            if valid != 1:
                corrupt(f"Mux DMA phase Diag1 v6 event "
                        f"{event} valid is not 1")
            for name in identity:
                if fields[prefix + name] is None:
                    corrupt(f"Mux DMA phase Diag1 v6 event "
                            f"{event} {name} is unmeasured")
            if fields[prefix + "reset_id"] != \
                    fields["reset_id"]:
                corrupt(f"Mux DMA phase Diag1 v6 event "
                        f"{event} reset_id disagrees with "
                        "the snapshot generation")
            if fields[prefix + "path"] not in \
                    allowed_paths[event]:
                corrupt(f"Mux DMA phase Diag1 v6 event "
                        f"{event} path is not allowed for "
                        "this event kind")
            if fields[prefix + "timing_valid"] not in (0, 1) \
                    or fields[prefix + "capture_valid"] \
                    not in (0, 1):
                corrupt(f"Mux DMA phase Diag1 v6 event "
                        f"{event} timing_valid/capture_valid "
                        "is not 0/1")
            if fields[prefix + "next_state"] not in (0, 1, 2):
                corrupt(f"Mux DMA phase Diag1 v6 event "
                        f"{event} next_state is unknown")
            timing_present = [fields[prefix + n] is not None
                              for n in timing]
            if fields[prefix + "timing_valid"] == 1:
                if not all(timing_present):
                    corrupt(f"Mux DMA phase Diag1 v6 event "
                            f"{event} timing fields are "
                            "partially unmeasured")
                if fields[prefix + "core_cycles"] + \
                        fields[prefix + "post_core_cycles"] \
                        != fields[prefix +
                                  "inclusive_cycles"]:
                    corrupt(f"Mux DMA phase Diag1 v6 event "
                            f"{event} core+post_core "
                            "disagrees with inclusive_cycles")
            elif any(timing_present):
                corrupt(f"Mux DMA phase Diag1 v6 event "
                        f"{event} timing fields present "
                        "while timing_valid is 0")
            if (fields[prefix + "capture_cycles"] is not None) \
                    != (fields[prefix + "capture_valid"] == 1):
                corrupt(f"Mux DMA phase Diag1 v6 event "
                        f"{event} capture_cycles presence "
                        "disagrees with capture_valid")
            interval = fields[prefix + "next_entry_interval"]
            if (fields[prefix + "next_state"] == 0) != \
                    (interval is None):
                corrupt(f"Mux DMA phase Diag1 v6 event "
                        f"{event} next_entry_interval/"
                        "next_state disagrees")
        # Relation consistency with the occurrence slots.
        primary_occ = fields[
            "occ_primary_fault_occurrence_valid"]
        normal_occ = fields[
            "occ_normal_before_primary_occurrence_valid"]
        if relation == 0:
            if primary_occ is not None or normal_occ \
                    is not None:
                corrupt("Mux DMA phase Diag1 v6 primary "
                        "relation none with occurrence "
                        "records present")
        elif primary_occ is None:
            corrupt("Mux DMA phase Diag1 v6 primary "
                    "relation without a primary occurrence")
        if relation == 4 and normal_occ is not None:
            corrupt("Mux DMA phase Diag1 v6 relation "
                    "no_preceding_normal with a normal "
                    "occurrence present")
        if relation in (1, 2, 3) and normal_occ is None:
            corrupt("Mux DMA phase Diag1 v6 primary "
                    "relation without a normal occurrence")
        intervening = fields[
            "primary_relation_intervening_count"]
        generation = fields[
            "primary_relation_generation_change"]
        if relation == 2 and intervening != 0:
            corrupt("Mux DMA phase Diag1 v6 immediate "
                    "relation intervening_count is not 0")
        if relation in (0, 1, 4) and intervening is not None:
            # Unknown relation / unknown distance and the
            # no-normal cases keep intervening_count null;
            # it is never a measured zero there.
            corrupt("Mux DMA phase Diag1 v6 primary "
                    "relation intervening_count present "
                    "without a known intervening distance")
        if normal_occ is None and generation is not None:
            corrupt("Mux DMA phase Diag1 v6 primary "
                    "relation generation_change present "
                    "without a preceding normal")
        if normal_occ is not None and generation not in (0, 1):
            corrupt("Mux DMA phase Diag1 v6 primary "
                    "relation generation_change is not 0/1")
        normal_prefix = \
            "occ_normal_before_primary_occurrence_"
        primary_prefix = "occ_primary_fault_occurrence_"
        # Fix8 F8-1: intervening with count 0 is the
        # restart-with-no-completed-ISR case, accepted
        # only under the full exception conditions below
        # plus the F8-3 previous-event identity check.
        restart_no_intervening = False
        if normal_occ is not None and primary_occ is not None:
            expect_generation = int(
                fields[normal_prefix + "reset_id"] !=
                fields[primary_prefix + "reset_id"] or
                fields[normal_prefix + "start_serial"] !=
                fields[primary_prefix + "start_serial"])
            if generation != expect_generation:
                corrupt("Mux DMA phase Diag1 v6 primary "
                        "relation generation_change "
                        "disagrees with the occurrences")
            if relation == 2 and expect_generation:
                corrupt("Mux DMA phase Diag1 v6 immediate "
                        "relation across a generation "
                        "change")
            seq_diff = (
                fields[primary_prefix + "adc_seq"]
                - fields[normal_prefix + "adc_seq"]) \
                & 0xFFFFFFFF
            if relation == 2 and seq_diff != 1:
                corrupt("Mux DMA phase Diag1 v6 immediate "
                        "relation adc_seq difference is "
                        "not 1")
            if relation == 3:
                if intervening is None:
                    if seq_diff < 0x80000000:
                        corrupt(
                            "Mux DMA phase Diag1 v6 "
                            "intervening relation "
                            "intervening_count absent with "
                            "a known adc_seq difference")
                elif seq_diff >= 0x80000000 or \
                        intervening != seq_diff - 1:
                    corrupt("Mux DMA phase Diag1 v6 primary "
                            "relation intervening_count "
                            "disagrees with adc_seq "
                            "difference")
                restart_no_intervening = (
                    intervening == 0 and generation == 1
                    and seq_diff == 1
                    and fields[normal_prefix + "reset_id"]
                    == fields["reset_id"]
                    and fields[primary_prefix + "reset_id"]
                    == fields["reset_id"]
                    and fields[normal_prefix + "start_serial"]
                    != fields[primary_prefix
                              + "start_serial"])
                if intervening == 0 and \
                        not restart_no_intervening:
                    corrupt("Mux DMA phase Diag1 v6 "
                            "intervening relation "
                            "intervening_count is 0 without "
                            "a restart generation change")
        # Fix8 F8-3: previous-event identity.  The five
        # fields are all-valid or all-unmeasured; a present
        # record belongs to a primary fault in this RESET
        # generation, with a known path and timing flag.
        prev_names = ("previous_path", "previous_adc_seq",
                      "previous_start_serial",
                      "previous_reset_id",
                      "previous_timing_valid")
        prev_present = [fields[f"primary_relation_{n}"]
                        is not None for n in prev_names]
        if any(prev_present) and not all(prev_present):
            corrupt("Mux DMA phase Diag1 v6 primary "
                    "relation previous-event fields are "
                    "partially unmeasured")
        if all(prev_present):
            if primary_occ is None:
                corrupt("Mux DMA phase Diag1 v6 primary "
                        "relation previous-event record "
                        "without a "
                        "primary_fault_occurrence")
            if fields["primary_relation_previous_reset_id"] \
                    != fields["reset_id"]:
                corrupt("Mux DMA phase Diag1 v6 primary "
                        "relation "
                        "primary_relation_previous_reset_id "
                        "disagrees with the snapshot "
                        "reset_id")
            if fields["primary_relation_previous_path"] >= 6:
                corrupt("Mux DMA phase Diag1 v6 primary "
                        "relation "
                        "primary_relation_previous_path "
                        "is unknown")
            if fields["primary_relation_previous_"
                      "timing_valid"] not in (0, 1):
                corrupt("Mux DMA phase Diag1 v6 primary "
                        "relation "
                        "primary_relation_previous_"
                        "timing_valid is unknown")
            # HT path/serial consistency with the fixed
            # startup serial: a repeat startup HT is not
            # the retained first record, so only its
            # serial can be checked; a restart HT must
            # not carry the startup serial even when its
            # own slot record has since been replaced.
            if fields["occ_startup_ht_valid"] is not None:
                if fields["primary_relation_previous_path"] \
                        == 0 and fields[
                            "primary_relation_previous_"
                            "start_serial"] != fields[
                                "occ_startup_ht_start_serial"]:
                    corrupt(
                        "Mux DMA phase Diag1 v6 primary "
                        "relation startup_ht "
                        "primary_relation_previous_"
                        "start_serial disagrees with "
                        "start_serial")
                if fields["primary_relation_previous_path"] \
                        == 1 and fields[
                            "primary_relation_previous_"
                            "start_serial"] == fields[
                                "occ_startup_ht_start_serial"]:
                    corrupt(
                        "Mux DMA phase Diag1 v6 primary "
                        "relation restart_ht "
                        "primary_relation_previous_"
                        "start_serial disagrees with "
                        "start_serial")
            if relation in (2, 3) and (
                    fields["primary_relation_previous_"
                           "adc_seq"] + 1) & 0xFFFFFFFF != \
                    fields[primary_prefix + "adc_seq"]:
                # Immediate and intervening both name the
                # ISR directly before the primary fault.
                # Unknown relation never infers adjacency
                # from sparse history, so it is exempt.
                corrupt("Mux DMA phase Diag1 v6 primary "
                        "relation "
                        "primary_relation_previous_adc_seq "
                        "is not immediately before the "
                        "primary_fault_occurrence adc_seq")

            def check_previous_against(prefix, event):
                for prev_name, occ_name in (
                        ("previous_reset_id", "reset_id"),
                        ("previous_start_serial",
                         "start_serial"),
                        ("previous_adc_seq", "adc_seq"),
                        ("previous_path", "path"),
                        ("previous_timing_valid",
                         "timing_valid")):
                    if fields[f"primary_relation_{prev_name}"] \
                            != fields[prefix + occ_name]:
                        corrupt(
                            "Mux DMA phase Diag1 v6 "
                            f"primary relation {event} "
                            f"primary_relation_{prev_name} "
                            f"disagrees with {occ_name}")

            if relation == 2 or restart_no_intervening:
                # The previous event is the preceding
                # normal itself, timing-invalid occurrence
                # records included; the two normal routes
                # are not interchangeable.
                check_previous_against(
                    normal_prefix,
                    "normal_before_primary_occurrence")
            elif relation == 3:
                # Intervening: the previous event is not
                # fixed to the last normal.  Cross-check a
                # retained HT slot only when it carries
                # the same adc_seq identifier; a replaced
                # restart slot holds a non-corresponding
                # later record and must not be matched
                # against the old previous event.
                for event in ("restart_ht", "startup_ht"):
                    prefix = f"occ_{event}_"
                    if fields[prefix + "valid"] is not None \
                            and fields["primary_relation_"
                                       "previous_adc_seq"] \
                            == fields[prefix + "adc_seq"]:
                        check_previous_against(prefix, event)
                        break
        elif relation in (2, 3):
            corrupt("Mux DMA phase Diag1 v6 primary "
                    "relation without a previous-event "
                    "record")
        # Post-a2 aggregates and same-event records.
        post_enabled = fields["post_a2_enabled"] == 1
        for path in MUX_DIAG1_PATH_NAMES:
            agg_names = ("count", "invalid_count",
                         "missing_count", "over_period_count",
                         "max_post_a2_cycles",
                         "max_post_a2_seq",
                         "max_entry_to_a3_cycles",
                         "max_entry_to_a3_seq")
            if not post_enabled:
                if any(fields[f"post_a2_{path}_{n}"]
                       is not None for n in agg_names):
                    corrupt(f"Mux DMA phase Diag1 v6 "
                            f"post_a2 {path} fields present "
                            "while post_a2_enabled is 0")
            else:
                for name in agg_names[:4]:
                    if fields[f"post_a2_{path}_{name}"] \
                            is None:
                        corrupt(f"Mux DMA phase Diag1 v6 "
                                f"post_a2 {path} {name} is "
                                "unmeasured")
                count = fields[f"post_a2_{path}_count"]
                invalid = fields[f"post_a2_{path}_invalid_count"]
                over = fields[f"post_a2_{path}_over_period_count"]
                if not count_le(invalid, count) or \
                        not count_le(over, count):
                    corrupt(f"Mux DMA phase Diag1 v6 "
                            f"post_a2 {path} invalid/over "
                            "count exceeds count")
                for kind in ("max_post_a2",
                             "max_entry_to_a3"):
                    value = fields[
                        f"post_a2_{path}_{kind}_cycles"]
                    seq = fields[f"post_a2_{path}_{kind}_seq"]
                    if (value is None) != (seq is None):
                        corrupt(f"Mux DMA phase Diag1 v6 "
                                f"post_a2 {path} "
                                f"{kind}_cycles/{kind}_seq "
                                "pair is half-masked")
                    if value is None and \
                            (count - invalid) & 0xFFFFFFFF != 0:
                        corrupt(f"Mux DMA phase Diag1 v6 "
                                f"post_a2 {path} "
                                f"{kind}_cycles absent with "
                                "valid post-a2 records")
                max_entry = fields[
                    f"post_a2_{path}_max_entry_to_a3_cycles"]
                if max_entry is not None:
                    if max_entry >= 15552 and over == 0:
                        corrupt(f"Mux DMA phase Diag1 v6 "
                                f"post_a2 {path} max "
                                "entry_to_a3 over period "
                                "with over count 0")
                    if max_entry < 15552 and over != 0:
                        corrupt(f"Mux DMA phase Diag1 v6 "
                                f"post_a2 {path} over count "
                                "without an over-period max")
            for record in MUX_DIAG1_POST_RECORD_NAMES:
                prefix = f"post_a2_{path}_{record}_"
                valid = fields[prefix + "valid"]
                names = ("reset_id", "start_serial",
                         "adc_seq", "inclusive_cycles",
                         "post_a2_cycles",
                         "entry_to_a3_cycles",
                         "remaining_cycles")
                if not post_enabled or valid is None:
                    if any(fields[prefix + n] is not None
                           for n in names) or \
                            fields[prefix +
                                   "next_entry_interval"] \
                            is not None or \
                            (not post_enabled and
                             valid is not None):
                        corrupt(f"Mux DMA phase Diag1 v6 "
                                f"post_a2 {path} {record} "
                                "present without valid")
                    continue
                if valid != 1:
                    corrupt(f"Mux DMA phase Diag1 v6 "
                            f"post_a2 {path} {record} valid "
                            "is not 1")
                for name in names:
                    if fields[prefix + name] is None:
                        corrupt(f"Mux DMA phase Diag1 v6 "
                                f"post_a2 {path} {record} "
                                f"{name} is unmeasured")
                if fields[prefix + "inclusive_cycles"] + \
                        fields[prefix + "post_a2_cycles"] \
                        != fields[prefix +
                                  "entry_to_a3_cycles"]:
                    corrupt(f"Mux DMA phase Diag1 v6 "
                            f"post_a2 {path} {record} "
                            "inclusive+post_a2 disagrees "
                            "with entry_to_a3_cycles")
                remaining = fields[prefix + "remaining_cycles"]
                if remaining >= 0x80000000:
                    remaining -= 0x100000000
                if remaining != 15552 - fields[
                        prefix + "entry_to_a3_cycles"]:
                    corrupt(f"Mux DMA phase Diag1 v6 "
                            f"post_a2 {path} {record} "
                            "remaining_cycles disagrees "
                            "with entry_to_a3_cycles")
            if post_enabled:
                # Fix8 F8-4: each route aggregate must
                # agree with that route's same-event detail
                # records.  The max entry_to_a3 aggregate
                # pair and its detail are one measurement:
                # exact cycles and adc_seq, 0 included,
                # and neither side may be missing alone
                # (a wrapped valid count of 0 does not
                # make a present detail unmeasured).
                detail_valid = {
                    record: fields[
                        f"post_a2_{path}_{record}_valid"]
                    for record in MUX_DIAG1_POST_RECORD_NAMES}
                if (detail_valid["max_inclusive"] is None) \
                        != (detail_valid["max_entry_to_a3"]
                            is None):
                    corrupt(f"Mux DMA phase Diag1 v6 "
                            f"post_a2 {path} max_inclusive/"
                            "max_entry_to_a3 detail present "
                            "on one side only")
                for kind in ("max_post_a2",
                             "max_entry_to_a3"):
                    if (fields[f"post_a2_{path}_{kind}_"
                               "cycles"] is None) != \
                            (detail_valid["max_entry_to_a3"]
                             is None):
                        corrupt(
                            f"Mux DMA phase Diag1 v6 "
                            f"post_a2 {path} "
                            f"post_a2_{path}_{kind}_cycles "
                            "and the max_entry_to_a3 "
                            "detail are present on one "
                            "side only")
                if detail_valid["max_entry_to_a3"] \
                        is not None:
                    prefix = (f"post_a2_{path}_"
                              "max_entry_to_a3_")
                    if fields[f"post_a2_{path}_"
                              "max_entry_to_a3_cycles"] != \
                            fields[prefix
                                   + "entry_to_a3_cycles"]:
                        corrupt(
                            f"Mux DMA phase Diag1 v6 "
                            f"post_a2 {path} "
                            f"post_a2_{path}_"
                            "max_entry_to_a3_cycles "
                            "disagrees with the "
                            "max_entry_to_a3 detail "
                            "entry_to_a3_cycles")
                    if fields[f"post_a2_{path}_"
                              "max_entry_to_a3_seq"] != \
                            fields[prefix + "adc_seq"]:
                        corrupt(
                            f"Mux DMA phase Diag1 v6 "
                            f"post_a2 {path} "
                            f"post_a2_{path}_"
                            "max_entry_to_a3_seq disagrees "
                            "with the max_entry_to_a3 "
                            "detail adc_seq")
                # Each detail value stays within its route
                # maximum.  The three maxima may come from
                # different ISRs: their adc_seqs need not
                # match and maxima are never added.  Detail
                # reset_id is since-boot retained and is
                # not compared with this snapshot.
                for record in MUX_DIAG1_POST_RECORD_NAMES:
                    if detail_valid[record] is None:
                        continue
                    prefix = f"post_a2_{path}_{record}_"
                    maxima = (
                        ("inclusive_cycles",
                         fields[f"path_{path}_"
                                "max_inclusive_cycles"],
                         f"path_{path}_"
                         "max_inclusive_cycles"),
                        ("post_a2_cycles",
                         fields[f"post_a2_{path}_"
                                "max_post_a2_cycles"],
                         f"post_a2_{path}_"
                         "max_post_a2_cycles"),
                        ("entry_to_a3_cycles",
                         fields[f"post_a2_{path}_"
                                "max_entry_to_a3_cycles"],
                         f"post_a2_{path}_"
                         "max_entry_to_a3_cycles"),
                    )
                    for name, maximum, max_name in maxima:
                        if maximum is None:
                            corrupt(
                                f"Mux DMA phase Diag1 v6 "
                                f"post_a2 {path} {record} "
                                f"{prefix}{name} present "
                                f"without {max_name}")
                        if fields[prefix + name] > maximum:
                            corrupt(
                                f"Mux DMA phase Diag1 v6 "
                                f"post_a2 {path} {record} "
                                f"{prefix}{name} exceeds "
                                f"{max_name}")
    if fields["diag_enabled"] != 1 or fields["allow_one_step"] != 0 \
            or fields["allow_step0_complete"] != 0 \
            or fields["profile_enabled"] != 0:
        corrupt("Mux DMA phase Diag1 diag/allow/profile flags are "
                "inconsistent (D01 is comparison-only, profile "
                "OFF, both allow flags 0)")
    if fields["reset_id"] != info["reset_id"]:
        corrupt("Mux DMA phase Diag1 reset_id disagrees with info")
    if fields["transition_overwritten"] != max(
            0, fields["transition_total"] - 8):
        corrupt("Mux DMA phase Diag1 transition overwrite count "
                "is inconsistent")
    for i in range(8):
        kind = fields[f"transition{i}_type"]
        if kind is not None and kind not in (0, 1, 2):
            corrupt(f"Mux DMA phase Diag1 transition{i} type "
                    f"{kind} is unknown")
    if fields["c1_end_reason"] is not None and \
            fields["c1_end_reason"] not in (1, 2, 3):
        corrupt("Mux DMA phase Diag1 c1_end_reason is unknown")

    def combine(lo_name, hi_name, out_name):
        lo, hi = fields[lo_name], fields[hi_name]
        if lo is None or hi is None:
            corrupt(f"Mux DMA phase Diag1 {out_name} is "
                    "unmeasured")
        fields[out_name] = lo | (hi << 32)

    for prefix in ("usb", "usb_c1"):
        for suffix in ("hs_count", "wkup_count", "total_count",
                       "band_1500_1900_count",
                       "gint_not_acquired_count",
                       "dma1_active_count", "retto_base_count"):
            if fields[f"{prefix}_{suffix}"] is None:
                corrupt(f"Mux DMA phase Diag1 {prefix}_{suffix} "
                        "is unmeasured")
        if fields[f"{prefix}_total_count"] != \
                fields[f"{prefix}_hs_count"] + \
                fields[f"{prefix}_wkup_count"]:
            corrupt(f"Mux DMA phase Diag1 {prefix} total is not "
                    "HS + WKUP")
        if fields[f"{prefix}_band_1500_1900_count"] > \
                fields[f"{prefix}_total_count"]:
            corrupt(f"Mux DMA phase Diag1 {prefix} band count "
                    "exceeds total")
        for cause in MUX_DIAG1_CAUSE_NAMES:
            count = fields[f"{prefix}_cause_{cause}_count"]
            if count is None or count > fields[f"{prefix}_total_count"]:
                corrupt(f"Mux DMA phase Diag1 {prefix} cause "
                        f"{cause} count is inconsistent")
        combine(f"{prefix}_cumulative_lo", f"{prefix}_cumulative_hi",
                f"{prefix}_cumulative_cycles")
        if version >= 2:
            for suffix in ("occupied_max_cycles",
                           "event_log_max_cycles"):
                if fields[f"{prefix}_{suffix}"] is None:
                    corrupt(f"Mux DMA phase Diag1 "
                            f"{prefix}_{suffix} is unmeasured")
            combine(f"{prefix}_occupied_cumulative_lo",
                    f"{prefix}_occupied_cumulative_hi",
                    f"{prefix}_occupied_cumulative_cycles")
            combine(f"{prefix}_log_cumulative_lo",
                    f"{prefix}_log_cumulative_hi",
                    f"{prefix}_log_cumulative_cycles")
            # Occupied/log cumulatives cover only events with
            # an acquired u2, so occupied may be below the
            # handler cumulative when u2 is missing (Fix2).
            # Per acquired event occupied = handler + log.
            if fields[f"{prefix}_occupied_cumulative_cycles"] < \
                    fields[f"{prefix}_log_cumulative_cycles"] or \
                    fields[f"{prefix}_occupied_cumulative_cycles"] \
                    - fields[f"{prefix}_log_cumulative_cycles"] > \
                    fields[f"{prefix}_cumulative_cycles"]:
                corrupt(f"Mux DMA phase Diag1 {prefix} occupied "
                        "cumulative is inconsistent")
        if fields[f"{prefix}_total_count"] == 0:
            if fields[f"{prefix}_max_cycles"] is not None:
                corrupt(f"Mux DMA phase Diag1 {prefix} maximum "
                        "measured without any USB IRQ")
            if fields[f"{prefix}_cumulative_cycles"] != 0:
                corrupt(f"Mux DMA phase Diag1 {prefix} cumulative "
                        "nonzero without any USB IRQ")
        elif fields[f"{prefix}_max_cycles"] is None or \
                fields[f"{prefix}_cumulative_cycles"] < \
                fields[f"{prefix}_max_cycles"]:
            corrupt(f"Mux DMA phase Diag1 {prefix} cumulative / "
                    "maximum is inconsistent")
    for suffix in ("hs_count", "wkup_count", "total_count",
                   "band_1500_1900_count", "gint_not_acquired_count",
                   "dma1_active_count", "retto_base_count",
                   "cumulative_cycles") + (
                   ("occupied_cumulative_cycles",
                    "log_cumulative_cycles")
                   if version >= 2 else ()):
        if fields[f"usb_c1_{suffix}"] > fields[f"usb_{suffix}"]:
            corrupt(f"Mux DMA phase Diag1 during-C1 {suffix} "
                    "exceeds the overall total")
    for cause in MUX_DIAG1_CAUSE_NAMES:
        if fields[f"usb_c1_cause_{cause}_count"] > \
                fields[f"usb_cause_{cause}_count"]:
            corrupt(f"Mux DMA phase Diag1 during-C1 cause {cause} "
                    "exceeds the overall total")

    combine("total_overlap_lo", "total_overlap_hi",
            "total_overlap_cycles")
    combine("unclassified_lo", "unclassified_hi",
            "unclassified_cycles")
    complete = (fields["adc_isr_count"]
                - fields["adc_isr_unknown"]) & 0xFFFFFFFF
    if not count_le(fields["adc_isr_unknown"],
                    fields["adc_isr_count"]):
        corrupt("Mux DMA phase Diag1 unknown ISRs exceed ADC ISRs")
    # v2 raw counts also include contradiction UNKNOWNs
    # (complete history), so the bound is the ISR count.
    with_usb_bound = (fields["adc_isr_count"] if version >= 2
                      else complete)
    if not count_le(fields["adc_isr_with_usb"],
                    with_usb_bound) or \
            fields["usb_events_overlapping"] < \
            fields["adc_isr_with_usb"]:
        corrupt("Mux DMA phase Diag1 overlapping USB / ADC ISR "
                "counts are inconsistent")
    for segment in MUX_DIAG1_SEGMENT_NAMES:
        events = fields[f"segment_{segment}_event_count"]
        isrs = fields[f"segment_{segment}_isr_count"]
        if events is None or isrs is None or \
                not count_le(
                    isrs,
                    fields["adc_isr_count"] if version >= 2
                    else complete) or events < isrs:
            corrupt(f"Mux DMA phase Diag1 segment {segment} "
                    "counts are inconsistent")
        combine(f"segment_{segment}_overlap_lo",
                f"segment_{segment}_overlap_hi",
                f"segment_{segment}_overlap_cycles")
    groups = ("usb", "no_usb", "unknown")
    group_counts = []
    group_overs = []
    for group in groups:
        count = fields[f"t0_{group}_count"]
        over = fields[f"t0_{group}_over1200_count"]
        if count is None or over is None or over > count:
            corrupt(f"Mux DMA phase Diag1 T0 group {group} is "
                    "inconsistent")
        combine(f"t0_{group}_total_lo", f"t0_{group}_total_hi",
                f"t0_{group}_total_cycles")
        maximum = fields[f"t0_{group}_max_cycles"]
        if count == 0 and version < 5:
            if maximum is not None or \
                    fields[f"t0_{group}_total_cycles"] != 0:
                corrupt(f"Mux DMA phase Diag1 T0 group {group} "
                        "measured without any ISR")
        elif count != 0 and (maximum is None or \
                fields[f"t0_{group}_total_cycles"] < maximum):
            corrupt(f"Mux DMA phase Diag1 T0 group {group} "
                    "total / maximum is inconsistent")
        group_counts.append(count)
        group_overs.append(over)
    if (sum(group_counts) + v4_unclassified) & 0xFFFFFFFF != \
            fields["adc_isr_count"]:
        corrupt("Mux DMA phase Diag1 T0 yes+no+unknown does not "
                "equal the ADC ISR count")
    if version >= 4:
        if sum(group_overs) > fields["t0_over_count"] or \
                fields["t0_over_count"] - sum(group_overs) > \
                v4_unclassified:
            corrupt("Mux DMA phase Diag1 T0 over-threshold "
                    "groups are inconsistent with the "
                    "unclassified dispositions")
    elif sum(group_overs) != fields["t0_over_count"]:
        corrupt("Mux DMA phase Diag1 T0 over-threshold groups "
                "do not sum to t0_over_count")
    if (fields["adc_isr_unknown"] + v4_prio_unknown) \
            & 0xFFFFFFFF != fields["t0_unknown_count"]:
        corrupt("Mux DMA phase Diag1 unknown ISR count disagrees "
                "with the T0 unknown group")
    if version == 1 and \
            fields["segment_t0_isr_count"] != fields["t0_usb_count"]:
        corrupt("Mux DMA phase Diag1 T0-segment ISR count "
                "disagrees with the T0 USB group")
    if version >= 2:
        # YES+NO+UNKNOWN and over-group sums checked above;
        # raw overlap counts are not confirmed YES.
        if fields["contradiction_adc_isr_count"] > \
                fields["t0_unknown_count"]:
            corrupt("Mux DMA phase Diag1 contradiction ISR "
                    "count exceeds the UNKNOWN group")
        if fields["contradiction_event_count"] < \
                fields["contradiction_adc_isr_count"]:
            corrupt("Mux DMA phase Diag1 contradiction event "
                    "count is below the contradiction ISR count")
        if fields["t0_raw_overlap_event_count"] < \
                fields["t0_raw_overlap_isr_count"] or \
                not count_le(
                    fields["t0_raw_overlap_isr_count"],
                    fields["adc_isr_count"]):
            corrupt("Mux DMA phase Diag1 raw T0 overlap counts "
                    "are inconsistent")
        if fields["adc_retry_inclusive_over_period_count"] > \
                fields["adc_inclusive_over_period_count"]:
            corrupt("Mux DMA phase Diag1 retry inclusive over "
                    "count exceeds the overall count")
        if not count_le(fields["adc_retry_count"],
                        fields["adc_isr_count"]):
            corrupt("Mux DMA phase Diag1 retry count exceeds "
                    "the ADC ISR count")
        route_total = 0
        route_over = 0
        for route in MUX_DIAG1_ROUTE_NAMES:
            count = fields[f"adc_route_{route}_count"]
            over = fields[
                f"adc_route_{route}_inclusive_over_period_count"]
            maximum = fields[
                f"adc_route_{route}_inclusive_max_cycles"]
            if count is None or over is None or over > count:
                corrupt(f"Mux DMA phase Diag1 route {route} "
                        "counts are inconsistent")
            if count == 0 and maximum is not None and \
                    version < 5:
                corrupt(f"Mux DMA phase Diag1 route {route} "
                        "maximum measured without any ISR")
            if count > 0 and maximum is None:
                corrupt(f"Mux DMA phase Diag1 route {route} "
                        "maximum is unmeasured")
            route_total += count
            route_over += over
        if not count_le(route_total & 0xFFFFFFFF,
                        fields["adc_isr_count"]):
            corrupt("Mux DMA phase Diag1 route counts exceed "
                    "the ADC ISR count")
        if route_over > fields["adc_inclusive_over_period_count"]:
            corrupt("Mux DMA phase Diag1 route over counts "
                    "exceed the overall inclusive over count")
        if fields["adc_inclusive_max_adc_seq"] is not None:
            if fields["adc_inclusive_max_core_cycles"] + \
                    fields["adc_inclusive_max_post_core_cycles"] \
                    != fields["adc_inclusive_max_cycles"]:
                corrupt("Mux DMA phase Diag1 max inclusive "
                        "core+post_core disagrees with inclusive")
            if fields["adc_inclusive_max_route"] not in \
                    range(len(MUX_DIAG1_ROUTE_NAMES)) and \
                    fields["adc_inclusive_max_route"] != 0xFFFFFFFF:
                corrupt("Mux DMA phase Diag1 max inclusive "
                        "route is unknown")

    # Evidence blocks: absent stays None; present blocks apply
    # their internal header/attempt valid masks so unobtained
    # subfields read as null, never zero.
    attempt_valid_bits = (
        ("t0_delta", 0), ("t1_delta", 1), ("adc_before", 2),
        ("adc_after", 2), ("gpio_before", 3), ("gpio_after", 3),
        ("odt", 4), ("cnt_before", 5), ("cnt_after", 5),
        ("flags_before", 6), ("flags_after", 6),
        ("tail_cnt", 7), ("tail_gpio", 7),
        ("phase_classification", 8), ("phase_reject_reason", 8),
    )

    def config_dict(prefix):
        if fields.get(f"{prefix}_start_serial") is None:
            return None
        out = {}
        for name in ("start_serial", "reset_id", "start_cycle",
                     "start_ms", "hclk_hz", "pclk1_hz",
                     "pclk2_hz", "tmr2_hz", "adc_hz", "period_n",
                     "compare_k", "requested_delay_us", "valid"):
            if f"{prefix}_{name}" in fields:
                out[name] = fields[f"{prefix}_{name}"]
        return out

    if version >= 2:
        fields["current_config"] = config_dict("current_config")
        fields["c1_config"] = config_dict("c1_config")
    else:
        # v1 recorded only fetch-time config; the C1
        # generation config was not retained.
        fields["current_config"] = {
            "start_serial": fields["start_serial"],
            "reset_id": fields["reset_id"],
            "hclk_hz": fields["hclk_hz"],
            "pclk1_hz": fields["pclk1_hz"],
            "pclk2_hz": fields["pclk2_hz"],
            "tmr2_hz": fields["tmr2_hz"],
            "adc_hz": fields["adc_hz"],
            "period_n": fields["period_n"],
            "compare_k": fields["compare_k"],
            "requested_delay_us": fields["requested_delay_us"],
            "valid": 1 if fields["hclk_hz"] is not None else 0,
        }
        fields["c1_config"] = None

    evidence = {}
    for kind in MUX_DIAG1_EVIDENCE_KINDS:
        if fields[f"{kind}_valid"] is None:
            evidence[kind] = None
            continue
        if fields[f"{kind}_valid"] != 1:
            corrupt(f"Mux DMA phase Diag1 evidence {kind} valid "
                    "flag is not 1")
        header_masks = [fields[f"{kind}_valid_mask_{i}"] or 0
                        for i in range(3 if version >= 2 else 2)]
        for index, name in enumerate(evidence_header_fields):
            if name.startswith("valid_mask_"):
                continue
            present = (header_masks[index // 32] >> (index % 32)) & 1
            if not present:
                fields[f"{kind}_{name}"] = None
        for a in range(3):
            mask = fields[f"{kind}_attempt{a}_valid_mask"]
            if mask is None:
                continue
            for name, bit in attempt_valid_bits:
                if not mask & (1 << bit):
                    fields[f"{kind}_attempt{a}_{name}"] = None
            if not mask & (1 << 7):
                fields[f"{kind}_attempt{a}_tail_valid"] = None
        get = lambda name, k=kind: fields[f"{k}_{name}"]
        if get("usb_class") not in (0, 1, 2) or \
                get("boundary") not in (56, 112) or \
                get("publish_outcome") not in (1, 2, 3, 4, 5) or \
                get("legacy_count") is None or \
                get("total_count") is None or \
                not 0 <= get("legacy_count") <= get("total_count") \
                or get("total_count") > 3 or \
                get("t0_cycles") is None or \
                get("usb_overlap_t0_cycles") is None or \
                get("missing_count") is None:
            corrupt(f"Mux DMA phase Diag1 evidence {kind} is "
                    "inconsistent")
        if get("missing_count") > 0 and get("usb_class") != 0:
            corrupt(f"Mux DMA phase Diag1 evidence {kind} has "
                    "missing events but a definite USB class")
        if get("usb_event_count") is None or \
                get("usb_omitted_count") is None or \
                get("usb_omitted_count") > get("usb_event_count"):
            corrupt(f"Mux DMA phase Diag1 evidence {kind} USB "
                    "event counts are inconsistent")
        t0_raw = get("t0_cycles")
        overlap = get("usb_overlap_t0_cycles")
        # Fix2 evidence counts: v3 carries candidate/stored/
        # omitted explicitly; v1/v2 restore by the legacy
        # derivation and report the new counts as null (never
        # estimated).
        candidate_count = None
        stored_count = None
        evidence_omitted = None
        occupied_raw = None
        occupied_complete = None
        if version >= 3:
            candidate_count = get("usb_evidence_candidate_count")
            stored_count = get("usb_stored_count")
            evidence_omitted = get("usb_evidence_omitted_count")
            if candidate_count is None or stored_count is None \
                    or evidence_omitted is None \
                    or stored_count != min(candidate_count, 4) \
                    or evidence_omitted != \
                    candidate_count - stored_count \
                    or candidate_count < get("usb_event_count") \
                    or candidate_count > 16:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        "evidence counts are inconsistent")
            stored = stored_count
        else:
            stored = get("usb_event_count") - \
                get("usb_omitted_count")
            if stored < 0 or stored > 4:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        "stored USB count is inconsistent")
        # Slot presence: required slots must be present and
        # unused slots must be masked out (no stale values).
        for u in range(4):
            seq = fields[f"{kind}_usb{u}_seq"]
            if u < stored and (seq is None or seq == 0):
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        f"required USB slot {u} is missing")
            if u >= stored and seq is not None:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        f"unused USB slot {u} is present")
        # Stored USB events with host-derived cycle splits.
        # Raw times and acquisition flags are kept; a missing
        # u2 is null (never u1-substituted), an order-invalid
        # u2 keeps its raw value with an explicit reason.
        usb_events = []
        for u in range(stored):
            eget = lambda name, u=u: fields[f"{kind}_usb{u}_{name}"]
            flags = eget("flags") or 0
            entry_cycle = eget("entry_cycle")
            exit_cycle = eget("exit_cycle")

            def diff(hi, lo):
                if hi is None or lo is None:
                    return None
                value = (hi - lo) & 0xFFFFFFFF
                return value if value < 0x80000000 else None

            handler_end_valid = (
                bool(flags & (1 << 7)) if version >= 2 else True)
            log_end_valid = bool(flags & (1 << 4)) \
                if version >= 2 else False
            log_end_raw = eget("log_end_cycle") \
                if version >= 2 else None
            handler_cycles = diff(exit_cycle, entry_cycle) \
                if handler_end_valid else None
            log_cycles = diff(log_end_raw, exit_cycle) \
                if log_end_valid else None
            occupied_cycles = diff(log_end_raw, entry_cycle) \
                if log_end_valid else None
            if version >= 2 and not handler_end_valid:
                time_invalid_reason = "handler_end_missing"
            elif handler_cycles is None:
                time_invalid_reason = "handler_order_invalid"
            elif version >= 2 and not log_end_valid:
                time_invalid_reason = "log_end_missing"
            elif version >= 2 and (log_cycles is None or
                                   occupied_cycles is None):
                time_invalid_reason = "log_order_invalid"
                log_cycles = None
                occupied_cycles = None
            else:
                time_invalid_reason = None
            usb_events.append({
                "seq": eget("seq"),
                "irq_id": eget("irq_id"),
                "entry_cycle": entry_cycle,
                "entry_valid": entry_cycle is not None,
                "handler_end_cycle": exit_cycle,
                "handler_end_valid": handler_end_valid,
                "exit_cycle": exit_cycle,
                "log_end_cycle": (log_end_raw
                                  if log_end_valid else None),
                "log_end_valid": log_end_valid if version >= 2
                                 else None,
                "time_invalid_reason": time_invalid_reason,
                "handler_cycles": handler_cycles,
                "log_cycles": log_cycles,
                "occupied_cycles": occupied_cycles,
                "gintsts": (eget("gintsts") if flags & 1 else None),
                "gintmsk": (eget("gintmsk") if flags & 1 else None),
                "pending": (eget("pending") if flags & 1 else None),
                "gint_valid": bool(flags & 1),
                "dma1_active": (
                    None if version >= 2 and not flags & (1 << 5)
                    else bool(flags & (1 << 1))),
                "retto_base": (
                    None if version >= 2 and not flags & (1 << 6)
                    else bool(flags & (1 << 2))),
                "overlap_t0_cycles": eget("overlap_t0_cycles"),
                "overlap_t0_handler_cycles": (
                    eget("overlap_t0_handler_cycles")
                    if version >= 2 else eget("overlap_t0_cycles")),
                "overlap_t0_occupied_cycles": (
                    eget("overlap_t0_occupied_cycles")
                    if version >= 2 else None),
                "overlap_total_cycles": eget("overlap_total_cycles"),
                "ms_at_exit": eget("ms_at_exit"),
            })
        if version == 1:
            if get("usb_class") == 2 and overlap != 0:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} is "
                        "no-USB but has T0 overlap")
            if get("usb_class") == 1 and overlap == 0:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} is "
                        "USB but has zero T0 overlap")
            if get("usb_class") == 0 or get("missing_count") > 0:
                residual, residual_status = None, "unknown"
            elif overlap > t0_raw:
                residual, residual_status = \
                    None, "overlap_exceeds_t0"
            else:
                residual, residual_status = t0_raw - overlap, "ok"
            handler_overlap = overlap
            occupied_overlap = None
            handler_residual = residual
            occupied_residual = None
            residual_reason = (residual_status if residual is None
                               else "ok")
            occupied_reason = "v1_no_log_end"
            unknown_reason = ("unknown"
                              if get("usb_class") == 0 else "none")
            contradiction_events = None
        else:
            # Structure / required / reason / valid-flag checks
            # first; overlap comparisons only after explicit
            # completeness is known (Fix2 F2-1).  Merely
            # invalid residuals never skip the other checks.
            handler_overlap = get("t0_handler_overlap_cycles")
            if handler_overlap is None or handler_overlap != overlap:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        "handler overlap disagrees")
            if handler_overlap > t0_raw:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        "confirmed handler overlap exceeds T0")
            contradiction_events = get("contradiction_event_count")
            if contradiction_events is None:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        "contradiction count is unmeasured")
            if contradiction_events > 0 and get("usb_class") != 0:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        "has contradictions but a definite class")
            reason_code = get("t0_residual_reason")
            if reason_code not in MUX_DIAG1_RESIDUAL_REASON_NAMES:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        "residual reason is unknown")
            residual_reason = \
                MUX_DIAG1_RESIDUAL_REASON_NAMES[reason_code]
            unknown_code = get("usb_unknown_reason")
            if unknown_code not in MUX_DIAG1_UNKNOWN_REASON_NAMES:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        "unknown reason is unknown")
            unknown_reason = \
                MUX_DIAG1_UNKNOWN_REASON_NAMES[unknown_code]
            if get("usb_class") == 0 and unknown_code == 0:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} is "
                        "UNKNOWN without a reason")
            if get("usb_class") != 0 and unknown_code != 0:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} has "
                        "a definite class with an unknown reason")
            handler_flag = get("t0_handler_residual_valid")
            occupied_flag = get("t0_occupied_residual_valid")
            if handler_flag not in (0, 1) or \
                    occupied_flag not in (0, 1) or \
                    handler_flag != occupied_flag:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        "residual validity disagrees")
            handler_valid = handler_flag == 1
            if handler_valid and (reason_code != 0 or
                                  get("usb_class") == 0):
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        "confirmed residual is inconsistent")
            if not handler_valid and reason_code == 0:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        "invalid residual has ok reason")
            if version >= 3:
                occupied_raw = \
                    get("t0_occupied_overlap_raw_cycles")
                complete_flag = get("t0_occupied_complete")
                occupied_overlap = \
                    get("t0_occupied_overlap_cycles")
                if occupied_raw is None or \
                        complete_flag not in (0, 1):
                    corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                            "occupied completeness is unmeasured")
                occupied_complete = complete_flag == 1
                if occupied_raw > t0_raw:
                    corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                            "confirmed occupied overlap exceeds T0")
                if occupied_complete:
                    if occupied_overlap is None or \
                            occupied_overlap != occupied_raw or \
                            occupied_raw < handler_overlap:
                        corrupt(f"Mux DMA phase Diag1 evidence "
                                f"{kind} complete occupied "
                                "overlap is inconsistent")
                else:
                    # Incomplete: confirmed value must be null,
                    # residuals invalid, and the reason must
                    # name the incompleteness.  The raw union
                    # may be below the handler overlap.
                    if occupied_overlap is not None or \
                            handler_valid or reason_code not in \
                            (2, 3, 4, 6, 7):
                        corrupt(f"Mux DMA phase Diag1 evidence "
                                f"{kind} incomplete occupied "
                                "overlap is inconsistent")
                if handler_valid and not occupied_complete:
                    corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                            "confirmed residual is inconsistent")
            else:
                # v2: the occupied field is the raw union as
                # sent.  The known missing-u2 representation
                # (occupied below handler, both residuals
                # invalid, LOG_INVALID) is accepted with the
                # confirmed value null; an ambiguous reason is
                # still corruption.
                occupied_raw = get("t0_occupied_overlap_cycles")
                if occupied_raw is None:
                    corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                            "occupied overlap is unmeasured")
                if occupied_raw >= handler_overlap:
                    occupied_overlap = occupied_raw
                    occupied_complete = None
                elif not handler_valid and reason_code == 4:
                    occupied_overlap = None
                    occupied_complete = False
                else:
                    corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                            "occupied overlap is below handler")
                if occupied_raw > t0_raw:
                    corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                            "confirmed occupied overlap exceeds T0")
            if get("usb_class") == 2 and \
                    (handler_overlap != 0 or occupied_raw != 0 or
                     occupied_complete is False):
                corrupt(f"Mux DMA phase Diag1 evidence {kind} is "
                        "no-USB but has T0 overlap")
            if get("usb_class") == 1 and handler_overlap == 0 and \
                    occupied_raw == 0:
                corrupt(f"Mux DMA phase Diag1 evidence {kind} is "
                        "USB but has zero T0 overlap")
            if handler_valid:
                handler_residual = t0_raw - handler_overlap
                occupied_residual = t0_raw - occupied_overlap
                residual, residual_status = handler_residual, "ok"
                occupied_reason = "ok"
            else:
                handler_residual = None
                occupied_residual = None
                residual = None
                residual_status = residual_reason
                occupied_reason = residual_reason
            if get("core_cycles") is not None and \
                    get("core_cycles") != get("isr_cycles"):
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        "core disagrees with isr_cycles")
            if get("inclusive_cycles") is not None and \
                    get("core_cycles") is not None and \
                    get("post_core_cycles") is not None and \
                    get("core_cycles") + get("post_core_cycles") \
                    != get("inclusive_cycles"):
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        "core+post_core disagrees with inclusive")
            if get("c1_config_start_serial") is not None and \
                    get("c1_config_start_serial") != \
                    get("start_serial"):
                corrupt(f"Mux DMA phase Diag1 evidence {kind} "
                        "C1 config serial disagrees")
        route_code = get("route") if version >= 2 else None
        evidence[kind] = {
            "adc_seq": get("adc_seq"),
            "start_serial": get("start_serial"),
            "reset_id": get("reset_id"),
            "t0_cycles": t0_raw,
            "usb_class": MUX_DIAG1_USB_CLASS_NAMES[get("usb_class")],
            "usb_unknown_reason": unknown_reason,
            "usb_overlap_t0_cycles": overlap,
            "t0_handler_overlap_cycles": handler_overlap,
            "t0_occupied_overlap_cycles": occupied_overlap,
            "t0_residual_cycles": residual,
            "t0_residual_status": residual_status,
            "t0_handler_residual_cycles": handler_residual,
            "t0_occupied_residual_cycles": occupied_residual,
            "t0_handler_residual_status": (
                "ok" if handler_residual is not None
                else residual_reason),
            "t0_occupied_residual_status": (
                "ok" if occupied_residual is not None
                else occupied_reason),
            "contradiction_event_count": contradiction_events,
            "usb_event_count": get("usb_event_count"),
            "usb_omitted_count": get("usb_omitted_count"),
            "usb_evidence_candidate_count": candidate_count,
            "usb_stored_count": stored_count,
            "usb_evidence_omitted_count": evidence_omitted,
            "t0_occupied_overlap_raw_cycles": occupied_raw,
            "t0_occupied_complete": occupied_complete,
            "missing_count": get("missing_count"),
            "publish_outcome": MUX_DIAG1_OUTCOME_NAMES.get(
                get("publish_outcome"), get("publish_outcome")),
            "legacy_count": get("legacy_count"),
            "total_count": get("total_count"),
            "core_cycles": get("core_cycles") if version >= 2
                           else get("isr_cycles"),
            "post_core_cycles": get("post_core_cycles")
                                if version >= 2 else None,
            "inclusive_cycles": get("inclusive_cycles")
                                if version >= 2 else None,
            "finalize_cycles": (get("finalize_cycles")
                                if 2 <= version < 4 else None),
            "capture_cycles": (fields[f"{kind}_capture_cycles"]
                               if version >= 4 else None),
            "deferred_cycles": (fields[f"{kind}_deferred_cycles"]
                                if version >= 4 else None),
            "reason_mask": (fields[f"{kind}_reason_mask"]
                            if version >= 4 else None),
            "usb_captured_count": (
                fields[f"{kind}_usb_captured_count"]
                if version >= 4 else None),
            "route": (MUX_DIAG1_ROUTE_NAMES[route_code]
                      if route_code is not None and
                      route_code < len(MUX_DIAG1_ROUTE_NAMES)
                      else route_code),
            "retry": get("retry") if version >= 2 else None,
            "prev_good_inclusive_cycles": (
                get("prev_good_inclusive_cycles")
                if version >= 2 else None),
            "unresolved_deadline_next_start": (
                get("unresolved_deadline_next_start")
                if version >= 2 else None),
            "segment_unknown": get("segment_unknown")
                               if version >= 2 else None,
            "c1_config": (
                {name: get(f"c1_config_{name}") for name in (
                    "start_serial", "reset_id", "start_cycle",
                    "hclk_hz", "pclk1_hz", "pclk2_hz", "tmr2_hz",
                    "adc_hz", "period_n", "compare_k",
                    "requested_delay_us", "valid")}
                if version >= 2 and
                get("c1_config_start_serial") is not None
                else None),
            "usb_events": usb_events,
        }
    if evidence["first_t0_over"] is not None and \
            evidence["first_t0_over"]["t0_cycles"] <= 1200:
        corrupt("Mux DMA phase Diag1 first T0-over evidence is "
                "not over the 1200-cycle threshold")
    group_maxima = [fields[f"t0_{g}_max_cycles"] for g in groups
                    if fields[f"t0_{g}_max_cycles"] is not None]
    if evidence["max_t0"] is not None and group_maxima and \
            (evidence["max_t0"]["t0_cycles"] > max(group_maxima)
             or (evidence["max_t0"]["t0_cycles"] !=
                 max(group_maxima)
                 and not (version >= 4 and
                          (v4_unclassified > 0 or
                           v4_prio_unknown > 0)))):
        corrupt("Mux DMA phase Diag1 max T0 evidence disagrees "
                "with the T0 group maxima")
    if evidence["max_t0_no_usb"] is not None and \
            evidence["max_t0_no_usb"]["t0_cycles"] != \
            fields["t0_no_usb_max_cycles"]:
        corrupt("Mux DMA phase Diag1 max T0 no-USB evidence "
                "disagrees with the no-USB group maximum")
    fields["diag1_evidence"] = evidence
    if version >= 4:
        fields["diag1_deferred"] = {
            "queue_capacity": fields["deferred_queue_capacity"],
            "per_call_max": fields["deferred_per_call_max"],
            "budget_cycles": fields["deferred_budget_cycles"],
            "enqueued_count": fields["deferred_enqueued_count"],
            "processed_count": fields["deferred_processed_count"],
            "pending_count": fields["deferred_pending_count"],
            "unprocessed_count": fields["deferred_pending_count"],
            "dropped_count": fields["deferred_dropped_count"],
            "pool_incomplete_count":
                fields["deferred_pool_incomplete_count"],
            "expired_count": fields["deferred_expired_count"],
            "cutoff_count": fields["deferred_cutoff_count"],
            "cutoff_start_seq":
                fields["deferred_cutoff_start_seq"],
            "fast_no_count": fields["deferred_fast_no_count"],
            "prio_unknown_count":
                fields["deferred_prio_unknown_count"],
            "queue_max_depth": fields["deferred_queue_max_depth"],
            "processed_through_seq":
                fields["deferred_processed_through_seq"],
            "final_adc_seq": fields["deferred_final_adc_seq"],
            "calls": fields["deferred_calls"],
            "budget_exhausted_count":
                fields["deferred_budget_exhausted_count"],
            "max_cycles": fields["deferred_max_cycles"],
            "last_cycles": fields["deferred_last_cycles"],
            "total_cycles": fields["deferred_total_cycles"],
            "max_residence_cycles":
                fields["deferred_max_residence_cycles"],
            "max_residence_seq_diff":
                fields["deferred_max_residence_seq_diff"],
            "capture_max_cycles":
                fields["deferred_capture_max_cycles"],
            "capture_last_cycles":
                fields["deferred_capture_last_cycles"],
            "complete": fields["deferred_pending_count"] == 0,
            # Fix7 F7-3: long-retained seq distances are
            # modulo 2^32 in v5+ (full turn unknowable from
            # 32 bits); v4 ordering is pre-rollover.
            "processed_through_seq_distance_mod_2_32": (
                fields["deferred_final_adc_seq"]
                - fields["deferred_processed_through_seq"])
                & 0xFFFFFFFF,
            "cutoff_start_seq_distance_mod_2_32": (
                fields["deferred_final_adc_seq"]
                - fields["deferred_cutoff_start_seq"])
                & 0xFFFFFFFF,
            "seq_order_status": (
                "pre_rollover" if version < 5 else
                "modulo_unknown_full_turn"),
        }
        if fields["first_ht_valid"] is None:
            fields["diag1_first_ht"] = None
        else:
            fields["diag1_first_ht"] = {
                "adc_seq": fields["first_ht_adc_seq"],
                "reset_id": fields["first_ht_reset_id"],
                "start_serial": fields["first_ht_start_serial"],
                "entry_cycle": fields["first_ht_entry_cycle"],
                "first_t0_cycle":
                    fields["first_ht_first_t0_cycle"],
                "exit_cycle": fields["first_ht_exit_cycle"],
                "t0_cycles": fields["first_ht_t0_cycles"],
                "core_cycles": fields["first_ht_core_cycles"],
                "post_core_cycles":
                    fields["first_ht_post_core_cycles"],
                "inclusive_cycles":
                    fields["first_ht_inclusive_cycles"],
                "period_overrun": (
                    fields["first_ht_inclusive_cycles"] >= 15552
                    if fields["first_ht_inclusive_cycles"]
                    is not None else None),
                "outcome": MUX_DIAG1_OUTCOME_NAMES.get(
                    fields["first_ht_outcome"],
                    fields["first_ht_outcome"]),
                "route": MUX_DIAG1_ROUTE_NAMES[
                    fields["first_ht_route"]],
                "usb_class": (MUX_DIAG1_USB_CLASS_NAMES[
                    fields["first_ht_usb_class"]]
                    if fields["first_ht_usb_class"] is not None
                    else None),
                "capture_cycles": fields["first_ht_capture_cycles"],
                "deferred_cycles":
                    fields["first_ht_deferred_cycles"],
                "reason_mask": fields["first_ht_reason_mask"],
                "processed": bool(fields["first_ht_processed"]),
                "period_n": fields["first_ht_period_n"],
                "compare_k": fields["first_ht_compare_k"],
                "requested_delay_us":
                    fields["first_ht_requested_delay_us"],
                "prev_good_inclusive_cycles":
                    fields["first_ht_prev_good_inclusive_cycles"],
                "seq_distance_mod_2_32": (
                    fields["deferred_final_adc_seq"]
                    - fields["first_ht_adc_seq"]) & 0xFFFFFFFF,
                "seq_order_status": (
                    "pre_rollover" if version < 5 else
                    "modulo_unknown_full_turn"),
                "same_reset_generation":
                    fields["first_ht_reset_id"] ==
                    fields["reset_id"],
            }
    else:
        fields["diag1_deferred"] = None
        fields["diag1_first_ht"] = None
    if version >= 5:
        fields["diag1_paths"] = {}
        for path in MUX_DIAG1_PATH_NAMES:
            entry = {
                "count": fields[f"path_{path}_count"],
                "max_inclusive_cycles":
                    fields[f"path_{path}_max_inclusive_cycles"],
                "max_inclusive_seq":
                    fields[f"path_{path}_max_inclusive_seq"],
                "max_capture_cycles":
                    fields[f"path_{path}_max_capture_cycles"],
                "max_capture_seq":
                    fields[f"path_{path}_max_capture_seq"],
                "over_period_count":
                    fields[f"path_{path}_over_period_count"],
            }
            if version >= 6:
                for name in ("inclusive_valid_count",
                             "inclusive_invalid_count",
                             "capture_valid_count",
                             "capture_invalid_count"):
                    entry[name] = fields[f"path_{path}_{name}"]
                entry["max_validity_status"] = "explicit"
                # Unmeasured (all-invalid) is never evidence
                # of no overrun.
                # A retained max pair also proves measurement
                # even if the valid count wrapped to zero.
                entry["overrun_evidence"] = (
                    "measured" if entry[
                        "inclusive_valid_count"] != 0
                    or entry["max_inclusive_cycles"] is not None
                    else "unmeasured")
            else:
                for name in ("inclusive_valid_count",
                             "inclusive_invalid_count",
                             "capture_valid_count",
                             "capture_invalid_count"):
                    entry[name] = None
                entry["max_validity_status"] = (
                    "unknown_old_v5_no_validity_counts")
                entry["overrun_evidence"] = "unknown_old_v5"
            fields["diag1_paths"][path] = entry
        fields["diag1_events"] = {}
        for event in MUX_DIAG1_EVENT_NAMES:
            if fields[f"event_{event}_valid"] is None:
                fields["diag1_events"][event] = None
            else:
                fields["diag1_events"][event] = {
                    name: fields[f"event_{event}_{name}"]
                    for name in (
                        "start_serial", "reset_id", "adc_seq",
                        "reason_mask", "disposition",
                        "t0_cycles", "core_cycles",
                        "capture_cycles", "post_core_cycles",
                        "inclusive_cycles",
                        "next_entry_interval", "next_state",
                        "entry_cycle")
                }
                fields["diag1_events"][event]["path"] = \
                    MUX_DIAG1_PATH_NAMES[
                        fields[f"event_{event}_path"]]
    else:
        fields["diag1_paths"] = None
        fields["diag1_events"] = None
    if version >= 6:
        for event in MUX_DIAG1_OCC_EVENT_NAMES:
            prefix = f"occ_{event}_"
            if fields[prefix + "valid"] is None:
                fields["diag1_events"][event] = None
            else:
                entry = {
                    name: fields[prefix + name]
                    for name in (
                        "start_serial", "reset_id", "adc_seq",
                        "reason_mask", "disposition",
                        "t0_cycles", "core_cycles",
                        "capture_cycles", "post_core_cycles",
                        "inclusive_cycles",
                        "next_entry_interval", "next_state",
                        "entry_cycle")
                }
                entry["timing_valid"] = bool(
                    fields[prefix + "timing_valid"])
                entry["capture_valid"] = bool(
                    fields[prefix + "capture_valid"])
                entry["path"] = MUX_DIAG1_PATH_NAMES[
                    fields[prefix + "path"]]
                fields["diag1_events"][event] = entry
        prev_path = fields["primary_relation_previous_path"]
        fields["diag1_primary_relation"] = {
            "state": MUX_DIAG1_PRIMARY_RELATION_NAMES[
                fields["primary_relation_state"]],
            "intervening_count": fields[
                "primary_relation_intervening_count"],
            "generation_change": (
                bool(fields[
                    "primary_relation_generation_change"])
                if fields[
                    "primary_relation_generation_change"]
                is not None else None),
            "previous_path": (
                MUX_DIAG1_PATH_NAMES[prev_path]
                if prev_path is not None else None),
            "previous_adc_seq": fields[
                "primary_relation_previous_adc_seq"],
            "previous_start_serial": fields[
                "primary_relation_previous_start_serial"],
            "previous_reset_id": fields[
                "primary_relation_previous_reset_id"],
            "previous_timing_valid": (
                bool(fields[
                    "primary_relation_previous_timing_valid"])
                if fields[
                    "primary_relation_previous_timing_valid"]
                is not None else None),
            "restart_ht_replacement_count": fields[
                "restart_ht_replacement_count"],
            "restart_ht_retention": (
                "startup_fixed_latest_restart_serial"),
        }
        post_paths = {}
        for path in MUX_DIAG1_PATH_NAMES:
            if fields["post_a2_enabled"] != 1:
                post_paths[path] = None
                continue
            entry = {
                name: fields[f"post_a2_{path}_{name}"]
                for name in (
                    "count", "invalid_count", "missing_count",
                    "over_period_count", "max_post_a2_cycles",
                    "max_post_a2_seq",
                    "max_entry_to_a3_cycles",
                    "max_entry_to_a3_seq")
            }
            entry["valid_count_mod_2_32"] = (
                entry["count"] - entry["invalid_count"]) \
                & 0xFFFFFFFF
            for record in MUX_DIAG1_POST_RECORD_NAMES:
                prefix = f"post_a2_{path}_{record}_"
                if fields[prefix + "valid"] is None:
                    entry[record] = None
                else:
                    rec = {
                        name: fields[prefix + name]
                        for name in (
                            "reset_id", "start_serial",
                            "adc_seq", "inclusive_cycles",
                            "post_a2_cycles",
                            "entry_to_a3_cycles",
                            "next_entry_interval")
                    }
                    remaining = fields[
                        prefix + "remaining_cycles"]
                    rec["remaining_cycles"] = (
                        remaining - 0x100000000
                        if remaining >= 0x80000000
                        else remaining)
                    entry[record] = rec
            # Return margin past a3 (save/epilogue/exception
            # return) is unmeasured: never claim it from
            # entry_to_a3 alone.
            max_entry = entry["max_entry_to_a3_cycles"]
            entry["return_margin_status"] = (
                "unmeasured" if max_entry is None else
                "not_achieved_at_a3" if max_entry >= 15552
                else "pending_unmeasured_post_a3")
            post_paths[path] = entry
        fields["diag1_post_a2"] = {
            "enabled": bool(fields["post_a2_enabled"]),
            "period_cycles": 15552,
            "paths": post_paths,
            "unmeasured": (
                "post_a3_save_epilogue_exception_return"),
            "elapsed_includes_interrupt_interruption": True,
        }
    else:
        fields["diag1_primary_relation"] = None
        fields["diag1_post_a2"] = None
    return fields


def fetch_mux_phase_diag1(device, phase_info: dict,
                          timeout_ms: int = 1000,
                          query_holder: dict | None = None) -> dict:
    """Fetch the Diag1 USB correlation record (ops 16/17, D01).

    Same support/generation rules as the B1.3 record: one
    read-only QUERY (reused via ``query_holder``) decides
    support; no Diag1 feature bit means old firmware ->
    unsupported, never zero counters, and ops 16/17 are never
    sent to it.  Op 16 serves only the record committed by
    the op-8 freeze; it creates no new generation.  Failures
    raise ProfileError with a ``diag1`` dict attached so the
    caller keeps the partial JSON and exits nonzero; no
    automatic RESET or op-8 refetch is attempted.
    """
    base = {
        "snapshot_id": phase_info["snapshot_id"],
        "snapshot_reset_id": phase_info["reset_id"],
    }
    holder = query_holder if query_holder is not None else {}
    control = holder.get("control")
    if control is None and "error" in holder:
        error = _wrap_query_failure(
            "phase_diag1_query_failed",
            "Mux DMA phase Diag1 support QUERY already failed "
            f"({holder['error'].reason}): {holder['error']}; "
            "cannot tell old firmware from a reset-invalidated "
            "snapshot, so the Diag1 record is reported "
            "unmeasured",
            holder["error"], phase_info)
        error.diag1 = {"status": "error", "reason": error.reason,
                       "error": str(error),
                       "failure": error.failure, **base}
        raise error
    if control is None:
        try:
            control = _phase_control(
                device, MUX_OP_QUERY, timeout_ms,
                snapshot_id=phase_info["snapshot_id"],
                reset_id=phase_info["reset_id"])
        except ProfileError as exc:
            error = _wrap_query_failure(
                "phase_diag1_query_failed",
                "Mux DMA phase Diag1 support QUERY failed "
                f"({exc.reason}): {exc}; cannot tell old "
                "firmware from a reset-invalidated snapshot, so "
                "the Diag1 record is reported unmeasured",
                exc, phase_info)
            error.diag1 = {"status": "error",
                           "reason": error.reason,
                           "error": str(error),
                           "failure": error.failure, **base}
            raise error from exc
        holder["control"] = control
    if control["reset_id"] != phase_info["reset_id"]:
        error = ProfileError(
            "phase_snapshot_invalidated_by_reset",
            "Mux DMA phase snapshot was invalidated by a "
            "diagnostic RESET before the Diag1 readout "
            f"(snapshot reset_id {phase_info['reset_id']}, "
            f"current reset_id {control['reset_id']}); the "
            "obtained records are kept and no Diag1 counters "
            "were treated as zero",
        )
        error.diag1 = {
            "status": "error", "reason": error.reason,
            "error": str(error), **base,
            "current_reset_id": control["reset_id"],
        }
        raise error
    if not control["features"] & MUX_FEATURE_PHASE_DIAG1:
        return {
            "status": "unsupported",
            "reason": "mux_phase_diag1_unsupported",
            "error": "firmware does not support the Diag1 USB "
                     "correlation aggregate (QUERY shows no "
                     "phase-Diag1 feature and an unchanged "
                     "reset_id); no Diag1 counters were treated "
                     "as zero",
            **base,
            "current_reset_id": control["reset_id"],
        }
    try:
        _phase_send(device, MUX_OP_PHASE_DIAG1_SNAPSHOT,
                    bytes([MUX_OP_PHASE_DIAG1_SNAPSHOT]),
                    snapshot_id=phase_info["snapshot_id"],
                    reset_id=phase_info["reset_id"])
        response = _phase_read(
            device, MUX_OP_PHASE_DIAG1_SNAPSHOT, timeout_ms,
            snapshot_id=phase_info["snapshot_id"],
            reset_id=phase_info["reset_id"])
    except ProfileError as exc:
        if not hasattr(exc, "diag1"):
            exc.diag1 = {"status": "error"
                         if _is_hid_failure(exc) else "corrupt",
                         "reason": exc.reason, "error": str(exc),
                         "failure": _attach_failure(exc, "op16"),
                         **base}
        raise
    if response[0] == COMMAND_UNKNOWN:
        error = ProfileError(
            "phase_diag1_snapshot_unavailable",
            "Mux DMA phase Diag1 op "
            f"{MUX_OP_PHASE_DIAG1_SNAPSHOT} answered "
            f"{COMMAND_UNKNOWN} although the firmware "
            "advertises the Diag1 record and reset_id "
            f"{phase_info['reset_id']} is unchanged; the "
            "committed Diag1 snapshot is unavailable (not "
            "attributed to old firmware)",
        )
        error.diag1 = {
            "status": "error", "reason": error.reason,
            "error": str(error), **base,
            "current_reset_id": control["reset_id"],
        }
        raise error
    try:
        info = parse_mux_phase_diag1_info(response, phase_info)
        pages = []
        for page_index in range(info["page_count"]):
            payload = struct.pack(
                "<BHI", MUX_OP_PHASE_DIAG1_PAGE, page_index,
                info["snapshot_id"],
            )
            _phase_send(device, MUX_OP_PHASE_DIAG1_PAGE, payload,
                        page=page_index,
                        snapshot_id=info["snapshot_id"],
                        reset_id=info["reset_id"])
            header = parse_mux_header(
                _phase_read(device, MUX_OP_PHASE_DIAG1_PAGE,
                            timeout_ms, page=page_index,
                            snapshot_id=info["snapshot_id"],
                            reset_id=info["reset_id"])
            )
            if header["op"] != MUX_OP_PHASE_DIAG1_PAGE:
                raise ProfileError(
                    "op_mismatch",
                    f"Mux DMA op mismatch: got {header['op']} "
                    f"(expected {MUX_OP_PHASE_DIAG1_PAGE})",
                )
            if header["reset_id"] != info["reset_id"]:
                raise ProfileError(
                    "phase_diag1_reset_id_mismatch",
                    f"Mux DMA phase Diag1 page {page_index} "
                    f"belongs to reset_id {header['reset_id']} "
                    f"(expected {info['reset_id']}); pages from "
                    "different snapshots must not be mixed",
                )
            if header["snapshot_id"] != info["snapshot_id"]:
                raise ProfileError(
                    "phase_diag1_snapshot_id_mismatch",
                    f"Mux DMA phase Diag1 page {page_index} "
                    f"belongs to snapshot "
                    f"{header['snapshot_id']} (expected "
                    f"{info['snapshot_id']}); pages from "
                    "different snapshots must not be mixed",
                )
            if header["page_count"] != info["page_count"] \
                    or header["page_index"] != page_index:
                raise ProfileError(
                    "page_missing",
                    f"Mux DMA phase Diag1 page missing/out of "
                    f"order: requested {page_index}, got "
                    f"{header['page_index']} of "
                    f"{header['page_count']}",
                )
            expected_bytes = min(
                MUX_PAGE_DATA_SIZE,
                info["byte_length"]
                - page_index * MUX_PAGE_DATA_SIZE,
            )
            if header["data_bytes"] != expected_bytes:
                raise ProfileError(
                    "page_short",
                    f"Mux DMA phase Diag1 page {page_index} has "
                    f"{header['data_bytes']} data bytes "
                    f"(expected {expected_bytes})",
                )
            pages.append(header["data"])
        record = parse_mux_phase_diag1_record(
            b"".join(pages), info)
    except ProfileError as exc:
        if not hasattr(exc, "diag1"):
            exc.diag1 = {"status": "error"
                         if _is_hid_failure(exc) else "corrupt",
                         "reason": exc.reason, "error": str(exc),
                         "failure": _attach_failure(exc, "op17"),
                         **base}
            if "info" in locals():
                exc.diag1["info"] = info
        raise
    return {"status": "ok", "info": info, "record": record}


def _mux_phase_diag1_cross_check(result: dict):
    """Diag1 record must be the same generation as the rest."""
    info = result["info"]
    record = result["record"]
    diag1_info = result["diag1"]["info"]
    diag1 = result["diag1"]["record"]
    if diag1_info["snapshot_id"] != info["snapshot_id"] or \
            diag1_info["reset_id"] != info["reset_id"] or \
            diag1["allow_one_step"] != info["allow_one_step"]:
        raise ProfileError(
            "phase_diag1_inconsistent",
            "Mux DMA phase Diag1 snapshot/reset/allow disagrees "
            "with the normal record; records from different "
            "generations must not be mixed",
        )
    total = record.get("total_comparisons")
    if total is not None and diag1["adc_isr_count"] != total:
        raise ProfileError(
            "phase_diag1_inconsistent",
            "Mux DMA phase Diag1 adc_isr_count="
            f"{diag1['adc_isr_count']} but normal "
            f"total_comparisons={total} under snapshot_id "
            f"{info['snapshot_id']}; records from different "
            "generations must not be mixed",
        )
    current_serial = record.get("current_start_serial")
    if current_serial is not None and \
            diag1["start_serial"] != current_serial:
        raise ProfileError(
            "phase_diag1_inconsistent",
            "Mux DMA phase Diag1 start_serial="
            f"{diag1['start_serial']} but normal "
            f"current_start_serial={current_serial} under "
            f"snapshot_id {info['snapshot_id']}",
        )
    b13 = result.get("b13") or {}
    if b13.get("status") == "ok" and \
            b13["record"].get("profile_enabled") != 0:
        raise ProfileError(
            "phase_diag1_inconsistent",
            "Mux DMA phase Diag1 (profile OFF) disagrees with "
            "the B1.3 profile_enabled flag under snapshot_id "
            f"{info['snapshot_id']}",
        )


def _print_mux_phase_diag1(result: dict):
    diag1 = result.get("diag1") or {"status": "unsupported"}
    if diag1["status"] != "ok":
        reason = diag1.get("reason")
        print(f"  phase_diag1: {diag1['status']}"
              + (f" ({reason})" if reason else "")
              + " (Diag1 USB correlation not measured)")
        if diag1.get("error"):
            print(f"  phase_diag1 error: {diag1['error']}")
        return
    r = diag1["record"]
    print(
        f"  phase_diag1 c1_active={r['c1_active']} "
        f"c1_start={r['c1_start_count']} c1_end={r['c1_end_count']} "
        f"end_reason={r['c1_end_reason']} "
        f"nvic_prigroup={r['nvic_prigroup']} "
        f"prio otghs/wkup/dma1/dma2/systick="
        f"{r['nvic_prio_otghs']}/{r['nvic_prio_wkup']}/"
        f"{r['nvic_prio_dma1_ch1']}/{r['nvic_prio_dma2_ch1']}/"
        f"{r['nvic_prio_systick']} "
        f"unexpected_mask={r['nvic_unexpected_mask']} "
        f"gint_read_enabled={r['gint_read_enabled']}"
    )
    print(
        f"  usb overall hs={r['usb_hs_count']} "
        f"wkup={r['usb_wkup_count']} total={r['usb_total_count']} "
        f"max={r['usb_max_cycles']} "
        f"cumulative={r['usb_cumulative_cycles']} "
        f"band1500_1900={r['usb_band_1500_1900_count']} "
        f"gint_not_acquired={r['usb_gint_not_acquired_count']} "
        f"dma1_active={r['usb_dma1_active_count']}"
    )
    print(
        f"  usb during_c1 hs={r['usb_c1_hs_count']} "
        f"wkup={r['usb_c1_wkup_count']} "
        f"total={r['usb_c1_total_count']} "
        f"max={r['usb_c1_max_cycles']} "
        f"cumulative={r['usb_c1_cumulative_cycles']} "
        f"band1500_1900={r['usb_c1_band_1500_1900_count']}"
    )
    causes = " ".join(
        f"{cause}={r[f'usb_c1_cause_{cause}_count']}"
        for cause in MUX_DIAG1_CAUSE_NAMES)
    print(f"  usb during_c1 causes: {causes}")
    print(
        f"  adc_isr={r['adc_isr_count']} "
        f"with_usb={r['adc_isr_with_usb']} "
        f"unknown={r['adc_isr_unknown']} "
        f"missing={r['missing_event_count']} "
        f"generation_mismatch={r['generation_mismatch_count']} "
        f"total_overlap={r['total_overlap_cycles']} "
        f"unclassified={r['unclassified_cycles']}"
    )
    for segment in MUX_DIAG1_SEGMENT_NAMES:
        print(
            f"  segment {segment}: "
            f"events={r[f'segment_{segment}_event_count']} "
            f"isrs={r[f'segment_{segment}_isr_count']} "
            f"overlap={r[f'segment_{segment}_overlap_cycles']}"
        )
    for group in ("usb", "no_usb", "unknown"):
        print(
            f"  t0 {group}: count={r[f't0_{group}_count']} "
            f"total={r[f't0_{group}_total_cycles']} "
            f"max={r[f't0_{group}_max_cycles']} "
            f"over1200={r[f't0_{group}_over1200_count']}"
        )
    print(
        f"  diag overhead usb_log_max={r['usb_log_max_cycles']} "
        f"adc_finalize_max={r['adc_finalize_max_cycles']} "
        f"adc_finalize_last={r['adc_finalize_last_cycles']}"
    )
    if r.get("diag1_version", 1) >= 2:
        print(
            f"  diag1 v2 current_config={r.get('current_config')} "
            f"c1_config={r.get('c1_config')}"
        )
        print(
            f"  inclusive core_max={r['adc_core_max_cycles']} "
            f"max={r['adc_inclusive_max_cycles']} "
            f"over_period={r['adc_inclusive_over_period_count']} "
            f"retry={r['adc_retry_count']} "
            f"retry_max={r['adc_retry_inclusive_max_cycles']} "
            f"retry_over="
            f"{r['adc_retry_inclusive_over_period_count']} "
            f"contradictions={r['contradiction_event_count']} "
            f"events/{r['contradiction_adc_isr_count']} isrs "
            f"raw_t0_overlap={r['t0_raw_overlap_isr_count']} isrs/"
            f"{r['t0_raw_overlap_event_count']} events "
            f"unresolved_deadline_next_start="
            f"{r['unresolved_deadline_next_start_count']}"
        )
    if r.get("diag1_version", 1) >= 4:
        d = r.get("diag1_deferred") or {}
        print(
            f"  diag1 v4 deferred enqueued={d.get('enqueued_count')} "
            f"processed={d.get('processed_count')} "
            f"pending/unprocessed={d.get('pending_count')} "
            f"dropped={d.get('dropped_count')} "
            f"pool_incomplete={d.get('pool_incomplete_count')} "
            f"expired={d.get('expired_count')} "
            f"cutoff={d.get('cutoff_count')} "
            f"(from seq {d.get('cutoff_start_seq')}) "
            f"fast_no={d.get('fast_no_count')} "
            f"prio_unknown={d.get('prio_unknown_count')} "
            f"max_depth={d.get('queue_max_depth')} "
            f"processed_through={d.get('processed_through_seq')} "
            f"final_adc_seq={d.get('final_adc_seq')} "
            f"complete={d.get('complete')}"
        )
        print(
            f"  diag1 v4 deferred time max/last/total="
            f"{d.get('max_cycles')}/{d.get('last_cycles')}/"
            f"{d.get('total_cycles')} calls={d.get('calls')} "
            f"budget_exhausted={d.get('budget_exhausted_count')} "
            f"max_residence={d.get('max_residence_cycles')}cy/"
            f"{d.get('max_residence_seq_diff')}seq "
            f"capture_max/last={d.get('capture_max_cycles')}/"
            f"{d.get('capture_last_cycles')}"
        )
        ht = r.get("diag1_first_ht")
        if ht is None:
            print("  first_ht: none")
        else:
            print(
                f"  first_ht adc_seq={ht['adc_seq']} "
                f"start_serial={ht['start_serial']} "
                f"t0={ht['t0_cycles']} core/post/inclusive="
                f"{ht['core_cycles']}/{ht['post_core_cycles']}/"
                f"{ht['inclusive_cycles']} "
                f"period_overrun={ht['period_overrun']} "
                f"outcome={ht['outcome']} route={ht['route']} "
                f"class={ht['usb_class']} "
                f"capture={ht['capture_cycles']} "
                f"deferred={ht['deferred_cycles']} "
                f"reason_mask=0x{ht['reason_mask']:03X} "
                f"processed={ht['processed']} "
                f"N/K={ht['period_n']}/{ht['compare_k']} "
                f"requested={ht['requested_delay_us']}us"
            )
    if r.get("diag1_version", 1) >= 5:
        for name in MUX_DIAG1_PATH_NAMES:
            entry = (r.get("diag1_paths") or {}).get(name) or {}
            print(
                f"  diag1 path {name}: count={entry.get('count')} "
                f"inclusive_valid/invalid="
                f"{entry.get('inclusive_valid_count')}/"
                f"{entry.get('inclusive_invalid_count')} "
                f"max_inclusive={entry.get('max_inclusive_cycles')}"
                f"@{entry.get('max_inclusive_seq')} "
                f"max_capture={entry.get('max_capture_cycles')}"
                f"@{entry.get('max_capture_seq')} "
                f"over={entry.get('over_period_count')} "
                f"overrun_evidence={entry.get('overrun_evidence')}")
    if r.get("diag1_version", 1) >= 6:
        relation = r.get("diag1_primary_relation") or {}
        print(
            f"  diag1 primary_relation={relation.get('state')} "
            f"intervening={relation.get('intervening_count')} "
            f"generation_change={relation.get('generation_change')} "
            f"restart_intervened="
            f"{relation.get('generation_change') is True} "
            f"previous={relation.get('previous_path')}"
            f"@{relation.get('previous_adc_seq')} "
            f"restart_ht_replacements="
            f"{relation.get('restart_ht_replacement_count')}")
        post = r.get("diag1_post_a2") or {}
        print(
            f"  diag1 post_a2 enabled={post.get('enabled')} "
            f"unmeasured={post.get('unmeasured')}")
        if post.get("enabled"):
            for name in MUX_DIAG1_PATH_NAMES:
                entry = (post.get("paths") or {}).get(name) or {}
                print(
                    f"  diag1 post_a2 {name}: "
                    f"count={entry.get('count')} "
                    f"invalid={entry.get('invalid_count')} "
                    f"missing={entry.get('missing_count')} "
                    f"max_post_a2={entry.get('max_post_a2_cycles')}"
                    f"@{entry.get('max_post_a2_seq')} "
                    f"max_entry_to_a3="
                    f"{entry.get('max_entry_to_a3_cycles')}"
                    f"@{entry.get('max_entry_to_a3_seq')} "
                    f"over={entry.get('over_period_count')} "
                    f"return_margin="
                    f"{entry.get('return_margin_status')}")
    for kind in MUX_DIAG1_EVIDENCE_KINDS:
        ev = r["diag1_evidence"][kind]
        if ev is None:
            print(f"  evidence {kind}: none")
        else:
            print(
                f"  evidence {kind}: adc_seq={ev['adc_seq']} "
                f"t0={ev['t0_cycles']} class={ev['usb_class']} "
                f"overlap_t0={ev['usb_overlap_t0_cycles']} "
                f"residual={ev['t0_residual_cycles']} "
                f"({ev['t0_residual_status']}) "
                f"handler_residual="
                f"{ev.get('t0_handler_residual_cycles')} "
                f"occupied_residual="
                f"{ev.get('t0_occupied_residual_cycles')} "
                f"unknown_reason={ev.get('usb_unknown_reason')} "
                f"core/post/inclusive={ev.get('core_cycles')}/"
                f"{ev.get('post_core_cycles')}/"
                f"{ev.get('inclusive_cycles')} "
                f"usb_events={ev['usb_event_count']} "
                f"omitted={ev['usb_omitted_count']} "
                f"candidate/stored/evidence_omitted="
                f"{ev.get('usb_evidence_candidate_count')}/"
                f"{ev.get('usb_stored_count')}/"
                f"{ev.get('usb_evidence_omitted_count')} "
                f"occupied_raw/complete="
                f"{ev.get('t0_occupied_overlap_raw_cycles')}/"
                f"{ev.get('t0_occupied_complete')} "
                f"missing={ev['missing_count']} "
                f"outcome={ev['publish_outcome']} "
                f"attempts={ev['legacy_count']}/"
                f"{ev['total_count']}"
            )


def _mux_phase_block_text(fields: dict, prefix: str) -> str:
    if not fields[f"{prefix}_valid"]:
        return "none"
    get = lambda name: fields[f"{prefix}_{name}"]
    return (
        f"old={get('old_fault_reason')}/{get('old_detail_reason')} "
        f"mask=0x{get('old_fail_mask'):02X} "
        f"new_class={MUX_PHASE_CLASS_NAMES.get(
            get('new_classification'), get('new_classification'))} "
        f"new_reject={MUX_PHASE_REJECT_REASON_NAMES.get(
            get('new_reject_reason'), get('new_reject_reason'))} "
        f"selected_attempt={get('selected_attempt')} "
        f"attempts={get('attempt_count')} boundary={get('boundary')} "
        f"half={get('half_flag')} start_serial={get('start_serial')} "
        f"entry_cycle={get('entry_cycle')} "
        f"prev=[{get('prev_t0_cycle')},{get('prev_t1_cycle')}] "
        f"prev_cnt={get('prev_cnt_after')} "
        f"prev_pos={get('prev_position')} "
        f"curr=[{get('curr_t0_cycle')},{get('curr_t1_cycle')}] "
        f"curr_cnt={get('curr_cnt_after')} "
        f"curr_pos={get('curr_position')} "
        f"expected_ticks={get('expected_elapsed_ticks')} "
        f"allowed_ticks=[{get('allowed_lo_ticks')},"
        f"{get('allowed_hi_ticks')}] "
        f"flags=0x{get('flags_before'):02X}->0x{get('flags_after'):02X}"
    )


def print_mux_phase(result: dict):
    info = result["info"]
    f = result["record"]
    build = ("B2 experiment (one-step publication enabled)"
             if f["allow_one_step"] else
             "B1 comparison (old judgement publishes)")
    print(
        f"[mux-phase] {build} mode={mux_mode_label(f['mode'])} "
        f"snapshot_id={info['snapshot_id']} "
        f"current_start_serial={f['current_start_serial']} "
        f"current_path={f['current_adc_start_path']} "
        f"({MUX_ADC_PATH_NAMES.get(f['current_adc_start_path'], 'unknown')}) "
        "counters=since boot (survive diagnostic RESET)"
    )
    print(f"  total_comparisons={f['total_comparisons']}")
    if f["legacy_comparison_active"]:
        print(
            f"  both_accept={f['both_accept']} "
            f"both_reject={f['both_reject']} "
            f"old_only_accept={f['old_only_accept']} "
            f"new_only_accept={f['new_only_accept']} "
            f"additional_observation_needed="
            f"{f['additional_observation_needed']}"
        )
    else:
        print("  old/new cross counts: not measured in B2 build "
              "(no double judgement on the success path)")
    print(
        f"  normal_selected={f['normal_selected']} "
        f"one_step_phase_candidates={f['one_step_phase_candidates']} "
        f"one_step_selected={f['one_step_selected']} "
        f"one_step_adopted={f['one_step_adopted']} "
        # Normal-record continuity is ONE_STEP-only; STEP0
        # continuity is printed from the extension below.
        f"one_step_continuity_confirmed={f['continuity_confirmed']} "
        f"one_step_continuity_unknown={f['continuity_unknown']} "
        f"one_step_continuity_mismatch={f['continuity_mismatch']} "
        f"consecutive_one_step_rejects="
        f"{f['consecutive_one_step_rejects']}"
    )
    published = f["published_since_restart"]
    print(
        f"  published_since_restart="
        f"{published if published is not None else 'not measured'} "
        f"max_isr_cycles={f['max_isr_cycles']} "
        f"max_entry_to_first_gpio_cycles="
        f"{f['max_entry_to_first_gpio_cycles']}"
    )
    if f["irq_entry_interval_last_cycles"] is None:
        print("  irq_entry_interval: not measured yet "
              "(fewer than two mux interrupts)")
    else:
        print(
            f"  irq_entry_interval_cycles min="
            f"{f['irq_entry_interval_min_cycles']} "
            f"max={f['irq_entry_interval_max_cycles']} "
            f"last={f['irq_entry_interval_last_cycles']} "
            f"buckets[<8,[8,9),[9,10),>=10 steps]="
            f"{f['irq_entry_interval_bucket0']},"
            f"{f['irq_entry_interval_bucket1']},"
            f"{f['irq_entry_interval_bucket2']},"
            f"{f['irq_entry_interval_bucket3']}"
        )
    irq_disable = f["irq_disable_max_cycles"]
    print(
        "  irq_disable_max_cycles="
        + (str(irq_disable) if irq_disable is not None
           else "not measured")
    )
    retry = [
        f"{name}={f[f'retry_count_{name}']}"
        for name in MUX_PHASE_RETRY_CATEGORY_NAMES
        if f[f"retry_count_{name}"]
    ]
    print(f"  retry_counts: {', '.join(retry) if retry else 'none'}")
    rejects = [
        f"{MUX_PHASE_REJECT_REASON_NAMES[i]}="
        f"{f[f'reject_count_{MUX_PHASE_REJECT_REASON_NAMES[i].lower()}']}"
        for i in range(1, len(MUX_PHASE_REJECT_REASON_NAMES))
        if f[f"reject_count_{MUX_PHASE_REJECT_REASON_NAMES[i].lower()}"]
    ]
    print(f"  reject_counts: {', '.join(rejects) if rejects else 'none'}")
    print(f"  first_mismatch: "
          f"{_mux_phase_block_text(f, 'first_mismatch')}")
    print(f"  first_phase_fault: "
          f"{_mux_phase_block_text(f, 'first_phase_fault')}")
    print(f"  last_reject: {_mux_phase_block_text(f, 'last_reject')}")
    ext = result.get("ext") or {"status": "unsupported"}
    if ext["status"] != "ok":
        reason = ext.get("reason")
        print(f"  phase_ext: {ext['status']}"
              + (f" ({reason})" if reason else "")
              + " (B1.1 extension counters not measured)")
        if ext.get("error"):
            print(f"  phase_ext error: {ext['error']}")
        _print_mux_phase_retry(result)
        _print_mux_phase_b13(result)
        _print_mux_phase_diag1(result)
        return
    e = ext["record"]
    print(
        f"  phase_ext allow_step0_complete={e['allow_step0_complete']} "
        f"comparison_retry_enabled={e['comparison_retry_enabled']} "
        f"step0_candidates={e['step0_candidates']} "
        f"step0_confirmed={e['step0_continuity_confirmed']} "
        f"step0_unknown={e['step0_continuity_unknown']} "
        f"step0_mismatch={e['step0_continuity_mismatch']} "
        f"step0_selected={e['step0_selected']} "
        f"step0_adopted={e['step0_adopted']} "
        f"step0_boundary_crossed={e['step0_boundary_crossed']}"
    )
    print(
        f"  one_step confirmed={e['one_step_continuity_confirmed']} "
        f"unknown={e['one_step_continuity_unknown']} "
        f"mismatch={e['one_step_continuity_mismatch']} "
        f"additional_observation executed="
        f"{e['additional_observation_executed']} attempts="
        f"{e['additional_observation_attempts']} recovered="
        f"{e['additional_observation_recovered']} unconfirmed="
        f"{e['additional_observation_unconfirmed']} max_cycles="
        f"{e['additional_observation_max_cycles']}"
    )
    print(
        f"  entry_to_first_gpio count={e['entry_gpio_count']} "
        f"median_bucket<={e['entry_gpio_median_bucket_upper_cycles']} "
        f"p99_bucket<={e['entry_gpio_p99_bucket_upper_cycles']} "
        f"max={e['entry_gpio_max_cycles']} buckets="
        + ",".join(str(e[f"entry_gpio_bucket{i}"]) for i in range(6))
    )
    for name in MUX_PHASE_PATH_NAMES:
        print(
            f"  path {name}: count={e[f'path_{name}_count']} "
            f"max_cycles={e[f'path_{name}_max_cycles']} "
            f"over_period={e[f'path_{name}_over_period']}"
        )
    print(f"  first_step0: {_mux_phase_block_text(e, 'first_step0')}")
    _print_mux_phase_retry(result)
    _print_mux_phase_b13(result)
    _print_mux_phase_diag1(result)


def _mux_phase_retry_evidence_text(fields: dict, prefix: str) -> str:
    if not fields.get(f"{prefix}_valid"):
        return "none"
    get = lambda name: fields[f"{prefix}_{name}"]
    attempts = []
    for i in range(get("phase_count")):
        attempts.append(
            f"[{i}] adc={get(f'attempt{i}_adc_before')}->"
            f"{get(f'attempt{i}_adc_after')} "
            f"gpio={get(f'attempt{i}_gpio_before')}->"
            f"{get(f'attempt{i}_gpio_after')} "
            f"cnt={get(f'attempt{i}_cnt_before')}->"
            f"{get(f'attempt{i}_cnt_after')} "
            f"odt={get(f'attempt{i}_odt')} "
            f"t=[{get(f'attempt{i}_t0_delta')},"
            f"{get(f'attempt{i}_t1_delta')}] "
            f"flags=0x{get(f'attempt{i}_flags_before'):02X}->"
            f"0x{get(f'attempt{i}_flags_after'):02X}")
    return (
        f"half={get('half_flag')} start_serial={get('start_serial')} "
        f"legacy={get('legacy_count')} phase={get('phase_count')} "
        f"pre_reject={MUX_PHASE_REJECT_REASON_NAMES.get(
            get('pre_reject_reason'), get('pre_reject_reason'))} "
        f"post_reject={MUX_PHASE_REJECT_REASON_NAMES.get(
            get('post_reject_reason'), get('post_reject_reason'))} "
        f"post_class={MUX_PHASE_CLASS_NAMES.get(
            get('post_classification'), get('post_classification'))} "
        f"main_cause={MUX_PHASE_RETRY_MAIN_CAUSE_NAMES.get(
            get('main_cause'), get('main_cause'))} "
        f"cause_bits=0x{get('cause_bits'):03X}"
        f"({mux_phase_cause_bit_names(get('cause_bits'))}) "
        f"decision_delta={get('decision_delta_cycles')} "
        f"extra_start_delta={get('extra_start_delta_cycles')} "
        f"final_t1_delta={get('final_t1_delta_cycles')} "
        + " ".join(attempts)
    )


def _print_mux_phase_retry(result: dict):
    retry = result.get("retry") or {"status": "unsupported"}
    if retry["status"] != "ok":
        reason = retry.get("reason")
        print(f"  phase_retry: {retry['status']}"
              + (f" ({reason})" if reason else "")
              + " (B1.2 retry counters not measured)")
        if retry.get("error"):
            print(f"  phase_retry error: {retry['error']}")
        return
    r = retry["record"]

    def rate(value):
        return "n/a" if value is None else f"{value:.4f}"

    def ppm(value):
        return "n/a" if value is None else f"{value:.2f}"

    print(
        f"  phase_retry comparison_retry_enabled="
        f"{r['comparison_retry_enabled']} "
        f"allow_step0_complete={r['allow_step0_complete']} "
        f"requested={r['requested']} executed={r['executed']} "
        f"attempts={r['attempts']} recovered={r['recovered']} "
        f"unresolved={r['unresolved']} "
        f"unexpected_extra={r['unexpected_extra']} "
        f"execution_rate={rate(r['execution_rate'])} "
        f"recovery_rate={rate(r['recovery_rate'])} "
        f"identities_ok={r['identities_ok']}"
    )
    print(
        f"  retry skipped global={r['skipped_global']} "
        f"not_reobservable={r['skipped_not_reobservable']} "
        f"stable={r['skipped_stable']} cap={r['skipped_cap']} "
        f"deadline_before_start={r['skipped_deadline_before_start']} "
        f"other={r['skipped_other']} "
        f"other_detail={r['skipped_other_detail']} "
        f"unresolved global={r['unresolved_global']} "
        f"deadline_during={r['unresolved_deadline_during']} "
        f"deadline_next_start={r['unresolved_deadline_next_start']} "
        f"stable_reject={r['unresolved_stable_reject']} "
        f"cap={r['unresolved_cap']} other={r['unresolved_other']}"
    )
    print(
        f"  retry recovered normal={r['recovered_normal']} "
        f"step0={r['recovered_step0']} one_step="
        f"{r['recovered_one_step']} pre_old_only={r['pre_old_only']} "
        f"post_old_only={r['post_old_only']} "
        f"pre_old_only_ppm={ppm(r.get('pre_old_only_ppm'))} "
        f"post_old_only_ppm={ppm(r.get('post_old_only_ppm'))}"
    )
    print(
        f"  retry timing entry_to_t0_max={r['entry_to_t0_max_cycles']} "
        f"t0_to_first_gpio_max={r['t0_to_first_gpio_max_cycles']} "
        f"first_t1_to_decision_max="
        f"{r['first_t1_to_decision_max_cycles']} "
        f"first_t0_to_final_t1_max="
        f"{r['first_t0_to_final_t1_max_cycles']} "
        f"retry_isr_count={r['retry_isr_count']} "
        f"retry_isr_max_cycles={r['retry_isr_max_cycles']}"
    )
    print(
        "  entry_gpio_over1200 by route: "
        + " ".join(
            f"{name}={r[f'entry_gpio_over1200_{name}']}"
            for name in MUX_PHASE_PATH_NAMES[:4])
        + f" max_example={r['entry_gpio_max_example_cycles']} "
        f"route={r['entry_gpio_max_example_route']} "
        f"interval={r['entry_gpio_max_example_interval_cycles']} "
        f"cmd_id={r['entry_gpio_max_example_cmd_id']} "
        f"cmd_op={r['entry_gpio_max_example_cmd_op']} "
        f"cmd_page={r['entry_gpio_max_example_cmd_page']} "
        f"cmd_in_progress="
        f"{r['entry_gpio_max_example_cmd_in_progress']}"
    )
    for prefix in ("first_skipped", "first_unresolved",
                   "first_recovered"):
        print(f"  {prefix}: "
              f"{_mux_phase_retry_evidence_text(r, prefix)}")


def _print_mux_phase_b13(result: dict):
    b13 = result.get("b13") or {"status": "unsupported"}
    if b13["status"] != "ok":
        reason = b13.get("reason")
        print(f"  phase_b13: {b13['status']}"
              + (f" ({reason})" if reason else "")
              + " (B1.3 profile/retry-follow counters not measured)")
        if b13.get("error"):
            print(f"  phase_b13 error: {b13['error']}")
        return
    r = b13["record"]
    print(
        f"  phase_b13 profile_enabled={r['profile_enabled']} "
        f"comparison_retry_enabled={r['comparison_retry_enabled']} "
        f"retry_follow count={r['retry_follow_count']} "
        f"fault={r['retry_follow_fault_count']} "
        f"gpio_range={r['retry_follow_gpio_range']} "
        f"adc_range={r['retry_follow_adc_range']} "
        f"order={r['retry_follow_order']} "
        f"interval_max={r['retry_follow_interval_max_cycles']} "
        f"prev_isr_max={r['retry_follow_prev_isr_max_cycles']} "
        f"entry_to_gpio_max="
        f"{r['retry_follow_entry_to_gpio_max_cycles']}"
    )
    if r["profile_enabled"]:
        print(
            f"  profile isr_count={r['profile_isr_count']} "
            f"max_isr_total_cycles="
            f"{r['profile_max_isr_total_cycles']} "
            f"extra_attempt_max_cycles="
            f"{r['extra_attempt_max_cycles']} "
            f"extra_attempt_total_count="
            f"{r['extra_attempt_total_count']} "
            f"profile_anomaly_count={r.get('profile_anomaly_count')}"
        )
        for segment in MUX_PROFILE_SEGMENT_NAMES:
            count = r[f"segment_{segment}_count"]
            if count is None:
                print(f"  segment {segment}: not executed")
                continue
            average = r[f"segment_{segment}_average_cycles"]
            print(
                f"  segment {segment}: count={count} "
                f"max={r[f'segment_{segment}_max_cycles']} "
                f"average={average:.1f} "
                f"cumulative="
                f"{r[f'segment_{segment}_cumulative_cycles']} "
                f"at_max_isr="
                f"{r[f'segment_{segment}_at_max_isr_cycles']}"
            )
    if r.get("first_follow_fault_valid"):
        get = lambda name: r[f"first_follow_fault_{name}"]
        print(
            f"  first_follow_fault: start_serial="
            f"{get('start_serial')} reset_id={get('reset_id')} "
            f"prev_entry={get('prev_entry_cycle')} "
            f"prev_isr_cycles={get('prev_isr_cycles')} "
            f"prev_half={get('prev_half_flag')} "
            f"prev_extra_attempts={get('prev_extra_attempts')} "
            f"prev_cause_bits=0x{get('prev_early_cause_bits'):03X}"
            f"({mux_phase_cause_bit_names(get('prev_early_cause_bits'))}) "
            f"prev_decision_delta="
            f"{get('prev_decision_delta_cycles')} "
            f"prev_extra_start_delta="
            f"{get('prev_extra_start_delta_cycles')} "
            f"prev_legacy_accepted={get('prev_legacy_accepted')} "
            f"prev_post_reject="
            f"{MUX_PHASE_REJECT_REASON_NAMES.get(get('prev_post_reject_reason'), get('prev_post_reject_reason'))} "
            f"follow_entry={get('follow_entry_cycle')} "
            f"follow_interval={get('follow_interval_cycles')} "
            f"follow_entry_to_gpio="
            f"{get('follow_entry_to_gpio_cycles')} "
            f"follow_half={get('follow_half_flag')} "
            f"follow_legacy_fault={get('follow_legacy_fault_reason')} "
            f"follow_legacy_detail="
            f"{MUX_FAULT_DETAIL_NAMES.get(get('follow_legacy_detail_reason'), get('follow_legacy_detail_reason'))} "
            f"follow_phase_reject="
            f"{MUX_PHASE_REJECT_REASON_NAMES.get(get('follow_phase_reject_reason'), get('follow_phase_reject_reason'))} "
            f"follow_attempts={get('follow_attempt_count')} "
            f"follow_adc_before={get('follow_adc_before')} "
            f"follow_gpio={get('follow_gpio_before')}->"
            f"{get('follow_gpio_after')} odt={get('follow_odt')} "
            f"cnt_after={get('follow_cnt_after')} "
            f"flags_after=0x{(get('follow_flags_after') or 0):02X}"
        )
    else:
        print("  first_follow_fault: none")


def mux_snapshot_intrinsic_issue(snapshot: dict) -> str | None:
    """Reason a mux DMA snapshot cannot serve as a baseline, or None.

    Sticky error flags (DMA error, fallback, latched fault, ...) do
    not make a baseline unusable by themselves; window validation
    localizes them by flag/counter transitions.  A read failure, a
    missing snapshot/clock validity flag or a zero clock means the
    values themselves cannot be trusted.
    """
    flags = snapshot["state_flags"]
    # READ_FAILED describes this capture, so neither endpoint of a
    # delta (including the initial baseline) may carry it.
    if flags & MUX_STATE_READ_FAILED:
        return "read_failed"
    if not flags & MUX_STATE_SNAPSHOT_VALID:
        return "snapshot_invalid"
    if not flags & MUX_STATE_CLOCK_VALID:
        return "clock_invalid"
    if snapshot["clock_hz"] <= 0:
        return "clock_hz_zero"
    return None


def parse_profile_snapshot(data: bytes) -> dict:
    """Parse the reassembled 1112-byte snapshot (all little-endian)."""
    if len(data) < PROFILE_SNAPSHOT_BYTES:
        raise ProfileError(
            "short_snapshot",
            f"Scan profile snapshot too short: {len(data)} bytes "
            f"(expected {PROFILE_SNAPSHOT_BYTES})",
        )
    data = data[:PROFILE_SNAPSHOT_BYTES]

    def u32(offset):
        return struct.unpack_from("<I", data, offset)[0]

    def u64(offset):
        return struct.unpack_from("<Q", data, offset)[0]

    snapshot = {
        "elapsed_cycles": u64(0),
        "generation": u32(8),
        "matrix_scan_count": u32(12),
        "overload_missed": u32(16),
        "divider": u32(20),
        "clock_hz": u32(24),
        "state_flags": u32(28),
        "reset_id": u32(32),
        "snapshot_id": u32(36),
        "irq_outer_cycles": u64(40),
        "dma_total": u32(48),
        "dma_normal": u32(52),
        "dma_error": u32(56),
        "dma_other": u32(60),
        "dma_cycles": u64(64),
        "dma_max_cycles": u32(72),
        "timer_count": u32(76),
        "timer_cycles": u64(80),
        "timer_max_cycles": u32(88),
        "read_fail_count": u32(92),
        "irq_gt_wall_count": u32(96),
        "pair_mismatch_count": u32(100),
        "matrix_calls": u32(104),
        "matrix_executed": u32(108),
        "matrix_pre_schedule": u32(112),
        "matrix_other_return": u32(116),
        "matrix_resync": u32(120),
        "matrix_lag0": u32(124),
        "matrix_lag1": u32(128),
        "matrix_lag2": u32(132),
        "matrix_lag3plus": u32(136),
        "fast_count": u32(140),
        "fast_wall_cycles": u64(144),
        "fast_irq_cycles": u64(152),
        "fast_max_wall_cycles": u32(160),
        "fast_max_net_cycles": u32(164),
        "gap_count": u32(168),
        "gap_cycles": u64(172),
        "gap_irq_cycles": u64(180),
        "gap_max_cycles": u32(188),
        "period_count": u32(192),
        "period_cycles": u64(196),
        "period_max_cycles": u32(204),
        "period_gt_62p5_count": u32(208),
        "period_gt_125_count": u32(212),
        "period_gt_250_count": u32(216),
        "gap_gt_62p5_count": u32(220),
        "gap_gt_125_count": u32(224),
        "gap_gt_250_count": u32(228),
        "budget_breaks_total": u32(232),
        "diagnostic_mode_active": u32(236),
        "main_loop_count": u64(240),
        "adc_start_path": u32(248),
        "hw_fallback_count": u32(252),
        "analog_dma_error_count": u32(256),
        "threshold_62p5_cycles": u32(260),
        "ambiguous_wrap_count": u32(264),
        "reserved": u32(268),
        "host_timestamp_mid": None,
        "tasks": [],
    }
    for task_id in range(PROFILE_TASK_COUNT):
        base = PROFILE_TASK_OFFSET + task_id * PROFILE_TASK_RECORD_SIZE

        def tu32(offset, base=base):
            return struct.unpack_from("<I", data, base + offset)[0]

        def tu64(offset, base=base):
            return struct.unpack_from("<Q", data, base + offset)[0]

        wall = tu64(8)
        irq = tu64(16)
        snapshot["tasks"].append(
            {
                "task_id": task_id,
                "task_name": PROFILE_TASK_NAMES[task_id],
                "calls": tu32(0),
                "budget_breaks": tu32(4),
                "wall_cycles": wall,
                "irq_cycles": irq,
                "net_cycles": wall - irq,
                "max_wall_cycles": tu32(24),
                "max_net_cycles": tu32(28),
                "delay_total_us": tu64(32),
                "delay_max_us": tu32(40),
                "delay_ge_period_count": tu32(44),
                "matrix_deadline_crossed_count": tu32(48),
                "matrix_overdue_at_start_count": tu32(52),
            }
        )
    return snapshot


def fetch_profile_snapshot(device, timeout_ms: int = 1000) -> dict:
    """Commit one snapshot and read all of its pages.

    Every page must belong to the committed snapshot_id/reset_id; mixed,
    missing or short pages raise ProfileError with the exclude reason.
    The returned snapshot carries host_timestamp_mid (midpoint of the
    commit request/response) and fetch_round_trip_s for host-time rates.
    """
    fetch_start = time.monotonic()
    send_command(device, COMMAND_SCAN_PROFILE, bytes([PROFILE_OP_COMMIT]))
    commit_response = _profile_read_response(
        device, timeout_ms, PROFILE_OP_COMMIT
    )
    commit_receive = time.monotonic()
    control = parse_profile_control(commit_response, PROFILE_OP_COMMIT)
    snapshot_id = control["snapshot_id"]
    reset_id = control["reset_id"]

    pages = []
    for page_index in range(PROFILE_PAGE_COUNT):
        payload = struct.pack("<BHI", PROFILE_OP_PAGE, page_index, snapshot_id)
        send_command(device, COMMAND_SCAN_PROFILE, payload)
        header = parse_profile_header(
            _profile_read_response(device, timeout_ms, PROFILE_OP_PAGE)
        )
        if header["op"] != PROFILE_OP_PAGE:
            raise ProfileError(
                "op_mismatch",
                f"Scan profile page op mismatch: got {header['op']} "
                f"(expected {PROFILE_OP_PAGE})",
            )
        if header["snapshot_id"] != snapshot_id:
            raise ProfileError(
                "snapshot_id_mismatch",
                f"Scan profile page {page_index} belongs to snapshot "
                f"{header['snapshot_id']} (expected {snapshot_id}); "
                "pages from different snapshots must not be mixed",
            )
        if header["reset_id"] != reset_id:
            raise ProfileError(
                "reset_id_mismatch",
                f"Scan profile page {page_index} belongs to reset "
                f"{header['reset_id']} (expected {reset_id})",
            )
        if header["page_count"] != PROFILE_PAGE_COUNT:
            raise ProfileError(
                "page_count_mismatch",
                f"Scan profile page_count {header['page_count']} "
                f"(expected {PROFILE_PAGE_COUNT})",
            )
        if header["page_index"] != page_index:
            raise ProfileError(
                "page_missing",
                f"Scan profile page missing/out of order: requested "
                f"{page_index}, got {header['page_index']}",
            )
        expected_bytes = min(
            PROFILE_PAGE_DATA_SIZE,
            PROFILE_SNAPSHOT_BYTES - page_index * PROFILE_PAGE_DATA_SIZE,
        )
        if header["data_bytes"] != expected_bytes:
            raise ProfileError(
                "page_short",
                f"Scan profile page {page_index} has "
                f"{header['data_bytes']} data bytes "
                f"(expected {expected_bytes})",
            )
        pages.append(header["data"])

    snapshot = parse_profile_snapshot(b"".join(pages))
    if snapshot["snapshot_id"] != snapshot_id:
        raise ProfileError(
            "snapshot_id_mismatch",
            f"Snapshot body id {snapshot['snapshot_id']} does not match "
            f"committed snapshot {snapshot_id}",
        )
    if snapshot["reset_id"] != reset_id:
        raise ProfileError(
            "reset_id_mismatch",
            f"Snapshot body reset_id {snapshot['reset_id']} does not match "
            f"committed reset {reset_id}",
        )
    if control["clock_hz"] and snapshot["clock_hz"] != control["clock_hz"]:
        raise ProfileError(
            "clock_hz_mismatch",
            f"Snapshot clock_hz {snapshot['clock_hz']} does not match "
            f"commit clock_hz {control['clock_hz']}",
        )
    snapshot["host_timestamp_mid"] = (fetch_start + commit_receive) / 2.0
    snapshot["fetch_round_trip_s"] = time.monotonic() - fetch_start
    snapshot["control"] = control
    return snapshot


def profile_snapshot_intrinsic_issue(snapshot: dict) -> str | None:
    """Reason a snapshot cannot serve as a baseline, or None if usable.

    Sticky error flags (DMA error, fallback history, ...) do not make a
    baseline unusable by themselves; window validation localizes them by
    counter/flag transitions.  A missing snapshot/clock validity flag or
    a zero clock means the values themselves cannot be trusted.
    """
    flags = snapshot["state_flags"]
    if not flags & PROFILE_STATE_SNAPSHOT_VALID:
        return "snapshot_invalid"
    if not flags & PROFILE_STATE_CLOCK_VALID:
        return "clock_invalid"
    if snapshot["clock_hz"] <= 0:
        return "clock_hz_zero"
    if snapshot["elapsed_cycles"] <= 0:
        return "elapsed_zero"
    return None


def uint32_delta(cur: int, prev: int) -> int:
    return (cur - prev) & 0xFFFFFFFF


def make_sample(diag: dict, send_time: float, receive_time: float) -> dict:
    return {
        "timestamp_mid": (send_time + receive_time) / 2.0,
        "round_trip_s": receive_time - send_time,
        "generation": diag["full_scan_generation"],
        "matrix_scan_count": diag["scan_count"],
        "overload_missed": diag["overload_missed_generation_count"],
        "divider": diag["matrix_processing_divider"],
        "coalesced": diag["coalesced_generation_count"],
        "budget_exhausted": diag["scheduler_budget_exhausted_count"],
    }


def compute_windows(samples: list[dict], max_gap: float | None) -> list[dict]:
    windows = []
    for previous, current in zip(samples, samples[1:]):
        dt = current["timestamp_mid"] - previous["timestamp_mid"]
        dG = uint32_delta(current["generation"], previous["generation"])
        dM = uint32_delta(
            current["matrix_scan_count"], previous["matrix_scan_count"]
        )
        dL = uint32_delta(current["overload_missed"], previous["overload_missed"])
        divider = current["divider"]

        raw_hz = dG / dt if dt > 0 else None
        actual_hz = dM / dt if dt > 0 else None
        expected_hz = (
            dG / (divider * dt) if dt > 0 and divider > 0 else None
        )
        effective_divider = dG / dM if dM > 0 else None
        missed_rate = dL / (dM + dL) if dM + dL > 0 else None

        invalid_reason = None
        if dt <= 0:
            invalid_reason = "non_positive_dt"
        elif max_gap is not None and dt > max_gap:
            invalid_reason = "long_gap"
        elif divider != previous["divider"]:
            invalid_reason = "divider_changed"
        elif dG > 200000 * dt + 100000 or dM > 200000 * dt + 100000:
            invalid_reason = "counter_reset"

        windows.append(
            {
                "dt": dt,
                "dG": dG,
                "dM": dM,
                "dL": dL,
                "raw_hz": raw_hz,
                "actual_hz": actual_hz,
                "expected_hz": expected_hz,
                "effective_divider": effective_divider,
                "missed_rate": missed_rate,
                "valid": invalid_reason is None,
                "invalid_reason": invalid_reason,
            }
        )
    return windows


def summarize(samples: list[dict], windows: list[dict]) -> dict:
    valid_windows = [window for window in windows if window["valid"]]
    total_dt = sum((window["dt"] for window in valid_windows), 0.0)
    total_dG = sum(window["dG"] for window in valid_windows)
    total_dM = sum(window["dM"] for window in valid_windows)
    total_dL = sum(window["dL"] for window in valid_windows)

    raw_hz = total_dG / total_dt if total_dt > 0 else None
    actual_hz = total_dM / total_dt if total_dt > 0 else None
    last_divider = samples[-1]["divider"] if samples else None
    expected_hz = (
        total_dG / (last_divider * total_dt)
        if total_dt > 0 and last_divider is not None and last_divider > 0
        else None
    )
    effective_divider = total_dG / total_dM if total_dM > 0 else None
    missed_rate = (
        total_dL / (total_dM + total_dL) if total_dM + total_dL > 0 else None
    )

    actual_values = [
        window["actual_hz"]
        for window in valid_windows
        if window["actual_hz"] is not None
    ]
    min_actual_hz = min(actual_values) if actual_values else None
    frac_windows_ge_15840 = (
        sum(value >= 15840 for value in actual_values) / len(actual_values)
        if actual_values
        else None
    )

    return {
        "valid_windows": len(valid_windows),
        "total_dt": total_dt,
        "total_dG": total_dG,
        "total_dM": total_dM,
        "total_dL": total_dL,
        "raw_hz": raw_hz,
        "actual_hz": actual_hz,
        "expected_hz": expected_hz,
        "effective_divider": effective_divider,
        "missed_rate": missed_rate,
        "min_actual_hz": min_actual_hz,
        "frac_windows_ge_15840": frac_windows_ge_15840,
        "mean_raw_ge_32000": raw_hz is not None and raw_hz >= 32000,
        "mean_actual_ge_16000": actual_hz is not None and actual_hz >= 16000,
    }


# Cumulative snapshot counters that must never regress within one reset
# generation.  A regression means the generation changed under us (or a
# counter wrapped, which cannot happen in a 30-60 s measurement), so the
# window is excluded instead of wrapping the delta around.
PROFILE_COUNTER_FIELDS = (
    "generation",
    "matrix_scan_count",
    "overload_missed",
    "irq_outer_cycles",
    "dma_total",
    "dma_normal",
    "dma_error",
    "dma_other",
    "dma_cycles",
    "timer_count",
    "timer_cycles",
    "read_fail_count",
    "irq_gt_wall_count",
    "pair_mismatch_count",
    "matrix_calls",
    "matrix_executed",
    "matrix_pre_schedule",
    "matrix_other_return",
    "matrix_resync",
    "matrix_lag0",
    "matrix_lag1",
    "matrix_lag2",
    "matrix_lag3plus",
    "fast_count",
    "fast_wall_cycles",
    "fast_irq_cycles",
    "gap_count",
    "gap_cycles",
    "gap_irq_cycles",
    "period_count",
    "period_cycles",
    "period_gt_62p5_count",
    "period_gt_125_count",
    "period_gt_250_count",
    "gap_gt_62p5_count",
    "gap_gt_125_count",
    "gap_gt_250_count",
    "budget_breaks_total",
    "main_loop_count",
    "hw_fallback_count",
    "analog_dma_error_count",
    "ambiguous_wrap_count",
)

# "Since reset" maximum values; also monotonic within one generation.
PROFILE_MAX_FIELDS = (
    "dma_max_cycles",
    "timer_max_cycles",
    "fast_max_wall_cycles",
    "fast_max_net_cycles",
    "gap_max_cycles",
    "period_max_cycles",
)

PROFILE_TASK_COUNTER_FIELDS = (
    "calls",
    "budget_breaks",
    "wall_cycles",
    "irq_cycles",
    "delay_total_us",
    "delay_ge_period_count",
    "matrix_deadline_crossed_count",
    "matrix_overdue_at_start_count",
)

PROFILE_TASK_MAX_FIELDS = ("max_wall_cycles", "max_net_cycles", "delay_max_us")


def _flag_newly_set(prev_flags: int, cur_flags: int, bit: int) -> bool:
    return bool(cur_flags & bit) and not (prev_flags & bit)


def compute_profile_window(
    previous: dict,
    current: dict,
    window_id: int = 1,
    max_gap: float | None = None,
) -> dict:
    """Diff two snapshots from the same reset generation.

    Rates use device time (elapsed_cycles / clock_hz); host-time rates are
    kept separately.  Any integrity problem excludes the window with a
    reason instead of silently repairing the numbers.
    """
    reasons = []

    def exclude(reason):
        if reason not in reasons:
            reasons.append(reason)

    def delta(field):
        return current[field] - previous[field]

    prev_flags = previous["state_flags"]
    cur_flags = current["state_flags"]

    for snapshot in (previous, current):
        issue = profile_snapshot_intrinsic_issue(snapshot)
        if issue is not None:
            exclude(issue)
    if _flag_newly_set(prev_flags, cur_flags, PROFILE_STATE_CLOCK_READ_FAILED):
        exclude("clock_read_failed")
    if current["reset_id"] != previous["reset_id"]:
        exclude("reset_id_changed")
    if current["clock_hz"] != previous["clock_hz"]:
        exclude("clock_hz_changed")
    if current["divider"] != previous["divider"]:
        exclude("divider_changed")
    if current["adc_start_path"] != previous["adc_start_path"]:
        exclude("adc_path_changed")

    d_elapsed = delta("elapsed_cycles")
    if d_elapsed <= 0:
        exclude("elapsed_non_monotonic")
    if current["snapshot_id"] == previous["snapshot_id"]:
        exclude("snapshot_id_duplicate")
    elif current["snapshot_id"] < previous["snapshot_id"]:
        exclude("snapshot_id_regression")

    regression_fields = [
        field
        for field in PROFILE_COUNTER_FIELDS + PROFILE_MAX_FIELDS
        if current[field] < previous[field]
    ]
    for prev_task, cur_task in zip(previous["tasks"], current["tasks"]):
        for field in PROFILE_TASK_COUNTER_FIELDS + PROFILE_TASK_MAX_FIELDS:
            if cur_task[field] < prev_task[field]:
                regression_fields.append(
                    f"task{cur_task['task_id']}.{field}"
                )
    if regression_fields:
        exclude("counter_regression")

    if delta("matrix_resync") > 0 or _flag_newly_set(
        prev_flags, cur_flags, PROFILE_STATE_GENERATION_RESYNC
    ):
        exclude("generation_resync")
    if (
        current["adc_start_path"] == 2
        or previous["adc_start_path"] == 2
        or delta("hw_fallback_count") > 0
        or _flag_newly_set(prev_flags, cur_flags, PROFILE_STATE_HW_FALLBACK)
    ):
        exclude("hw_fallback")
    if (
        delta("dma_error") > 0
        or delta("analog_dma_error_count") > 0
        or _flag_newly_set(prev_flags, cur_flags, PROFILE_STATE_DMA_ERROR)
    ):
        exclude("dma_error")
    if delta("dma_other") > 0 or _flag_newly_set(
        prev_flags, cur_flags, PROFILE_STATE_DMA_OTHER
    ):
        exclude("dma_other")
    if (
        delta("irq_gt_wall_count") > 0
        or delta("pair_mismatch_count") > 0
        or delta("read_fail_count") > 0
        or delta("ambiguous_wrap_count") > 0
        or _flag_newly_set(prev_flags, cur_flags, PROFILE_STATE_IRQ_GT_WALL)
    ):
        exclude("clock_anomaly")
    if _flag_newly_set(
        prev_flags, cur_flags, PROFILE_STATE_FAST_TIMING_ANOMALY
    ):
        exclude("fast_timing_anomaly")
    if _flag_newly_set(
        prev_flags, cur_flags, PROFILE_STATE_UNCLASSIFIED_NEGATIVE
    ):
        exclude("unclassified_negative")

    host_dt = None
    if (
        previous.get("host_timestamp_mid") is not None
        and current.get("host_timestamp_mid") is not None
    ):
        host_dt = current["host_timestamp_mid"] - previous["host_timestamp_mid"]
        if host_dt <= 0:
            exclude("non_positive_host_dt")
        elif max_gap is not None and host_dt > max_gap:
            exclude("long_gap")

    clock_hz = current["clock_hz"]
    device_dt = d_elapsed / clock_hz if d_elapsed > 0 and clock_hz > 0 else None
    dG = delta("generation")
    dM = delta("matrix_scan_count")
    dL = delta("overload_missed")
    divider = current["divider"]

    task_rows = []
    task_net_window = 0
    for prev_task, cur_task in zip(previous["tasks"], current["tasks"]):
        wall_window = cur_task["wall_cycles"] - prev_task["wall_cycles"]
        irq_window = cur_task["irq_cycles"] - prev_task["irq_cycles"]
        net_window = wall_window - irq_window
        task_net_window += net_window
        if net_window < 0:
            exclude("task_net_negative")
        task_rows.append(
            {
                "window_id": window_id,
                "task_id": cur_task["task_id"],
                "task_name": cur_task["task_name"],
                "calls": cur_task["calls"] - prev_task["calls"],
                "calls_since_reset": cur_task["calls"],
                "wall_cycles_window": wall_window,
                "wall_cycles_since_reset": cur_task["wall_cycles"],
                "net_cycles_window": net_window,
                "net_cycles_since_reset": cur_task["net_cycles"],
                # Maximum values are "since reset" and are not subtracted.
                "max_wall_cycles_since_reset": cur_task["max_wall_cycles"],
                "max_net_cycles_since_reset": cur_task["max_net_cycles"],
                "delay_total_us_window": (
                    cur_task["delay_total_us"] - prev_task["delay_total_us"]
                ),
                "delay_max_us_since_reset": cur_task["delay_max_us"],
                "delay_ge_period_count": (
                    cur_task["delay_ge_period_count"]
                    - prev_task["delay_ge_period_count"]
                ),
                "matrix_deadline_crossed_count": (
                    cur_task["matrix_deadline_crossed_count"]
                    - prev_task["matrix_deadline_crossed_count"]
                ),
                "matrix_overdue_at_start_count": (
                    cur_task["matrix_overdue_at_start_count"]
                    - prev_task["matrix_overdue_at_start_count"]
                ),
                "budget_break_count": (
                    cur_task["budget_breaks"] - prev_task["budget_breaks"]
                ),
            }
        )

    d_irq = delta("irq_outer_cycles")
    unclassified_cycles = d_elapsed - d_irq - task_net_window
    if d_elapsed > 0 and unclassified_cycles < 0:
        exclude("unclassified_negative")
    fast_wall = delta("fast_wall_cycles")
    fast_irq = delta("fast_irq_cycles")
    fast_net = fast_wall - fast_irq
    if fast_net < 0:
        exclude("fast_net_negative")
    gap_cycles = delta("gap_cycles")
    gap_irq = delta("gap_irq_cycles")
    if gap_cycles - gap_irq < 0:
        exclude("gap_net_negative")

    def pct(part):
        return 100.0 * part / d_elapsed if d_elapsed > 0 else None

    invalid_reason = ";".join(reasons) if reasons else None
    return {
        "window_id": window_id,
        "dt": device_dt,
        "device_dt": device_dt,
        "host_dt": host_dt,
        "dG": dG,
        "dM": dM,
        "dL": dL,
        "divider": divider,
        "raw_hz": dG / device_dt if device_dt else None,
        "actual_hz": dM / device_dt if device_dt else None,
        "expected_hz": (
            dG / (divider * device_dt) if device_dt and divider > 0 else None
        ),
        "raw_hz_host": dG / host_dt if host_dt and host_dt > 0 else None,
        "actual_hz_host": dM / host_dt if host_dt and host_dt > 0 else None,
        "effective_divider": dG / dM if dM > 0 else None,
        "missed_rate": dL / (dM + dL) if dM + dL > 0 else None,
        "valid": invalid_reason is None,
        "invalid_reason": invalid_reason,
        "exclude_reason": invalid_reason,
        "reasons": reasons,
        "regression_fields": regression_fields,
        "reset_id": current["reset_id"],
        "snapshot_id": current["snapshot_id"],
        "elapsed_cycles": current["elapsed_cycles"],
        "clock_hz": clock_hz,
        "d_elapsed_cycles": d_elapsed,
        "d_irq_outer_cycles": d_irq,
        "irq_pct": pct(d_irq),
        "dma_irq_count": delta("dma_total"),
        "dma_normal_count": delta("dma_normal"),
        "dma_error_count": delta("dma_error"),
        "dma_other_count": delta("dma_other"),
        "dma_cycles": delta("dma_cycles"),
        "dma_pct": pct(delta("dma_cycles")),
        "timer_count": delta("timer_count"),
        "timer_cycles": delta("timer_cycles"),
        "fast_count": delta("fast_count"),
        "fast_wall_cycles": fast_wall,
        "fast_irq_cycles": fast_irq,
        "fast_net_cycles": fast_net,
        "fast_net_pct": pct(fast_net),
        "gap_count": delta("gap_count"),
        "gap_cycles": gap_cycles,
        "gap_irq_cycles": gap_irq,
        "gap_net_cycles": gap_cycles - gap_irq,
        "period_count": delta("period_count"),
        "period_cycles": delta("period_cycles"),
        "period_gt_62p5_count": delta("period_gt_62p5_count"),
        "period_gt_125_count": delta("period_gt_125_count"),
        "period_gt_250_count": delta("period_gt_250_count"),
        "gap_gt_62p5_count": delta("gap_gt_62p5_count"),
        "gap_gt_125_count": delta("gap_gt_125_count"),
        "gap_gt_250_count": delta("gap_gt_250_count"),
        "budget_breaks": delta("budget_breaks_total"),
        "task_net_cycles": task_net_window,
        "unclassified_cycles": unclassified_cycles,
        "unclassified_pct": pct(unclassified_cycles),
        "tasks": task_rows,
    }


def compute_profile_windows(
    snapshots: list[dict], max_gap: float | None = None
) -> list[dict]:
    return [
        compute_profile_window(previous, current, index + 1, max_gap)
        for index, (previous, current) in enumerate(
            zip(snapshots, snapshots[1:])
        )
    ]


def summarize_profile(windows: list[dict]) -> dict:
    """Recompute the summary from valid-window totals (device time)."""
    valid = [window for window in windows if window["valid"]]
    total_device_dt = sum(
        (window["device_dt"] or 0.0 for window in valid), 0.0
    )
    total_host_dt = sum((window["host_dt"] or 0.0 for window in valid), 0.0)
    total_dG = sum(window["dG"] for window in valid)
    total_dM = sum(window["dM"] for window in valid)
    total_dL = sum(window["dL"] for window in valid)
    total_elapsed = sum(window["d_elapsed_cycles"] for window in valid)
    total_dma_cycles = sum(window["dma_cycles"] for window in valid)
    total_unclassified = sum(window["unclassified_cycles"] for window in valid)

    raw_hz = total_dG / total_device_dt if total_device_dt > 0 else None
    actual_hz = total_dM / total_device_dt if total_device_dt > 0 else None
    if total_device_dt > 0 and valid and all(
        window["divider"] > 0 for window in valid
    ):
        # Equals raw_hz / divider when the divider is constant.
        expected_hz = (
            sum(window["dG"] / window["divider"] for window in valid)
            / total_device_dt
        )
    else:
        expected_hz = None
    actual_values = [
        window["actual_hz"] for window in valid if window["actual_hz"] is not None
    ]
    return {
        "valid_windows": len(valid),
        "invalid_windows": len(windows) - len(valid),
        "total_dt": total_device_dt,
        "total_device_dt": total_device_dt,
        "total_host_dt": total_host_dt,
        "total_dG": total_dG,
        "total_dM": total_dM,
        "total_dL": total_dL,
        "total_elapsed_cycles": total_elapsed,
        "raw_hz": raw_hz,
        "actual_hz": actual_hz,
        "expected_hz": expected_hz,
        "raw_hz_host": total_dG / total_host_dt if total_host_dt > 0 else None,
        "actual_hz_host": (
            total_dM / total_host_dt if total_host_dt > 0 else None
        ),
        "effective_divider": total_dG / total_dM if total_dM > 0 else None,
        "missed_rate": (
            total_dL / (total_dM + total_dL) if total_dM + total_dL > 0 else None
        ),
        "dma_pct": (
            100.0 * total_dma_cycles / total_elapsed if total_elapsed > 0 else None
        ),
        "dma_cycles": total_dma_cycles,
        "dma_irq_count": sum(window["dma_irq_count"] for window in valid),
        "fast_count": sum(window["fast_count"] for window in valid),
        "fast_net_cycles": sum(window["fast_net_cycles"] for window in valid),
        "gap_cycles": sum(window["gap_cycles"] for window in valid),
        "gap_irq_cycles": sum(window["gap_irq_cycles"] for window in valid),
        "period_gt_62p5_count": sum(
            window["period_gt_62p5_count"] for window in valid
        ),
        "budget_breaks": sum(window["budget_breaks"] for window in valid),
        "unclassified_cycles": total_unclassified,
        "unclassified_pct": (
            100.0 * total_unclassified / total_elapsed
            if total_elapsed > 0
            else None
        ),
        "min_actual_hz": min(actual_values) if actual_values else None,
        "frac_windows_ge_15840": (
            sum(value >= 15840 for value in actual_values) / len(actual_values)
            if actual_values
            else None
        ),
        "mean_raw_ge_32000": raw_hz is not None and raw_hz >= 32000,
        "mean_actual_ge_16000": actual_hz is not None and actual_hz >= 16000,
    }


def compute_lite_window(
    previous: dict,
    current: dict,
    window_id: int = 1,
    max_gap: float | None = None,
) -> dict:
    """Diff two Lite snapshots from the same reset generation.

    All snapshot counters are u32 and diffed modulo 2**32 (the cycle
    counter wraps in ~20 s at 216 MHz, sample cycle sums soon after).
    Host-time raw/actual rates fill the legacy columns; device-time
    rates (delta * clock_hz / elapsed) are reported separately.  Any
    integrity problem excludes the window with a reason instead of
    silently repairing the numbers; a withheld DMA estimate (missing
    step samples) does not exclude the window, it is noted in
    lite_note with the mean/pct left blank (N/A, never zero).
    """
    reasons = []
    notes = []

    def exclude(reason):
        if reason not in reasons:
            reasons.append(reason)

    def delta(field):
        return uint32_delta(current[field], previous[field])

    prev_flags = previous["state_flags"]
    cur_flags = current["state_flags"]

    for snapshot in (previous, current):
        issue = lite_snapshot_intrinsic_issue(snapshot)
        if issue is not None:
            exclude(issue)
    if _flag_newly_set(prev_flags, cur_flags, LITE_STATE_DMA_ERROR):
        exclude("dma_error")
    if _flag_newly_set(prev_flags, cur_flags, LITE_STATE_HW_FALLBACK):
        exclude("hw_fallback")
    if _flag_newly_set(prev_flags, cur_flags, LITE_STATE_DMA_ANOMALY):
        exclude("dma_anomaly")
    if current["reset_id"] != previous["reset_id"]:
        exclude("reset_id_changed")
    if current["clock_hz"] != previous["clock_hz"]:
        exclude("clock_hz_changed")
    if current["divider"] != previous["divider"]:
        exclude("divider_changed")
    if (
        previous.get("build_mode") is not None
        and current.get("build_mode") is not None
        and current["build_mode"] != previous["build_mode"]
    ):
        exclude("build_mode_changed")
    if delta("hw_fallback_count") > 0:
        exclude("hw_fallback")
    if delta("analog_dma_error_count") > 0:
        exclude("analog_dma_error")
    if delta("dma_anomaly_count") > 0:
        exclude("dma_anomaly")

    d_elapsed = uint32_delta(current["cycle"], previous["cycle"])
    if d_elapsed == 0:
        exclude("elapsed_zero")
    elif d_elapsed >= 2**31:
        # Half the u32 range or more cannot be told apart from a
        # backwards/reset cycle counter.
        exclude("elapsed_ambiguous")
    if current["snapshot_id"] == previous["snapshot_id"]:
        exclude("snapshot_id_duplicate")
    elif uint32_delta(current["snapshot_id"], previous["snapshot_id"]) >= 2**31:
        exclude("snapshot_id_regression")

    # "Since reset" maxima never wrap; a decrease means the counters
    # were reset without reset_id changing (or the data is corrupt).
    max_fields = (
        "dma_sample_max_since_reset",
        "fast_duration_max_since_reset",
        "fast_period_max_since_reset",
    )
    regression_fields = [
        field for field in max_fields if current[field] < previous[field]
    ]
    for prev_task, cur_task in zip(previous["tasks"], current["tasks"]):
        if cur_task["sample_max_since_reset"] < prev_task[
            "sample_max_since_reset"
        ]:
            regression_fields.append(
                f"task{cur_task['task_id']}.sample_max_since_reset"
            )
    if regression_fields:
        exclude("counter_regression")

    host_dt = None
    if (
        previous.get("host_timestamp_mid") is not None
        and current.get("host_timestamp_mid") is not None
    ):
        host_dt = current["host_timestamp_mid"] - previous["host_timestamp_mid"]
        gap_limit = LITE_MAX_HOST_GAP_S
        if max_gap is not None:
            gap_limit = min(gap_limit, max_gap)
        if host_dt <= 0:
            exclude("non_positive_host_dt")
        elif host_dt > gap_limit:
            exclude("long_gap")

    clock_hz = current["clock_hz"]
    device_dt = (
        d_elapsed / clock_hz
        if 0 < d_elapsed < 2**31 and clock_hz > 0
        else None
    )
    dG = delta("generation")
    dM = delta("matrix_scan_count")
    dL = delta("overload_missed")
    divider = current["divider"]

    # --- DMA sampled estimate -------------------------------------------
    dma_sample_count = delta("dma_sample_count")
    dma_sample_cycles_sum = delta("dma_sample_cycles_sum")
    step_counts = [
        uint32_delta(cur, prev)
        for cur, prev in zip(
            current["dma_step_sample_counts"],
            previous["dma_step_sample_counts"],
        )
    ]
    step_sums = [
        uint32_delta(cur, prev)
        for cur, prev in zip(
            current["dma_step_sample_cycles_sums"],
            previous["dma_step_sample_cycles_sums"],
        )
    ]
    dma_completions_est = LITE_DMA_COMPLETIONS_PER_GENERATION * dG
    dma_mean = None
    if dma_sample_count == 0:
        notes.append("dma_no_samples")
    elif 0 in step_counts:
        missing = [str(step) for step, count in enumerate(step_counts)
                   if count == 0]
        notes.append("dma_step_missing:" + ",".join(missing))
    elif max(step_counts) / min(step_counts) > LITE_STEP_SKEW_RATIO:
        # Skewed step sampling: equal-weight average of per-step means
        # so an over-sampled step cannot dominate the estimate.
        dma_mean = sum(
            step_sum / step_count
            for step_sum, step_count in zip(step_sums, step_counts)
        ) / len(step_counts)
        notes.append("dma_step_weighted")
    else:
        dma_mean = dma_sample_cycles_sum / dma_sample_count
    dma_est_cycles = (
        dma_mean * dma_completions_est if dma_mean is not None else None
    )
    dma_body_pct_est = (
        100.0 * dma_est_cycles / d_elapsed
        if dma_est_cycles is not None and d_elapsed > 0
        else None
    )

    # --- Fast (foreground) samples --------------------------------------
    fast_sample_count = delta("fast_sample_count")
    fast_duration_cycles_sum = delta("fast_duration_cycles_sum")
    fast_pair_count = delta("fast_pair_count")
    fast_period_gt_62p5_count = delta("fast_period_gt_62p5_count")
    if fast_sample_count == 0:
        notes.append("fast_no_samples")
    fast_wall_us_sample_mean = (
        fast_duration_cycles_sum / fast_sample_count * 1_000_000.0 / clock_hz
        if fast_sample_count > 0 and clock_hz > 0
        else None
    )
    period_gt_62p5_sample_frac = (
        fast_period_gt_62p5_count / fast_pair_count
        if fast_pair_count > 0
        else None
    )

    task_rows = []
    for prev_task, cur_task in zip(previous["tasks"], current["tasks"]):
        sample_count_window = uint32_delta(
            cur_task["sample_count"], prev_task["sample_count"]
        )
        wall_window = uint32_delta(
            cur_task["sample_cycles_sum"], prev_task["sample_cycles_sum"]
        )
        measured = cur_task["measured"]
        task_rows.append(
            {
                "window_id": window_id,
                "task_id": cur_task["task_id"],
                "task_name": cur_task["task_name"],
                "calls": uint32_delta(cur_task["calls"], prev_task["calls"]),
                "calls_since_reset": cur_task["calls"],
                "wall_cycles_window": wall_window,
                "wall_cycles_since_reset": cur_task["sample_cycles_sum"],
                # Lite has no net/delay/deadline accounting: blank.
                "net_cycles_window": None,
                "net_cycles_since_reset": None,
                "max_wall_cycles_since_reset": cur_task[
                    "sample_max_since_reset"
                ],
                "max_net_cycles_since_reset": None,
                "delay_total_us_window": None,
                "delay_max_us_since_reset": None,
                "delay_ge_period_count": None,
                "matrix_deadline_crossed_count": None,
                "matrix_overdue_at_start_count": None,
                "budget_break_count": uint32_delta(
                    cur_task["budget_breaks"], prev_task["budget_breaks"]
                ),
                "sample_count_window": sample_count_window,
                "mean_wall_cycles_sample": (
                    wall_window / sample_count_window
                    if measured and sample_count_window > 0
                    else None
                ),
                "measured": measured,
            }
        )

    invalid_reason = ";".join(reasons) if reasons else None
    build_mode = current.get("build_mode")
    return {
        "window_id": window_id,
        "dt": host_dt,
        "device_dt": device_dt,
        "host_dt": host_dt,
        "dG": dG,
        "dM": dM,
        "dL": dL,
        "divider": divider,
        # Legacy columns carry host-time rates in lite mode.
        "raw_hz": dG / host_dt if host_dt and host_dt > 0 else None,
        "actual_hz": dM / host_dt if host_dt and host_dt > 0 else None,
        "expected_hz": (
            dG / (divider * host_dt)
            if host_dt and host_dt > 0 and divider > 0
            else None
        ),
        "raw_hz_host": dG / host_dt if host_dt and host_dt > 0 else None,
        "actual_hz_host": dM / host_dt if host_dt and host_dt > 0 else None,
        "raw_hz_device": (
            dG * clock_hz / d_elapsed
            if device_dt is not None and d_elapsed > 0
            else None
        ),
        "actual_hz_device": (
            dM * clock_hz / d_elapsed
            if device_dt is not None and d_elapsed > 0
            else None
        ),
        "effective_divider": dG / dM if dM > 0 else None,
        "missed_rate": dL / (dM + dL) if dM + dL > 0 else None,
        "valid": invalid_reason is None,
        "invalid_reason": invalid_reason,
        "exclude_reason": invalid_reason,
        "reasons": reasons,
        "regression_fields": regression_fields,
        "reset_id": current["reset_id"],
        "snapshot_id": current["snapshot_id"],
        "elapsed_cycles": current["cycle"],
        "clock_hz": clock_hz,
        "d_elapsed_cycles": d_elapsed,
        "lite_build_mode": (
            lite_build_mode_label(build_mode) if build_mode is not None else None
        ),
        "build_mode": build_mode,
        "dma_sample_count": dma_sample_count,
        "dma_sample_cycles_sum": dma_sample_cycles_sum,
        "dma_mean_sample_cycles": dma_mean,
        "dma_sample_max_since_reset": current["dma_sample_max_since_reset"],
        "dma_completions_est": dma_completions_est,
        "dma_body_pct_est": dma_body_pct_est,
        "dma_est_cycles": dma_est_cycles,
        "dma_step_sample_counts": step_counts,
        "dma_step_sample_cycles_sums": step_sums,
        "fast_sample_count": fast_sample_count,
        "fast_duration_cycles_sum": fast_duration_cycles_sum,
        "fast_pair_count": fast_pair_count,
        "fast_period_gt_62p5_count": fast_period_gt_62p5_count,
        "fast_wall_us_sample_mean": fast_wall_us_sample_mean,
        "period_gt_62p5_sample_frac": period_gt_62p5_sample_frac,
        "lite_note": ";".join(notes) if notes else None,
        "tasks": task_rows,
    }


def compute_lite_windows(
    snapshots: list[dict], max_gap: float | None = None
) -> list[dict]:
    return [
        compute_lite_window(previous, current, index + 1, max_gap)
        for index, (previous, current) in enumerate(
            zip(snapshots, snapshots[1:])
        )
    ]


def summarize_lite(windows: list[dict]) -> dict:
    """Recompute the summary from valid-window totals.

    Rates are total counts over total valid time (never a mean of
    per-window rates); the DMA body percentage is total estimated
    cycles over the total elapsed cycles of the windows that produced
    an estimate (never a mean of per-window percentages).
    """
    valid = [window for window in windows if window["valid"]]
    total_host_dt = sum((window["host_dt"] or 0.0 for window in valid), 0.0)
    total_device_dt = sum(
        (window["device_dt"] or 0.0 for window in valid), 0.0
    )
    total_dG = sum(window["dG"] for window in valid)
    total_dM = sum(window["dM"] for window in valid)
    total_dL = sum(window["dL"] for window in valid)
    total_elapsed = sum(window["d_elapsed_cycles"] for window in valid)

    estimated = [
        window for window in valid if window["dma_est_cycles"] is not None
    ]
    total_dma_est_cycles = sum(
        window["dma_est_cycles"] for window in estimated
    )
    total_dma_est_elapsed = sum(
        window["d_elapsed_cycles"] for window in estimated
    )
    total_fast_samples = sum(window["fast_sample_count"] for window in valid)
    total_fast_duration_s = sum(
        window["fast_duration_cycles_sum"] / window["clock_hz"]
        for window in valid
        if window["clock_hz"] > 0
    )
    total_fast_pairs = sum(window["fast_pair_count"] for window in valid)
    total_period_gt = sum(
        window["fast_period_gt_62p5_count"] for window in valid
    )

    if total_host_dt > 0 and valid and all(
        window["divider"] > 0 for window in valid
    ):
        expected_hz = (
            sum(window["dG"] / window["divider"] for window in valid)
            / total_host_dt
        )
    else:
        expected_hz = None
    actual_device_values = [
        window["actual_hz_device"]
        for window in valid
        if window["actual_hz_device"] is not None
    ]
    build_modes = {window["lite_build_mode"] for window in valid}
    return {
        "valid_windows": len(valid),
        "invalid_windows": len(windows) - len(valid),
        "lite_build_mode": (
            build_modes.pop() if len(build_modes) == 1 else None
        ),
        "total_dt": total_host_dt,
        "total_host_dt": total_host_dt,
        "total_device_dt": total_device_dt,
        "total_dG": total_dG,
        "total_dM": total_dM,
        "total_dL": total_dL,
        "total_elapsed_cycles": total_elapsed,
        "raw_hz": total_dG / total_host_dt if total_host_dt > 0 else None,
        "actual_hz": total_dM / total_host_dt if total_host_dt > 0 else None,
        "expected_hz": expected_hz,
        "raw_hz_host": total_dG / total_host_dt if total_host_dt > 0 else None,
        "actual_hz_host": (
            total_dM / total_host_dt if total_host_dt > 0 else None
        ),
        "raw_hz_device": (
            total_dG / total_device_dt if total_device_dt > 0 else None
        ),
        "actual_hz_device": (
            total_dM / total_device_dt if total_device_dt > 0 else None
        ),
        "effective_divider": total_dG / total_dM if total_dM > 0 else None,
        "missed_rate": (
            total_dL / (total_dM + total_dL) if total_dM + total_dL > 0 else None
        ),
        "dma_estimate_windows": len(estimated),
        "dma_sample_count": sum(
            window["dma_sample_count"] for window in valid
        ),
        "dma_completions_est": sum(
            window["dma_completions_est"] for window in valid
        ),
        "dma_est_cycles": total_dma_est_cycles if estimated else None,
        "dma_body_pct_est": (
            100.0 * total_dma_est_cycles / total_dma_est_elapsed
            if estimated and total_dma_est_elapsed > 0
            else None
        ),
        "fast_sample_count": total_fast_samples,
        "fast_wall_us_sample_mean": (
            total_fast_duration_s / total_fast_samples * 1_000_000.0
            if total_fast_samples > 0
            else None
        ),
        "period_gt_62p5_sample_frac": (
            total_period_gt / total_fast_pairs if total_fast_pairs > 0 else None
        ),
        "min_actual_hz_device": (
            min(actual_device_values) if actual_device_values else None
        ),
        "frac_windows_ge_15840": (
            sum(value >= 15840 for value in actual_device_values)
            / len(actual_device_values)
            if actual_device_values
            else None
        ),
        "mean_raw_ge_32000": (
            total_device_dt > 0 and total_dG / total_device_dt >= 32000
        ),
        "mean_actual_ge_16000": (
            total_device_dt > 0 and total_dM / total_device_dt >= 16000
        ),
    }


# Cumulative mux DMA counters that must never regress within one reset
# generation.  A regression means the generation changed under us (or a
# counter wrapped, which cannot happen in a 30-60 s measurement), so
# the window is excluded instead of wrapping the delta around.
# Remaining-count and configuration fields are not cumulative and are
# deliberately absent.
MUX_COUNTER_FIELDS = (
    "half_count",
    "full_count",
    "irq_entries",
    "published_generations",
    "rejected_frames",
    "error_count",
    "fallback_count",
    "max_isr_cycles",
    "full_scan_generation",
    "matrix_scan_count",
    "missed_generation_count",
    "gpio_dma_error_count",
    "recovery_count",
)


def compute_mux_window(
    previous: dict,
    current: dict,
    window_id: int = 1,
    max_gap: float | None = None,
) -> dict:
    """Diff two mux DMA snapshots from the same reset generation.

    Rates are direct counter deltas over host time (the commit
    midpoint interval); the device cycle counter is only a cross-check
    that the window spans the time the host thinks it does.  In
    particular the command-171 8x delta-G DMA estimate is never used
    here.  Any integrity problem excludes the window with a reason
    instead of silently repairing the numbers.
    """
    reasons = []

    def exclude(reason):
        if reason not in reasons:
            reasons.append(reason)

    prev_flags = previous["state_flags"]
    cur_flags = current["state_flags"]

    for snapshot in (previous, current):
        issue = mux_snapshot_intrinsic_issue(snapshot)
        if issue is not None:
            exclude(issue)
    for bit, reason in (
        (MUX_STATE_DMA_ERROR, "dma_error"),
        (MUX_STATE_HW_FALLBACK, "hw_fallback"),
        (MUX_STATE_FAULT_LATCHED, "fault_latched"),
        (MUX_STATE_CLOCK_REJECTED, "clock_rejected"),
    ):
        if _flag_newly_set(prev_flags, cur_flags, bit):
            exclude(reason)
    if current["reset_id"] != previous["reset_id"]:
        exclude("reset_id_changed")
    if current["mode"] != previous["mode"]:
        exclude("mode_changed")
    if current["clock_hz"] != previous["clock_hz"]:
        exclude("clock_hz_changed")
    if current["snapshot_id"] == previous["snapshot_id"]:
        exclude("snapshot_id_duplicate")
    elif current["snapshot_id"] < previous["snapshot_id"]:
        exclude("snapshot_id_regression")

    regression_fields = [
        field
        for field in MUX_COUNTER_FIELDS
        if current[field] < previous[field]
    ]
    if regression_fields:
        exclude("counter_regression")
    for field, reason in (
        ("error_count", "error_count_increased"),
        ("fallback_count", "fallback_count_increased"),
        ("rejected_frames", "rejected_frames_increased"),
        ("gpio_dma_error_count", "gpio_dma_error_count_increased"),
    ):
        if current[field] > previous[field]:
            exclude(reason)

    host_dt = None
    if (
        previous.get("host_timestamp_mid") is not None
        and current.get("host_timestamp_mid") is not None
    ):
        host_dt = current["host_timestamp_mid"] - previous["host_timestamp_mid"]
        if host_dt <= 0:
            exclude("non_positive_host_dt")
        elif max_gap is not None and host_dt > max_gap:
            exclude("long_gap")

    clock_hz = current["clock_hz"]
    d_device_cycles = uint32_delta(
        current["device_cycle_count"], previous["device_cycle_count"]
    )
    device_dt = None
    if d_device_cycles == 0:
        exclude("device_cycle_zero")
    elif d_device_cycles > 2**31:
        # More than half the u32 range cannot be told apart from a
        # backwards/reset cycle counter or multiple wraps.
        exclude("device_cycle_ambiguous")
    elif clock_hz > 0:
        device_dt = d_device_cycles / clock_hz
        if host_dt is not None and host_dt > 0:
            tolerance = max(
                MUX_CYCLE_HOST_TOLERANCE * host_dt,
                MUX_CYCLE_HOST_TOLERANCE_S,
            )
            if abs(device_dt - host_dt) > tolerance:
                exclude("device_cycle_host_mismatch")

    def delta(field):
        return current[field] - previous[field]

    def rate(value):
        return value / host_dt if host_dt is not None and host_dt > 0 else None

    # C0 publishes via the per-step ADC path. Use the real generation
    # counter, and count IRQ entries independently on both routes.
    audit = current["mode"] == 0
    expected_path = 1 if audit else 3
    if any(s["adc_start_path"] != expected_path or s["fallback_count"]
           for s in (previous, current)):
        exclude("route_inactive")
    delta_published = delta(
        "full_scan_generation" if audit else "published_generations"
    )
    delta_half = delta("half_count")
    delta_full = delta("full_count")
    delta_irq = delta("irq_entries")
    if delta_published <= 0 or delta_irq <= 0:
        exclude("scan_stalled")

    invalid_reason = ";".join(reasons) if reasons else None
    return {
        "window_id": window_id,
        "dt": host_dt,
        "host_dt": host_dt,
        "device_dt": device_dt,
        "d_device_cycles": d_device_cycles,
        "mode": current["mode"],
        "mux_mode": mux_mode_label(current["mode"]),
        "reset_id": current["reset_id"],
        "snapshot_id": current["snapshot_id"],
        "clock_hz": clock_hz,
        "delta_published": delta_published,
        "delta_half": delta_half,
        "delta_full": delta_full,
        "delta_irq": delta_irq,
        "published_hz": rate(delta_published),
        "half_hz": rate(delta_half),
        "full_hz": rate(delta_full),
        "irq_hz": rate(delta_irq),
        "valid": invalid_reason is None,
        "invalid_reason": invalid_reason,
        "exclude_reason": invalid_reason,
        "reasons": reasons,
        "regression_fields": regression_fields,
        "tasks": [],
    }


def compute_mux_windows(
    snapshots: list[dict], max_gap: float | None = None
) -> list[dict]:
    return [
        compute_mux_window(previous, current, index + 1, max_gap)
        for index, (previous, current) in enumerate(
            zip(snapshots, snapshots[1:])
        )
    ]


def summarize_mux(windows: list[dict]) -> dict:
    """Recompute the summary from valid-window totals.

    Rates are total counter deltas over total valid host time, never a
    mean of per-window rates.
    """
    valid = [window for window in windows if window["valid"]]
    total_host_dt = sum((window["host_dt"] or 0.0 for window in valid), 0.0)
    total_device_dt = sum(
        (window["device_dt"] or 0.0 for window in valid), 0.0
    )
    totals = {
        field: sum(window[field] for window in valid)
        for field in (
            "delta_published",
            "delta_half",
            "delta_full",
            "delta_irq",
        )
    }
    modes = {window["mux_mode"] for window in valid}
    return {
        "valid_windows": len(valid),
        "invalid_windows": len(windows) - len(valid),
        "mux_mode": modes.pop() if len(modes) == 1 else None,
        "total_dt": total_host_dt,
        "total_host_dt": total_host_dt,
        "total_device_dt": total_device_dt,
        **totals,
        "published_hz": (
            totals["delta_published"] / total_host_dt
            if total_host_dt > 0
            else None
        ),
        "half_hz": (
            totals["delta_half"] / total_host_dt if total_host_dt > 0 else None
        ),
        "full_hz": (
            totals["delta_full"] / total_host_dt if total_host_dt > 0 else None
        ),
        "irq_hz": (
            totals["delta_irq"] / total_host_dt if total_host_dt > 0 else None
        ),
    }


def collect_matrix_samples(device, duration: float, interval: float) -> list[dict]:
    samples = []
    first_timestamp = None
    while True:
        send_time = time.monotonic()
        response = send_command_and_read_response(
            device, COMMAND_GET_MATRIX_SCAN_DIAGNOSTICS
        )
        receive_time = time.monotonic()
        diag = parse_matrix_diagnostics(response)
        sample = make_sample(diag, send_time, receive_time)
        samples.append(sample)

        if first_timestamp is None:
            first_timestamp = sample["timestamp_mid"]
        if sample["timestamp_mid"] >= first_timestamp + duration:
            break

        delay = interval - (time.monotonic() - send_time)
        if delay > 0:
            time.sleep(delay)
    return samples


def make_profile_sample(snapshot: dict | None, window: dict | None = None,
                        error_reason: str | None = None,
                        timestamp_mid: float | None = None,
                        round_trip_s: float = 0.0) -> dict:
    if snapshot is None:
        # A failed fetch: values stay unknown (blank in CSV), never zero.
        return {
            "timestamp_mid": timestamp_mid,
            "round_trip_s": round_trip_s,
            "generation": None,
            "matrix_scan_count": None,
            "overload_missed": None,
            "divider": None,
            "profile": None,
            "profile_window": window,
            "profile_error_reason": error_reason,
        }
    return {
        "timestamp_mid": snapshot.get("host_timestamp_mid"),
        "round_trip_s": snapshot.get("fetch_round_trip_s", 0.0),
        "generation": snapshot["generation"],
        "matrix_scan_count": snapshot["matrix_scan_count"],
        "overload_missed": snapshot["overload_missed"],
        "divider": snapshot["divider"],
        "profile": snapshot,
        "profile_window": window,
        "profile_error_reason": None,
    }


def fetch_profile_baseline(device, expected_reset_id: int | None = None,
                           attempts: int = 3) -> dict:
    """First usable snapshot; pre-baseline waiting is not measured."""
    last_error = None
    for attempt in range(attempts):
        try:
            snapshot = fetch_profile_snapshot(device)
        except ProfileUnsupportedError:
            raise
        except ProfileError as exc:
            last_error = exc
        else:
            if (
                expected_reset_id is not None
                and snapshot["reset_id"] != expected_reset_id
            ):
                last_error = ProfileError(
                    "reset_id_mismatch",
                    f"Baseline reset_id {snapshot['reset_id']} does not "
                    f"match reset response {expected_reset_id}",
                )
            else:
                issue = profile_snapshot_intrinsic_issue(snapshot)
                if issue is None:
                    return snapshot
                last_error = ProfileError(
                    issue, f"Baseline snapshot is not usable: {issue}"
                )
        if attempt + 1 < attempts:
            time.sleep(0.05)
    raise ProfileError(
        last_error.reason if last_error else "baseline_failed",
        f"Could not obtain a valid baseline snapshot: {last_error}",
    )


def collect_profile_samples(device, duration: float, interval: float,
                            reset: bool = False,
                            max_gap: float | None = None,
                            on_window=None):
    """Query (and optionally bulk-reset), baseline, then poll snapshots.

    Returns (samples, windows).  A failed snapshot fetch excludes that
    window with its reason and the next good snapshot becomes a fresh
    baseline, so an excluded period is never folded into a later window.
    """
    control = profile_control(device, PROFILE_OP_QUERY)
    required_features = (
        PROFILE_FEATURE_SUPPORTED
        | PROFILE_FEATURE_SNAPSHOT
        | PROFILE_FEATURE_TASKS
        | (PROFILE_FEATURE_RESET if reset else 0)
    )
    if control["features"] & required_features != required_features:
        raise ProfileError(
            "unsupported_profile_features",
            f"Firmware scan profile features 0x{control['features']:08X} "
            f"lack required bits 0x{required_features:08X}",
        )
    print(
        "Scan profile: "
        f"features=0x{control['features']:08X} "
        f"clock_hz={control['clock_hz']} "
        f"state_flags=0x{control['state_flags']:08X} "
        f"snapshot_bytes={control['snapshot_bytes']} "
        f"tasks={control['task_count']}"
    )
    expected_reset_id = None
    if reset:
        reset_control = profile_control(device, PROFILE_OP_RESET)
        expected_reset_id = reset_control["reset_id"]
        print(
            f"Scan profile counters reset (reset_id={expected_reset_id})."
        )

    baseline = fetch_profile_baseline(device, expected_reset_id)
    samples = [make_profile_sample(baseline)]
    windows = []
    if duration <= 0:
        return samples, windows

    previous = baseline
    anchor = baseline.get("host_timestamp_mid") or time.monotonic()
    window_id = 0
    while window_id * interval < duration:
        window_id += 1
        delay = anchor + window_id * interval - time.monotonic()
        if delay > 0:
            time.sleep(delay)
        attempt_start = time.monotonic()
        try:
            current = fetch_profile_snapshot(device)
        except ProfileUnsupportedError:
            raise
        except ProfileError as exc:
            window = {
                "window_id": window_id,
                "valid": False,
                "invalid_reason": exc.reason,
                "exclude_reason": exc.reason,
                "reasons": [exc.reason],
                "tasks": [],
            }
            windows.append(window)
            samples.append(
                make_profile_sample(
                    None,
                    window=window,
                    error_reason=exc.reason,
                    timestamp_mid=attempt_start,
                    round_trip_s=time.monotonic() - attempt_start,
                )
            )
            previous = None
            if on_window is not None:
                on_window(window)
            continue
        if previous is None:
            # Fresh baseline after an excluded window; no diff is taken
            # across the gap.
            issue = profile_snapshot_intrinsic_issue(current)
            if issue is not None:
                window = {
                    "window_id": window_id,
                    "valid": False,
                    "invalid_reason": issue,
                    "exclude_reason": issue,
                    "reasons": [issue],
                    "tasks": [],
                }
                windows.append(window)
                samples.append(make_profile_sample(current, window=window))
                if on_window is not None:
                    on_window(window)
                continue
            samples.append(make_profile_sample(current))
            previous = current
            print(
                f"[profile] re-baseline snapshot_id={current['snapshot_id']} "
                f"reset_id={current['reset_id']}"
            )
            continue
        window = compute_profile_window(previous, current, window_id, max_gap)
        windows.append(window)
        samples.append(make_profile_sample(current, window=window))
        previous = current
        if on_window is not None:
            on_window(window)
    return samples, windows


def make_lite_sample(snapshot: dict | None, window: dict | None = None,
                     error_reason: str | None = None,
                     timestamp_mid: float | None = None,
                     round_trip_s: float = 0.0) -> dict:
    if snapshot is None:
        # A failed fetch: values stay unknown (blank in CSV), never zero.
        return {
            "timestamp_mid": timestamp_mid,
            "round_trip_s": round_trip_s,
            "generation": None,
            "matrix_scan_count": None,
            "overload_missed": None,
            "divider": None,
            "lite": None,
            "profile_window": window,
            "profile_error_reason": error_reason,
        }
    return {
        "timestamp_mid": snapshot.get("host_timestamp_mid"),
        "round_trip_s": snapshot.get("fetch_round_trip_s", 0.0),
        "generation": snapshot["generation"],
        "matrix_scan_count": snapshot["matrix_scan_count"],
        "overload_missed": snapshot["overload_missed"],
        "divider": snapshot["divider"],
        "lite": snapshot,
        "profile_window": window,
        "profile_error_reason": None,
    }


def fetch_lite_baseline(device, expected_reset_id: int | None = None,
                        attempts: int = 3) -> dict:
    """First usable Lite snapshot; pre-baseline waiting is not measured."""
    last_error = None
    for attempt in range(attempts):
        try:
            snapshot = fetch_lite_snapshot(device)
        except LiteUnsupportedError:
            raise
        except ProfileError as exc:
            last_error = exc
        else:
            if (
                expected_reset_id is not None
                and snapshot["reset_id"] != expected_reset_id
            ):
                last_error = ProfileError(
                    "reset_id_mismatch",
                    f"Baseline reset_id {snapshot['reset_id']} does not "
                    f"match reset response {expected_reset_id}",
                )
            else:
                issue = lite_snapshot_intrinsic_issue(snapshot)
                if issue is None:
                    return snapshot
                last_error = ProfileError(
                    issue, f"Baseline snapshot is not usable: {issue}"
                )
        if attempt + 1 < attempts:
            time.sleep(0.05)
    raise ProfileError(
        last_error.reason if last_error else "baseline_failed",
        f"Could not obtain a valid baseline snapshot: {last_error}",
    )


def collect_lite_samples(device, duration: float, interval: float,
                         reset: bool = False,
                         max_gap: float | None = None,
                         on_window=None):
    """Query (and optionally reset), baseline, then poll Lite snapshots.

    Returns (samples, windows).  A failed snapshot fetch excludes that
    window with its reason and the next good snapshot becomes a fresh
    baseline, so an excluded period is never folded into a later window.
    """
    control = lite_control(device, LITE_OP_QUERY)
    required_features = (
        LITE_FEATURE_SUPPORTED
        | LITE_FEATURE_SNAPSHOT
        | LITE_FEATURE_TASKS
        | (LITE_FEATURE_RESET if reset else 0)
    )
    if control["features"] & required_features != required_features:
        raise ProfileError(
            "unsupported_lite_features",
            f"Firmware Lite profile features 0x{control['features']:08X} "
            f"lack required bits 0x{required_features:08X}",
        )
    print(
        "Lite profile: "
        "build_mode="
        f"{lite_build_mode_description(control['build_mode'], control['features'])} "
        f"features=0x{control['features']:08X} "
        f"clock_hz={control['clock_hz']} "
        f"state_flags=0x{control['state_flags']:08X} "
        f"snapshot_bytes={control['snapshot_bytes']} "
        f"tasks={control['task_count']} "
        f"dma_stride={control['dma_stride']} "
        f"fg_stride={control['fg_stride']}"
    )
    expected_reset_id = None
    if reset:
        reset_control = lite_control(device, LITE_OP_RESET)
        expected_reset_id = reset_control["reset_id"]
        print(f"Lite profile counters reset (reset_id={expected_reset_id}).")

    baseline = fetch_lite_baseline(device, expected_reset_id)
    samples = [make_lite_sample(baseline)]
    windows = []
    if duration <= 0:
        return samples, windows

    previous = baseline
    anchor = baseline.get("host_timestamp_mid") or time.monotonic()
    window_id = 0
    while window_id * interval < duration:
        window_id += 1
        delay = anchor + window_id * interval - time.monotonic()
        if delay > 0:
            time.sleep(delay)
        attempt_start = time.monotonic()
        try:
            current = fetch_lite_snapshot(device)
        except LiteUnsupportedError:
            raise
        except ProfileError as exc:
            window = {
                "window_id": window_id,
                "valid": False,
                "invalid_reason": exc.reason,
                "exclude_reason": exc.reason,
                "reasons": [exc.reason],
                "tasks": [],
            }
            windows.append(window)
            samples.append(
                make_lite_sample(
                    None,
                    window=window,
                    error_reason=exc.reason,
                    timestamp_mid=attempt_start,
                    round_trip_s=time.monotonic() - attempt_start,
                )
            )
            previous = None
            if on_window is not None:
                on_window(window)
            continue
        if previous is None:
            # Fresh baseline after an excluded window; no diff is taken
            # across the gap.
            issue = lite_snapshot_intrinsic_issue(current)
            if issue is not None:
                window = {
                    "window_id": window_id,
                    "valid": False,
                    "invalid_reason": issue,
                    "exclude_reason": issue,
                    "reasons": [issue],
                    "tasks": [],
                }
                windows.append(window)
                samples.append(make_lite_sample(current, window=window))
                if on_window is not None:
                    on_window(window)
                continue
            samples.append(make_lite_sample(current))
            previous = current
            print(
                f"[lite] re-baseline snapshot_id={current['snapshot_id']} "
                f"reset_id={current['reset_id']}"
            )
            continue
        window = compute_lite_window(previous, current, window_id, max_gap)
        windows.append(window)
        samples.append(make_lite_sample(current, window=window))
        previous = current
        if on_window is not None:
            on_window(window)
    return samples, windows


def make_mux_sample(snapshot: dict | None, window: dict | None = None,
                    error_reason: str | None = None,
                    timestamp_mid: float | None = None,
                    round_trip_s: float = 0.0) -> dict:
    if snapshot is None:
        # A failed fetch: values stay unknown (blank in CSV), never zero.
        return {
            "timestamp_mid": timestamp_mid,
            "round_trip_s": round_trip_s,
            "generation": None,
            "matrix_scan_count": None,
            "overload_missed": None,
            "divider": None,
            "mux": None,
            "profile_window": window,
            "profile_error_reason": error_reason,
        }
    return {
        "timestamp_mid": snapshot.get("host_timestamp_mid"),
        "round_trip_s": snapshot.get("fetch_round_trip_s", 0.0),
        "generation": snapshot["full_scan_generation"],
        "matrix_scan_count": snapshot["matrix_scan_count"],
        "overload_missed": snapshot["missed_generation_count"],
        "divider": None,
        "mux": snapshot,
        "profile_window": window,
        "profile_error_reason": None,
    }


def fetch_mux_baseline(device, expected_reset_id: int | None = None,
                       expected_mode: int | None = None,
                       attempts: int = 3) -> dict:
    """First usable mux DMA snapshot; pre-baseline waiting is not measured.

    A baseline carrying read_failed (or another intrinsic issue) is
    retried, mirroring fetch_lite_baseline, instead of poisoning the
    first window.
    """
    last_error = None
    for attempt in range(attempts):
        try:
            snapshot = fetch_mux_snapshot(device)
        except MuxUnsupportedError:
            raise
        except ProfileError as exc:
            last_error = exc
        else:
            if (
                expected_reset_id is not None
                and snapshot["reset_id"] != expected_reset_id
            ):
                last_error = ProfileError(
                    "reset_id_mismatch",
                    f"Baseline reset_id {snapshot['reset_id']} does not "
                    f"match reset response {expected_reset_id}",
                )
            elif (
                expected_mode is not None
                and snapshot["mode"] != expected_mode
            ):
                last_error = ProfileError(
                    "mode_mismatch",
                    f"Baseline mode {snapshot['mode']} does not match "
                    f"query mode {expected_mode}",
                )
            else:
                issue = mux_snapshot_intrinsic_issue(snapshot)
                if issue is None:
                    return snapshot
                last_error = ProfileError(
                    issue, f"Baseline snapshot is not usable: {issue}"
                )
        if attempt + 1 < attempts:
            time.sleep(0.05)
    raise ProfileError(
        last_error.reason if last_error else "baseline_failed",
        f"Could not obtain a valid baseline snapshot: {last_error}",
    )


def collect_mux_samples(device, duration: float, interval: float,
                        reset: bool = False,
                        max_gap: float | None = None,
                        on_window=None):
    """Query (and optionally reset), baseline, then poll mux snapshots.

    Returns (samples, windows).  A failed snapshot fetch excludes that
    window with its reason and the next good snapshot becomes a fresh
    baseline, so an excluded period is never folded into a later window.
    """
    control = mux_control(device, MUX_OP_QUERY)
    if reset and not control["features"] & MUX_FEATURE_RESET:
        raise ProfileError(
            "unsupported_mux_features",
            f"Firmware mux DMA features 0x{control['features']:08X} "
            "lack the reset bit required by --reset",
        )
    print(
        "Mux DMA: "
        f"mode={mux_mode_description(control['mode'], control['features'])} "
        f"features=0x{control['features']:08X} "
        f"clock_hz={control['clock_hz']} "
        f"state_flags=0x{control['state_flags']:08X} "
        f"snapshot_bytes={control['snapshot_bytes']} "
        f"max_pages={control['max_pages']} "
        f"period_n={control['period_n']}"
    )
    expected_reset_id = None
    if reset:
        reset_control = mux_control(device, MUX_OP_RESET)
        if reset_control["mode"] != control["mode"]:
            raise ProfileError(
                "mode_mismatch",
                f"Mux DMA mode changed across reset: "
                f"{control['mode']} -> {reset_control['mode']}",
            )
        expected_reset_id = reset_control["reset_id"]
        print(f"Mux DMA counters reset (reset_id={expected_reset_id}).")

    baseline = fetch_mux_baseline(
        device, expected_reset_id, expected_mode=control["mode"]
    )
    samples = [make_mux_sample(baseline)]
    windows = []
    if duration <= 0:
        return samples, windows

    previous = baseline
    anchor = baseline.get("host_timestamp_mid") or time.monotonic()
    window_id = 0
    while window_id * interval < duration:
        window_id += 1
        delay = anchor + window_id * interval - time.monotonic()
        if delay > 0:
            time.sleep(delay)
        attempt_start = time.monotonic()
        try:
            current = fetch_mux_snapshot(device)
        except MuxUnsupportedError:
            raise
        except ProfileError as exc:
            window = {
                "window_id": window_id,
                "valid": False,
                "invalid_reason": exc.reason,
                "exclude_reason": exc.reason,
                "reasons": [exc.reason],
                "tasks": [],
            }
            windows.append(window)
            samples.append(
                make_mux_sample(
                    None,
                    window=window,
                    error_reason=exc.reason,
                    timestamp_mid=attempt_start,
                    round_trip_s=time.monotonic() - attempt_start,
                )
            )
            previous = None
            if on_window is not None:
                on_window(window)
            continue
        if previous is None:
            # Fresh baseline after an excluded window; no diff is taken
            # across the gap.
            issue = mux_snapshot_intrinsic_issue(current)
            if issue is not None:
                window = {
                    "window_id": window_id,
                    "valid": False,
                    "invalid_reason": issue,
                    "exclude_reason": issue,
                    "reasons": [issue],
                    "tasks": [],
                }
                windows.append(window)
                samples.append(make_mux_sample(current, window=window))
                if on_window is not None:
                    on_window(window)
                continue
            samples.append(make_mux_sample(current))
            previous = current
            print(
                f"[mux-dma] re-baseline snapshot_id={current['snapshot_id']} "
                f"reset_id={current['reset_id']}"
            )
            continue
        window = compute_mux_window(previous, current, window_id, max_gap)
        windows.append(window)
        samples.append(make_mux_sample(current, window=window))
        previous = current
        if on_window is not None:
            on_window(window)
    return samples, windows


def _csv_cell(value):
    if value is None:
        return ""
    if isinstance(value, bool):
        return "1" if value else "0"
    return value


def write_csv(path: str, samples: list[dict], windows: list[dict]):
    """Write per-sample rows; legacy columns first, profile columns after.

    In legacy mode the profile columns are blank.  In profile mode each
    sample carries its window (or None for a baseline); a failed fetch is
    a row with unknown values left blank, never zero-filled.
    """
    with open(path, "w", encoding="utf-8", newline="") as csv_file:
        writer = csv.writer(csv_file)
        writer.writerow(ALL_CSV_COLUMNS)
        if not samples:
            return

        first_timestamp = samples[0]["timestamp_mid"]
        for index, sample in enumerate(samples):
            timestamp = sample.get("timestamp_mid")
            row = [
                index,
                timestamp - first_timestamp
                if timestamp is not None and first_timestamp is not None
                else None,
                sample["round_trip_s"] * 1000.0,
                sample["generation"],
                sample["matrix_scan_count"],
                sample["overload_missed"],
                sample["divider"],
            ]
            is_profile = (
                "profile" in sample or "lite" in sample or "mux" in sample
            )
            if is_profile:
                window = sample.get("profile_window")
            elif index == 0:
                window = None
            else:
                window = windows[index - 1]
            if window is None:
                row.extend([""] * 11)
            else:
                row.extend(
                    [
                        window.get("dt"),
                        window.get("dG"),
                        window.get("dM"),
                        window.get("dL"),
                        window.get("raw_hz"),
                        window.get("actual_hz"),
                        window.get("expected_hz"),
                        window.get("effective_divider"),
                        window.get("missed_rate"),
                        window.get("valid"),
                        window.get("invalid_reason"),
                    ]
                )
            snapshot = (
                sample.get("profile")
                or sample.get("lite")
                or sample.get("mux")
                if is_profile
                else None
            )
            if snapshot is not None:
                row.extend(
                    [
                        snapshot["reset_id"],
                        snapshot["snapshot_id"],
                        snapshot["elapsed_cycles"],
                        snapshot["clock_hz"],
                    ]
                )
            else:
                row.extend([""] * 4)
            if window is not None and "dma_irq_count" in window:
                row.extend(
                    [
                        window.get("dma_irq_count"),
                        window.get("dma_cycles"),
                        window.get("dma_pct"),
                        window.get("fast_count"),
                        window.get("fast_wall_cycles"),
                        window.get("fast_net_cycles"),
                        window.get("gap_cycles"),
                        window.get("gap_irq_cycles"),
                        window.get("period_gt_62p5_count"),
                        window.get("budget_breaks"),
                        window.get("unclassified_pct"),
                    ]
                )
            else:
                row.extend([""] * 11)
            # exclude_reason mirrors invalid_reason exactly.
            row.append(window.get("invalid_reason") if window else None)
            if window is not None and "lite_build_mode" in window:
                step_counts = window.get("dma_step_sample_counts")
                row.extend(
                    [
                        window.get("lite_build_mode"),
                        window.get("dma_sample_count"),
                        window.get("dma_sample_cycles_sum"),
                        window.get("dma_mean_sample_cycles"),
                        window.get("dma_sample_max_since_reset"),
                        window.get("dma_completions_est"),
                        window.get("dma_body_pct_est"),
                        ";".join(str(count) for count in step_counts)
                        if step_counts is not None
                        else None,
                        window.get("fast_sample_count"),
                        window.get("fast_wall_us_sample_mean"),
                        window.get("period_gt_62p5_sample_frac"),
                        window.get("actual_hz_device"),
                        window.get("raw_hz_device"),
                        window.get("lite_note"),
                    ]
                )
            elif snapshot is not None and "dma_step_sample_counts" in snapshot:
                # Lite baseline row: build mode only, no window diff yet.
                build_mode = snapshot.get("build_mode")
                row.extend(
                    [
                        lite_build_mode_label(build_mode)
                        if build_mode is not None
                        else None
                    ]
                    + [""] * (len(LITE_CSV_COLUMNS) - 1)
                )
            else:
                row.extend([""] * len(LITE_CSV_COLUMNS))
            if snapshot is not None and "published_generations" in snapshot:
                for field in MUX_SNAPSHOT_CSV_FIELDS:
                    value = snapshot.get(field)
                    if field == "observed_wait_cycles" and value == 0:
                        # 0 means unmeasured, not a measured zero.
                        value = None
                    row.append(value)
            else:
                row.extend([""] * len(MUX_SNAPSHOT_CSV_FIELDS))
            if window is not None and "delta_published" in window:
                row.extend(
                    window.get(field) for field in MUX_WINDOW_CSV_FIELDS
                )
            else:
                row.extend([""] * len(MUX_WINDOW_CSV_FIELDS))
            writer.writerow([_csv_cell(value) for value in row])


def profile_snapshot_task_rows(snapshot: dict, window_id: int = 0) -> list[dict]:
    """Task rows for a lone snapshot: since-reset values, no window diff."""
    return [
        {
            "window_id": window_id,
            "task_id": task["task_id"],
            "task_name": task["task_name"],
            "calls": None,
            "calls_since_reset": task["calls"],
            "wall_cycles_window": None,
            "wall_cycles_since_reset": task["wall_cycles"],
            "net_cycles_window": None,
            "net_cycles_since_reset": task["net_cycles"],
            "max_wall_cycles_since_reset": task["max_wall_cycles"],
            "max_net_cycles_since_reset": task["max_net_cycles"],
            "delay_total_us_window": None,
            "delay_max_us_since_reset": task["delay_max_us"],
            "delay_ge_period_count": None,
            "matrix_deadline_crossed_count": None,
            "matrix_overdue_at_start_count": None,
            "budget_break_count": None,
        }
        for task in snapshot["tasks"]
    ]


def lite_snapshot_task_rows(snapshot: dict, window_id: int = 0) -> list[dict]:
    """Lite task rows for a lone snapshot: since-reset values, no diff."""
    return [
        {
            "window_id": window_id,
            "task_id": task["task_id"],
            "task_name": task["task_name"],
            "calls": None,
            "calls_since_reset": task["calls"],
            "wall_cycles_window": None,
            "wall_cycles_since_reset": task["sample_cycles_sum"],
            "net_cycles_window": None,
            "net_cycles_since_reset": None,
            "max_wall_cycles_since_reset": task["sample_max_since_reset"],
            "max_net_cycles_since_reset": None,
            "delay_total_us_window": None,
            "delay_max_us_since_reset": None,
            "delay_ge_period_count": None,
            "matrix_deadline_crossed_count": None,
            "matrix_overdue_at_start_count": None,
            "budget_break_count": None,
            "sample_count_window": None,
            "mean_wall_cycles_sample": None,
            "measured": task["measured"],
        }
        for task in snapshot["tasks"]
    ]


def write_task_csv(path: str, windows: list[dict]):
    """Longitudinal per-task rows, one per task per window."""
    with open(path, "w", encoding="utf-8", newline="") as csv_file:
        writer = csv.writer(csv_file)
        writer.writerow(TASK_CSV_COLUMNS)
        for window in windows:
            for task in window.get("tasks", []):
                writer.writerow(
                    [_csv_cell(task.get(column)) for column in TASK_CSV_COLUMNS]
                )


def _fmt(value, spec=".1f"):
    return "N/A" if value is None else format(value, spec)


def print_profile_window(window: dict):
    window_id = window.get("window_id", "?")
    if not window.get("valid"):
        print(
            f"[profile window {window_id}] INVALID "
            f"exclude_reason={window.get('invalid_reason')}"
        )
        if "raw_hz" not in window:
            return
    print(
        f"[profile window {window_id}] "
        f"device_dt={_fmt(window.get('device_dt'), '.3f')}s "
        f"raw={_fmt(window.get('raw_hz'))}Hz "
        f"actual={_fmt(window.get('actual_hz'))}Hz "
        f"expected={_fmt(window.get('expected_hz'))}Hz "
        f"missed={_fmt(window.get('missed_rate'), '.2%')} "
        f"DMA={_fmt(window.get('dma_pct'), '.2f')}% "
        f"({window.get('dma_cycles')} cycles, "
        f"{window.get('dma_irq_count')} irq) "
        f"fast_net={window.get('fast_net_cycles')} cycles "
        f"({_fmt(window.get('fast_net_pct'), '.2f')}%) "
        f"gap={window.get('gap_cycles')} cycles "
        f"gap_irq={window.get('gap_irq_cycles')} cycles "
        f"unclassified={_fmt(window.get('unclassified_pct'), '.2f')}% "
        f"budget_breaks={window.get('budget_breaks')} "
        f"period>62.5us={window.get('period_gt_62p5_count')}"
    )


def print_profile_snapshot(snapshot: dict):
    print("=== Scan Profile Snapshot ===")
    print(f"  reset_id              : {snapshot['reset_id']}")
    print(f"  snapshot_id           : {snapshot['snapshot_id']}")
    print(f"  elapsed_cycles        : {snapshot['elapsed_cycles']}")
    print(f"  clock_hz              : {snapshot['clock_hz']}")
    print(f"  state_flags           : 0x{snapshot['state_flags']:08X}")
    print(f"  generation            : {snapshot['generation']}")
    print(f"  matrix_scan_count     : {snapshot['matrix_scan_count']}")
    print(f"  overload_missed       : {snapshot['overload_missed']}")
    print(f"  divider               : {snapshot['divider']}")
    print(f"  dma_total             : {snapshot['dma_total']}")
    print(f"  dma_cycles            : {snapshot['dma_cycles']}")
    print(f"  adc_start_path        : {snapshot['adc_start_path']}")
    print(f"  hw_fallback_count     : {snapshot['hw_fallback_count']}")
    print(f"  diagnostic_mode_active: {snapshot['diagnostic_mode_active']}")


def print_profile_summary(summary: dict):
    print("=== Scan Rate Summary (profile) ===")
    print("  time basis              : device elapsed_cycles/clock_hz")
    print(f"  valid_windows           : {summary['valid_windows']}")
    print(f"  invalid_windows         : {summary['invalid_windows']}")
    print(f"  total_device_dt_s       : {_fmt(summary['total_device_dt'], '.6f')}")
    print(f"  total_host_dt_s         : {_fmt(summary['total_host_dt'], '.6f')}")
    print(f"  total_dG                : {summary['total_dG']}")
    print(f"  total_dM                : {summary['total_dM']}")
    print(f"  total_dL                : {summary['total_dL']}")
    print(f"  raw_hz (device)         : {_fmt(summary['raw_hz'])}")
    print(f"  actual_hz (device)      : {_fmt(summary['actual_hz'])}")
    print(f"  expected_hz (device)    : {_fmt(summary['expected_hz'])}")
    print(f"  raw_hz (host)           : {_fmt(summary['raw_hz_host'])}")
    print(f"  actual_hz (host)        : {_fmt(summary['actual_hz_host'])}")
    print(f"  effective_divider       : {_fmt(summary['effective_divider'], '.4f')}")
    print(f"  missed_rate             : {_fmt(summary['missed_rate'], '.4%')}")
    print(f"  dma_pct                 : {_fmt(summary['dma_pct'], '.2f')}%")
    print(f"  dma_irq_count           : {summary['dma_irq_count']}")
    print(f"  fast_count              : {summary['fast_count']}")
    print(f"  fast_net_cycles         : {summary['fast_net_cycles']}")
    print(f"  gap_cycles              : {summary['gap_cycles']}")
    print(f"  gap_irq_cycles          : {summary['gap_irq_cycles']}")
    print(f"  period_gt_62p5_count    : {summary['period_gt_62p5_count']}")
    print(f"  budget_breaks           : {summary['budget_breaks']}")
    print(
        f"  unclassified_pct        : "
        f"{_fmt(summary['unclassified_pct'], '.2f')}%"
    )
    print(f"  min_actual_hz (device)  : {_fmt(summary['min_actual_hz'])}")
    print(
        "  frac_windows_ge_15840   : "
        f"{_fmt(summary['frac_windows_ge_15840'], '.4f')}"
    )


def print_lite_window(window: dict):
    window_id = window.get("window_id", "?")
    if not window.get("valid"):
        print(
            f"[lite window {window_id}] INVALID "
            f"exclude_reason={window.get('invalid_reason')}"
        )
        if "raw_hz" not in window:
            return
    print(
        f"[lite window {window_id}] "
        f"mode={window.get('lite_build_mode')} "
        f"host_dt={_fmt(window.get('host_dt'), '.3f')}s "
        f"device_dt={_fmt(window.get('device_dt'), '.3f')}s "
        f"raw={_fmt(window.get('raw_hz'))}Hz(host) "
        f"actual={_fmt(window.get('actual_hz'))}Hz(host) "
        f"raw_device={_fmt(window.get('raw_hz_device'))}Hz "
        f"actual_device={_fmt(window.get('actual_hz_device'))}Hz "
        f"missed={_fmt(window.get('missed_rate'), '.2%')} "
        f"DMA body est={_fmt(window.get('dma_body_pct_est'), '.2f')}% "
        f"(mean {_fmt(window.get('dma_mean_sample_cycles'), '.1f')} cycles, "
        f"{window.get('dma_sample_count')} samples, "
        f"{window.get('dma_completions_est')} completions est) "
        f"fast mean={_fmt(window.get('fast_wall_us_sample_mean'), '.2f')}us "
        f"({window.get('fast_sample_count')} samples) "
        f"period>62.5us frac="
        f"{_fmt(window.get('period_gt_62p5_sample_frac'), '.4f')}"
        + (f" note={window['lite_note']}" if window.get("lite_note") else "")
    )


def print_lite_snapshot(snapshot: dict):
    print("=== Lite Scan Profile Snapshot ===")
    print(
        f"  build_mode            : "
        f"{lite_build_mode_description(snapshot.get('build_mode'))}"
    )
    print(f"  reset_id              : {snapshot['reset_id']}")
    print(f"  snapshot_id           : {snapshot['snapshot_id']}")
    print(f"  cycle                 : {snapshot['cycle']}")
    print(f"  clock_hz              : {snapshot['clock_hz']}")
    print(f"  state_flags           : 0x{snapshot['state_flags']:08X}")
    print(f"  generation            : {snapshot['generation']}")
    print(f"  matrix_scan_count     : {snapshot['matrix_scan_count']}")
    print(f"  overload_missed       : {snapshot['overload_missed']}")
    print(f"  divider               : {snapshot['divider']}")
    print(f"  dma_sample_count      : {snapshot['dma_sample_count']}")
    print(f"  dma_sample_cycles_sum : {snapshot['dma_sample_cycles_sum']}")
    print(f"  fast_sample_count     : {snapshot['fast_sample_count']}")
    print(f"  adc_start_path        : {snapshot['adc_start_path']}")
    print(f"  hw_fallback_count     : {snapshot['hw_fallback_count']}")
    print(f"  diagnostic_mode       : {snapshot['diagnostic_mode']}")


def print_lite_summary(summary: dict):
    print("=== Scan Rate Summary (lite) ===")
    print(f"  lite_build_mode         : {summary['lite_build_mode']}")
    print(
        "  time basis              : host for raw/actual, "
        "device cycle/clock_hz for *_device"
    )
    print(f"  valid_windows           : {summary['valid_windows']}")
    print(f"  invalid_windows         : {summary['invalid_windows']}")
    print(f"  total_host_dt_s         : {_fmt(summary['total_host_dt'], '.6f')}")
    print(f"  total_device_dt_s       : {_fmt(summary['total_device_dt'], '.6f')}")
    print(f"  total_dG                : {summary['total_dG']}")
    print(f"  total_dM                : {summary['total_dM']}")
    print(f"  total_dL                : {summary['total_dL']}")
    print(f"  raw_hz (host)           : {_fmt(summary['raw_hz_host'])}")
    print(f"  actual_hz (host)        : {_fmt(summary['actual_hz_host'])}")
    print(f"  raw_hz_device           : {_fmt(summary['raw_hz_device'])}")
    print(f"  actual_hz_device        : {_fmt(summary['actual_hz_device'])}")
    print(f"  expected_hz (host)      : {_fmt(summary['expected_hz'])}")
    print(f"  effective_divider       : {_fmt(summary['effective_divider'], '.4f')}")
    print(f"  missed_rate             : {_fmt(summary['missed_rate'], '.4%')}")
    print(
        f"  dma_body_pct_est        : "
        f"{_fmt(summary['dma_body_pct_est'], '.2f')}% "
        f"({summary['dma_estimate_windows']} estimate windows, "
        f"{summary['dma_sample_count']} samples, "
        f"{summary['dma_completions_est']} completions est)"
    )
    print(
        f"  fast_wall_us_sample_mean: "
        f"{_fmt(summary['fast_wall_us_sample_mean'], '.2f')}us "
        f"({summary['fast_sample_count']} samples)"
    )
    print(
        f"  period_gt_62p5_frac     : "
        f"{_fmt(summary['period_gt_62p5_sample_frac'], '.4f')}"
    )
    print(
        f"  min_actual_hz_device    : "
        f"{_fmt(summary['min_actual_hz_device'])}"
    )
    print(
        "  frac_windows_ge_15840   : "
        f"{_fmt(summary['frac_windows_ge_15840'], '.4f')}"
    )


def print_mux_window(window: dict):
    window_id = window.get("window_id", "?")
    if not window.get("valid"):
        print(
            f"[mux-dma window {window_id}] INVALID "
            f"exclude_reason={window.get('invalid_reason')}"
        )
        if "published_hz" not in window:
            return
    print(
        f"[mux-dma window {window_id}] "
        f"mode={window.get('mux_mode')} "
        f"host_dt={_fmt(window.get('host_dt'), '.3f')}s "
        f"device_dt={_fmt(window.get('device_dt'), '.3f')}s "
        f"published={_fmt(window.get('published_hz'))}Hz "
        f"half={_fmt(window.get('half_hz'))}Hz "
        f"full={_fmt(window.get('full_hz'))}Hz "
        f"irq={_fmt(window.get('irq_hz'))}Hz "
        f"(deltas {window.get('delta_published')}/"
        f"{window.get('delta_half')}/{window.get('delta_full')}/"
        f"{window.get('delta_irq')})"
    )


def print_mux_snapshot(snapshot: dict):
    print("=== Mux DMA Snapshot ===")
    print(
        f"  mode                  : "
        f"{mux_mode_description(snapshot['mode'])}"
    )
    print(f"  reset_id              : {snapshot['reset_id']}")
    print(f"  snapshot_id           : {snapshot['snapshot_id']}")
    print(f"  state_flags           : 0x{snapshot['state_flags']:08X}")
    print(f"  clock_hz              : {snapshot['clock_hz']}")
    print(f"  adc_hz                : {snapshot['adc_hz']}")
    print(f"  adc_div_field         : {snapshot['adc_div_field']}")
    print(f"  cctrl_after_reset     : 0x{snapshot['cctrl_after_reset']:08X}")
    print(f"  cctrl_runtime         : 0x{snapshot['cctrl_runtime']:08X}")
    print(f"  tmr_period_n          : {snapshot['tmr_period_n']}")
    print(f"  tmr_compare_k         : {snapshot['tmr_compare_k']}")
    print(f"  requested_delay_us    : {snapshot['requested_delay_us']}")
    observed = snapshot["observed_wait_cycles"]
    print(
        "  observed_wait_cycles  : "
        + ("N/A (unmeasured)" if observed == 0 else str(observed))
    )
    print(f"  gpio_dma_remaining    : {snapshot['gpio_dma_remaining']}")
    print(f"  adc_dma_remaining     : {snapshot['adc_dma_remaining']}")
    print(f"  half_count            : {snapshot['half_count']}")
    print(f"  full_count            : {snapshot['full_count']}")
    print(f"  irq_entries           : {snapshot['irq_entries']}")
    print(
        f"  published_generations : {snapshot['published_generations']}"
    )
    print(f"  rejected_frames       : {snapshot['rejected_frames']}")
    print(f"  error_count           : {snapshot['error_count']}")
    print(f"  fallback_count        : {snapshot['fallback_count']}")
    print(f"  fault_reason          : {snapshot['fault_reason']}")
    print(f"  max_isr_cycles        : {snapshot['max_isr_cycles']}")
    print(
        f"  full_scan_generation  : {snapshot['full_scan_generation']}"
    )
    print(f"  adc_start_path        : {snapshot['adc_start_path']}")
    print(f"  device_cycle_count    : {snapshot['device_cycle_count']}")


def print_mux_summary(summary: dict):
    print("=== Scan Rate Summary (mux-dma) ===")
    print(f"  mode                    : {summary['mux_mode']}")
    print(
        "  time basis              : host time; device_cycle_count is "
        "a cross-check only"
    )
    print(
        "  note                    : C1 rates are direct counter "
        "deltas; the command-171 8x delta-G DMA estimate is not used"
    )
    print(
        "  note                    : Raw 32 kHz / Actual 16 kHz are "
        "not guaranteed by this measurement"
    )
    print(f"  valid_windows           : {summary['valid_windows']}")
    print(f"  invalid_windows         : {summary['invalid_windows']}")
    print(f"  total_host_dt_s         : {_fmt(summary['total_host_dt'], '.6f')}")
    print(
        f"  total_device_dt_s       : "
        f"{_fmt(summary['total_device_dt'], '.6f')}"
    )
    print(f"  delta_published         : {summary['delta_published']}")
    print(f"  delta_half              : {summary['delta_half']}")
    print(f"  delta_full              : {summary['delta_full']}")
    print(f"  delta_irq               : {summary['delta_irq']}")
    print(f"  published_hz            : {_fmt(summary['published_hz'])}")
    print(f"  half_hz                 : {_fmt(summary['half_hz'])}")
    print(f"  full_hz                 : {_fmt(summary['full_hz'])}")
    print(f"  irq_hz                  : {_fmt(summary['irq_hz'])}")


def print_scan_summary(summary: dict):
    print("=== Scan Rate Summary (host time) ===")
    print(f"  valid_windows           : {summary['valid_windows']}")
    print(f"  total_dt                : {summary['total_dt']}")
    print(f"  total_dG                : {summary['total_dG']}")
    print(f"  total_dM                : {summary['total_dM']}")
    print(f"  total_dL                : {summary['total_dL']}")
    print(f"  raw_hz                  : {summary['raw_hz']}")
    print(f"  actual_hz               : {summary['actual_hz']}")
    print(f"  expected_hz             : {summary['expected_hz']}")
    print(f"  effective_divider       : {summary['effective_divider']}")
    print(f"  missed_rate             : {summary['missed_rate']}")
    print(f"  min_actual_hz           : {summary['min_actual_hz']}")
    print(
        "  frac_windows_ge_15840   : "
        f"{summary['frac_windows_ge_15840']}"
    )
    print(
        "  mean_raw_ge_32000       : "
        f"{1 if summary['mean_raw_ge_32000'] else 0}"
    )
    print(
        "  mean_actual_ge_16000    : "
        f"{1 if summary['mean_actual_ge_16000'] else 0}"
    )


def print_matrix_diagnostics(diag: dict):
    divider = diag["matrix_processing_divider"]
    raw_hz = diag["raw_scan_hz"]
    expected = raw_hz // divider if divider else 0

    print("=== Matrix Scan Diagnostics ===")
    print(f"  scan_count                  : {diag['scan_count']}")
    print(f"  matrix_scan_hz              : {diag['matrix_scan_hz']}")
    print(f"  expected_matrix_scan_hz     : {diag['expected_matrix_scan_hz']}")
    print(f"  computed expected (raw/div) : {expected}")
    print(f"  raw_scan_hz                 : {raw_hz}")
    print(f"  matrix_processing_divider   : {divider}")
    print(f"  last_matrix_scan_us         : {diag['last_matrix_scan_us']}")
    print(f"  max_matrix_scan_us          : {diag['max_matrix_scan_us']}")
    print(f"  last_raw_scan_us            : {diag['last_raw_scan_us']}")
    print(f"  max_raw_scan_us             : {diag['max_raw_scan_us']}")
    print(f"  full_scan_generation        : {diag['full_scan_generation']}")
    print(f"  missed_generation_count     : {diag['missed_generation_count']}")
    print(f"  intentional_skip_count      : {diag['intentional_skip_count']}")
    print(f"  coalesced_generation_count  : {diag['coalesced_generation_count']}")
    print(f"  overload_missed_gen_count   : {diag['overload_missed_generation_count']}")
    print(f"  scheduler_budget_exhausted  : {diag['scheduler_budget_exhausted_count']}")
    print(f"  matrix_fast_overrun_count   : {diag['matrix_fast_overrun_count']}")

    if diag["scheduler_budget_exhausted_count"] or diag["overload_missed_generation_count"]:
        print("\n  WARNING: scheduler is falling behind. Increase task intervals or reduce divider.")
    else:
        print("\n  OK: no scheduler overruns detected.")


def print_analog_diagnostics(diag: dict):
    print("=== Analog Scan Diagnostics ===")
    print(f"  estimated_scan_hz     : {diag['estimated_scan_hz']}")
    print(f"  mux_sample_delay_us   : {diag['mux_sample_delay_us']}")
    print(f"  mux_step_count        : {diag['mux_step_count']}")
    print(f"  scan_count            : {diag['scan_count']}")
    print(f"  last_scan_us          : {diag['last_scan_us']}")
    print(f"  max_scan_us           : {diag['max_scan_us']}")
    print(f"  last_scan_cycles      : {diag['last_scan_cycles']}")
    print(f"  max_scan_cycles       : {diag['max_scan_cycles']}")
    print(f"  bad_channel_id_count  : {diag['bad_channel_id_count']}")
    print(f"  dma_overrun_count     : {diag['dma_overrun_count']}")
    print(f"  overrun_count         : {diag['overrun_count']}")
    print(f"  spi_error_count       : {diag['spi_error_count']}")
    print(f"  missed_scan_count     : {diag['missed_scan_count']}")
    if diag.get("adc_start_path") is not None:
        path_names = {0: "TMR6", 1: "TMR2 HW trigger", 2: "TMR6 (HW fallback)"}
        print(
            f"  adc_start_path        : {diag['adc_start_path']}"
            f" ({path_names.get(diag['adc_start_path'], 'unknown')})"
        )
        print(f"  dma_error_count       : {diag['dma_error_count']}")
        print(f"  hw_fallback_count     : {diag['hw_fallback_count']}")


def print_histograms(histograms):
    if histograms is None:
        print(
            "Scan timing histograms unavailable "
            "(firmware was not built with MATRIX_16K_TIMING_HISTOGRAM)."
        )
        return

    print("=== Scan Timing Histograms ===")
    print(
        "  index name           count  median_cycles  p95_cycles  p99_cycles  "
        "max_cycles  median_us  p95_us  p99_us  max_us"
    )
    for histogram in histograms:
        index = histogram["index"]
        name = (
            HISTOGRAM_NAMES[index]
            if 0 <= index < len(HISTOGRAM_NAMES)
            else "unknown"
        )
        cpu_hz = histogram["cpu_hz"]
        if cpu_hz > 0:
            median_us = f"{histogram['median_cycles'] * 1000000.0 / cpu_hz:.2f}"
            p95_us = f"{histogram['p95_cycles'] * 1000000.0 / cpu_hz:.2f}"
            p99_us = f"{histogram['p99_cycles'] * 1000000.0 / cpu_hz:.2f}"
            max_us = f"{histogram['max_cycles'] * 1000000.0 / cpu_hz:.2f}"
        else:
            median_us = ""
            p95_us = ""
            p99_us = ""
            max_us = ""
        print(
            f"  {index:5d} {name:<13} {histogram['count']:>6d} "
            f"{histogram['median_cycles']:>13d} {histogram['p95_cycles']:>11d} "
            f"{histogram['p99_cycles']:>11d} {histogram['max_cycles']:>10d} "
            f"{median_us:>9} {p95_us:>7} {p99_us:>7} {max_us:>6}"
        )


HW_FAILURE_STAGES = {
    0: "none",
    1: "timer_period_invalid",
    2: "calibration_prep_timeout",
    3: "calibration_timeout",
    4: "first_scan_timeout",
    5: "dma_error",
    6: "runtime_stall",
}


def parse_hw_failure(response: bytes):
    if len(response) < RAW_HID_EP_SIZE:
        raise RuntimeError("Short ADC failure report")
    if response[0] == COMMAND_UNKNOWN:
        return None  # Older builds and software-trigger targets.
    if response[0] != COMMAND_GET_ADC_HW_FAILURE:
        raise RuntimeError(f"Unexpected ADC failure command: {response[0]}")
    fields = struct.unpack_from("<15I", response, 1)
    if fields[0] != 1:
        raise RuntimeError(f"Unknown ADC failure report version: {fields[0]}")
    return {
        "hw_failure_stage": HW_FAILURE_STAGES.get(fields[1], f"unknown({fields[1]})"),
        "hw_timer_hz": fields[2],
        "hw_mux_delay_us": fields[3],
        "hw_tmr2_ctrl1": f"0x{fields[4]:08X}",
        "hw_tmr2_ctrl2": f"0x{fields[5]:08X}",
        "hw_tmr2_overflow": fields[6] & 1,
        "hw_tmr2_counter": fields[7],
        "hw_tmr2_period": fields[8],
        "hw_adc_trigger_config": f"0x{fields[9]:08X}",
        "hw_adc_trigger_enabled": (fields[9] >> 20) & 1,
        "hw_adc_trigger_source": (fields[9] >> 17) & 7,
        "hw_adc_status": f"0x{fields[10]:08X}",
        "hw_dma_remaining": fields[11],
        "hw_dma_complete_count": fields[12],
        "hw_mux_channel": fields[13],
        "hw_first_scan_elapsed_us": fields[14],
    }


def print_hw_failure_if_needed(device, diag):
    if diag.get("adc_start_path") != 2 and not diag.get("hw_fallback_count"):
        return
    send_command(device, COMMAND_GET_ADC_HW_FAILURE)
    snapshot = parse_hw_failure(bytes(device.read(RAW_HID_EP_SIZE, 1000)))
    if snapshot is None:
        print("ADC fallback snapshot unavailable on this firmware")
        return
    print("=== ADC snapshot before TMR6 fallback ===")
    for name, value in snapshot.items():
        print(f"  {name:<26}: {value}")


def read_scan_health(device, label):
    response = send_command_and_read_response(device, COMMAND_GET_ANALOG_SCAN_DIAGNOSTICS)
    diag = parse_analog_diagnostics(response)
    print(f"ADC {label}:")
    print_analog_diagnostics(diag)
    print_hw_failure_if_needed(device, diag)
    return diag


def scan_health_issue(before, after):
    for diag in (before, after):
        if diag["adc_start_path"] == 2 or diag["hw_fallback_count"]:
            return "hardware_fallback"
    if before["adc_start_path"] != after["adc_start_path"]:
        return "adc_path_changed"
    if before["dma_error_count"] != after["dma_error_count"]:
        return "dma_error_count_changed"
    return None


def run_profile_mode(device, args) -> int:
    """--profile measurement; returns the process exit code."""
    try:
        samples, windows = collect_profile_samples(
            device,
            args.duration,
            args.interval,
            reset=args.reset,
            max_gap=args.max_gap,
            on_window=print_profile_window,
        )
    except ProfileUnsupportedError:
        print(
            "Error: this firmware does not support the scan profile "
            f"command {COMMAND_SCAN_PROFILE} required by --profile "
            f"(it answered {COMMAND_UNKNOWN}). Flash a Phase 3-A "
            "diagnostic build, or re-run without --profile to use the "
            "legacy diagnostics. No profile values were treated as zero.",
            file=sys.stderr,
        )
        return 1
    except ProfileError as exc:
        print(f"Error: scan profile failed ({exc.reason}): {exc}",
              file=sys.stderr)
        return 1

    if args.csv:
        write_csv(args.csv, samples, windows)
    if getattr(args, "task_csv", None):
        if args.duration <= 0:
            write_task_csv(
                args.task_csv,
                [{"tasks": profile_snapshot_task_rows(samples[0]["profile"])}],
            )
        else:
            write_task_csv(args.task_csv, windows)

    if args.duration <= 0:
        print_profile_snapshot(samples[0]["profile"])
        if args.histograms:
            print_histograms(query_histograms(device))
        return 0

    summary = summarize_profile(windows)
    print_profile_summary(summary)
    if args.histograms:
        print_histograms(query_histograms(device))
    if summary["valid_windows"] == 0:
        print(
            "Error: all profile windows were excluded; "
            "this measurement is not valid.",
            file=sys.stderr,
        )
        return 1
    return 0


def run_lite_mode(device, args) -> int:
    """--lite measurement; returns the process exit code."""
    try:
        samples, windows = collect_lite_samples(
            device,
            args.duration,
            args.interval,
            reset=args.reset,
            max_gap=getattr(args, "max_gap", None),
            on_window=print_lite_window,
        )
    except LiteUnsupportedError:
        print(
            "Error: this firmware does not support the Lite scan "
            f"profile command {COMMAND_SCAN_PROFILE_LITE} required by "
            f"--lite (it answered {COMMAND_UNKNOWN}); D/Full diagnostic "
            "builds do not implement it either. Flash an I/F/L Lite "
            "build, or re-run without --lite. No Lite values were "
            "treated as zero.",
            file=sys.stderr,
        )
        return 1
    except ProfileError as exc:
        print(f"Error: Lite scan profile failed ({exc.reason}): {exc}",
              file=sys.stderr)
        return 1

    if args.csv:
        write_csv(args.csv, samples, windows)
    if getattr(args, "task_csv", None):
        if args.duration <= 0:
            write_task_csv(
                args.task_csv,
                [{"tasks": lite_snapshot_task_rows(samples[0]["lite"])}],
            )
        else:
            write_task_csv(args.task_csv, windows)

    if args.duration <= 0:
        print_lite_snapshot(samples[0]["lite"])
        if getattr(args, "histograms", False):
            print_histograms(query_histograms(device))
        return 0

    summary = summarize_lite(windows)
    print_lite_summary(summary)
    if getattr(args, "histograms", False):
        print_histograms(query_histograms(device))
    if summary["valid_windows"] == 0:
        print(
            "Error: all lite windows were excluded; "
            "this measurement is not valid.",
            file=sys.stderr,
        )
        return 1
    return 0


def run_mux_mode(device, args) -> int:
    """--mux-dma measurement; returns the process exit code."""
    try:
        samples, windows = collect_mux_samples(
            device,
            args.duration,
            args.interval,
            reset=args.reset,
            max_gap=getattr(args, "max_gap", None),
            on_window=print_mux_window,
        )
    except MuxUnsupportedError:
        print(
            "Error: this firmware does not support the mux DMA "
            f"command {COMMAND_GET_MUX_DMA} required by --mux-dma "
            f"(it answered {COMMAND_UNKNOWN}). Flash a Phase 3-C "
            "C0/C1 build, or re-run without --mux-dma. No mux DMA "
            "values were treated as zero and no CSV was written.",
            file=sys.stderr,
        )
        return 1
    except ProfileError as exc:
        print(f"Error: mux DMA failed ({exc.reason}): {exc}",
              file=sys.stderr)
        return 1

    if args.csv:
        write_csv(args.csv, samples, windows)

    if args.duration <= 0:
        print_mux_snapshot(samples[0]["mux"])
        if getattr(args, "histograms", False):
            print_histograms(query_histograms(device))
        return 0

    summary = summarize_mux(windows)
    print_mux_summary(summary)
    if getattr(args, "histograms", False):
        print_histograms(query_histograms(device))
    if summary["valid_windows"] == 0:
        print(
            "Error: all mux-dma windows were excluded; "
            "this measurement is not valid.",
            file=sys.stderr,
        )
        return 1
    return 0


def run_mux_fault_mode(device, args) -> int:
    """--mux-fault single-shot readout; returns the process exit code.

    Starts from FAULT_INFO; no QUERY/COMMIT/RESET is sent first, so the
    record is read exactly as kept since boot.
    """
    try:
        result = fetch_mux_fault(device)
    except ProfileError as exc:
        print(f"Error: mux fault readout failed ({exc.reason}): {exc}",
              file=sys.stderr)
        if getattr(args, "fault_json", None):
            with open(args.fault_json, "w", encoding="utf-8") as f:
                json.dump(
                    {
                        "schema": "libhmk-mux-fault-v1",
                        "state": "ERROR",
                        "fault_detected": None,
                        "error_reason": exc.reason,
                        "error": str(exc),
                        "record": None,
                    },
                    f,
                    indent=2,
                )
                f.write("\n")
        return 1
    print_mux_fault(result)
    if getattr(args, "fault_json", None):
        with open(args.fault_json, "w", encoding="utf-8") as f:
            json.dump(mux_fault_json_obj(result), f, indent=2)
            f.write("\n")
        print(f"[mux-fault] JSON written to {args.fault_json}")
    extension = result.get("extension") or {}
    if extension.get("status") == "corrupt":
        # The v1 record and JSON are saved above; a corrupt extension
        # is not a pass.  Unsupported extension and EMPTY exit zero.
        print(
            "Error: mux fault extension is corrupt "
            f"({extension.get('error_reason')}): "
            f"{extension.get('error')}; v1 record kept",
            file=sys.stderr,
        )
        return 1
    return 0


def _write_phase_json(path, obj) -> bool:
    """Write phase JSON; a file failure is reported separately
    from any HID/protocol failure that produced the object."""
    try:
        with open(path, "w", encoding="utf-8") as f:
            json.dump(obj, f, indent=2, sort_keys=True)
            f.write("\n")
    except OSError as exc:
        print(f"Error: failed to write phase JSON to {path}: {exc}",
              file=sys.stderr)
        return False
    return True


def run_mux_phase_mode(device, args) -> int:
    """--mux-phase single-shot readout; returns the process exit code."""
    try:
        result = fetch_mux_phase(device)
    except ProfileError as exc:
        failure = _attach_failure(exc, "phase_fetch")
        stage = failure.get("stage") or "phase_fetch"
        print(f"Error: mux phase readout failed at {stage} "
              f"({exc.reason}): {exc}", file=sys.stderr)
        phase_json = getattr(args, "phase_json", None)
        if phase_json:
            partial = getattr(exc, "partial", None)
            if partial is None:
                partial = {"status": "error", "reason": exc.reason,
                           "error": str(exc), "failure": failure}
            if _write_phase_json(phase_json, partial):
                print(f"Wrote {phase_json} (partial: {exc.reason})")
        return 1
    print_mux_phase(result)
    phase_json = getattr(args, "phase_json", None)
    if phase_json:
        if not _write_phase_json(phase_json, result):
            return 1
        print(f"Wrote {phase_json}")
    return 0


def main():
    parser = argparse.ArgumentParser(
        description="Query libhmk keyboard scan-rate diagnostics via Raw HID"
    )
    parser.add_argument(
        "--vid",
        type=lambda x: int(x, 0),
        default=0x0108,
        help="USB Vendor ID (default: 0x0108)",
    )
    parser.add_argument(
        "--pid",
        type=lambda x: int(x, 0),
        default=0x0111,
        help="USB Product ID (default: 0x0111)",
    )
    parser.add_argument(
        "--reset",
        action="store_true",
        help="Reset diagnostics counters before reading",
    )
    parser.add_argument(
        "--bootloader",
        action="store_true",
        help="Send bootloader command and exit (enter DFU mode)",
    )
    parser.add_argument(
        "--diagnostic-mode",
        choices=("status", "on", "off"),
        help="Read, start, or stop integrated diagnostic mode and exit",
    )
    parser.add_argument(
        "--duration",
        type=float,
        default=0.0,
        help="Poll duration in seconds (default: 0, single-shot diagnostics)",
    )
    parser.add_argument(
        "--histograms",
        action="store_true",
        help="query scan timing histograms after diagnostics; "
        "requires matrix_16k firmware",
    )
    parser.add_argument(
        "--interval",
        type=float,
        default=1.0,
        help="Polling interval in seconds (default: 1.0)",
    )
    parser.add_argument(
        "--csv",
        metavar="PATH",
        help="Write per-sample and per-window diagnostics to CSV",
    )
    parser.add_argument(
        "--max-gap",
        type=float,
        default=None,
        help="Maximum valid window gap in seconds (default: "
        "max(3*interval, 5); --lite uses a fixed 15 s dropout limit "
        "unless this is set)",
    )
    profile_group = parser.add_mutually_exclusive_group()
    profile_group.add_argument(
        "--profile",
        action="store_true",
        help="Use the Phase 3-A scan profile snapshot API (command 170); "
        "with --reset this performs the bulk profile reset instead of the "
        "legacy matrix/analog resets",
    )
    profile_group.add_argument(
        "--lite",
        action="store_true",
        help="Use the Phase 3-A2 Lite sampled profile API (command 171, "
        "build modes I/F/L); with --reset this performs the Lite reset "
        "instead of the legacy matrix/analog resets",
    )
    profile_group.add_argument(
        "--mux-dma",
        action="store_true",
        help="Use the Phase 3-C mux DMA snapshot API (command 172, "
        "modes C0 audit / C1 mux DMA); with --reset this performs the "
        "mux DMA reset instead of the legacy matrix/analog resets. "
        "C1 rates are direct counter deltas over host time and do not "
        "use the command-171 8x delta-G DMA estimate; Raw 32 kHz / "
        "Actual 16 kHz are not guaranteed",
    )
    parser.add_argument(
        "--mux-fault",
        action="store_true",
        help="Read the Phase 3-C1.1 first-fault record (command 172 "
        "FAULT_INFO/FAULT_PAGE) and exit; starts from FAULT_INFO with "
        "no QUERY/COMMIT/RESET first. Cannot be combined with "
        "--mux-dma/--profile/--lite/--reset",
    )
    parser.add_argument(
        "--mux-phase",
        action="store_true",
        help="Read the Phase 3-C1.2 unit B1 phase-judgement aggregate "
        "(command 172 ops 8/9) and exit; counters are since boot. "
        "Cannot be combined with --mux-fault/--mux-dma/--profile/"
        "--lite/--reset",
    )
    parser.add_argument(
        "--fault-json",
        metavar="PATH",
        help="With --mux-fault, also write the fault record as JSON "
        "(raw integers, units, reason names, state; unobserved fields "
        "are null)",
    )
    parser.add_argument(
        "--phase-json",
        metavar="PATH",
        help="With --mux-phase, also write the phase aggregate as JSON "
        "(unobserved fields are null)",
    )
    parser.add_argument(
        "--task-csv",
        metavar="PATH",
        help="Write longitudinal per-task profile rows to CSV "
        "(requires --profile or --lite)",
    )
    args = parser.parse_args()

    if not args.duration >= 0:
        parser.error("--duration must be >= 0")
    if not args.interval > 0:
        parser.error("--interval must be > 0")
    if args.max_gap is None:
        # Lite windows use their fixed 15 s dropout limit unless the
        # user sets --max-gap explicitly (see compute_lite_window).
        if not getattr(args, "lite", False):
            args.max_gap = max(3.0 * args.interval, 5.0)
    elif not args.max_gap > 0:
        parser.error("--max-gap must be > 0")
    if getattr(args, "fault_json", None) and not getattr(
        args, "mux_fault", False
    ):
        parser.error("--fault-json requires --mux-fault")
    if getattr(args, "phase_json", None) and not getattr(
        args, "mux_phase", False
    ):
        parser.error("--phase-json requires --mux-phase")
    if getattr(args, "mux_phase", False):
        if (
            getattr(args, "mux_fault", False)
            or getattr(args, "mux_dma", False)
            or getattr(args, "profile", False)
            or getattr(args, "lite", False)
        ):
            parser.error(
                "--mux-phase cannot be combined with "
                "--mux-fault/--mux-dma/--profile/--lite"
            )
        if args.reset:
            parser.error("--mux-phase cannot be combined with --reset")
        if args.bootloader or args.diagnostic_mode:
            parser.error(
                "--mux-phase cannot be combined with "
                "--bootloader/--diagnostic-mode"
            )
        if args.csv or getattr(args, "task_csv", None) or args.histograms:
            parser.error(
                "--mux-phase cannot be combined with "
                "--csv/--task-csv/--histograms"
            )
        if args.duration > 0:
            parser.error("--mux-phase is single-shot; --duration must be 0")
    if getattr(args, "mux_fault", False):
        if (
            getattr(args, "mux_dma", False)
            or getattr(args, "profile", False)
            or getattr(args, "lite", False)
        ):
            parser.error(
                "--mux-fault cannot be combined with "
                "--mux-dma/--profile/--lite"
            )
        if args.reset:
            parser.error("--mux-fault cannot be combined with --reset")
        if args.bootloader or args.diagnostic_mode:
            parser.error(
                "--mux-fault cannot be combined with "
                "--bootloader/--diagnostic-mode"
            )
        if args.csv or getattr(args, "task_csv", None) or args.histograms:
            parser.error(
                "--mux-fault cannot be combined with "
                "--csv/--task-csv/--histograms"
            )
        if args.duration > 0:
            parser.error("--mux-fault is single-shot; --duration must be 0")
    if getattr(args, "mux_dma", False) and getattr(args, "task_csv", None):
        parser.error("--task-csv cannot be combined with --mux-dma")
    if getattr(args, "task_csv", None) and not (
        getattr(args, "profile", False) or getattr(args, "lite", False)
    ):
        parser.error("--task-csv requires --profile or --lite")
    if (
        getattr(args, "profile", False)
        or getattr(args, "lite", False)
        or getattr(args, "mux_dma", False)
    ) and (args.bootloader or args.diagnostic_mode):
        parser.error(
            "--profile/--lite/--mux-dma cannot be combined with "
            "--bootloader/--diagnostic-mode"
        )

    try:
        import hid
    except ImportError as exc:
        print(
            "Error: Python 'hidapi' package is required.\n"
            "Install with:  pip install hidapi",
            file=sys.stderr,
        )
        raise SystemExit(1) from exc

    device, dev_info = open_device(args.vid, args.pid)
    print(
        f"Opened {dev_info['manufacturer_string']} {dev_info['product_string']} "
        f"({dev_info['vendor_id']:04X}:{dev_info['product_id']:04X}) "
        f"path={dev_info['path']!r}"
    )

    if args.bootloader:
        send_command(device, COMMAND_BOOTLOADER)
        print("Bootloader command sent. Device should now be in DFU mode.")
        return

    if args.diagnostic_mode:
        if args.diagnostic_mode == "status":
            response = send_command_and_read_response(
                device, COMMAND_GET_DIAGNOSTIC_MODE
            )
        else:
            response = send_command_and_read_response(
                device,
                COMMAND_SET_DIAGNOSTIC_MODE,
                bytes([1 if args.diagnostic_mode == "on" else 0]),
            )
        print(
            "Diagnostic mode is "
            + ("active." if response[1] else "inactive.")
        )
        return

    if getattr(args, "mux_phase", False):
        exit_code = run_mux_phase_mode(device, args)
        if exit_code:
            raise SystemExit(exit_code)
        return

    if getattr(args, "mux_fault", False):
        exit_code = run_mux_fault_mode(device, args)
        if exit_code:
            raise SystemExit(exit_code)
        return

    if getattr(args, "profile", False):
        exit_code = run_profile_mode(device, args)
        if exit_code:
            raise SystemExit(exit_code)
        return

    if getattr(args, "lite", False):
        exit_code = run_lite_mode(device, args)
        if exit_code:
            raise SystemExit(exit_code)
        return

    if getattr(args, "mux_dma", False):
        exit_code = run_mux_mode(device, args)
        if exit_code:
            raise SystemExit(exit_code)
        return

    if args.reset:
        send_command_and_read_response(device, COMMAND_RESET_MATRIX_SCAN_DIAGNOSTICS)
        send_command_and_read_response(device, COMMAND_RESET_ANALOG_SCAN_DIAGNOSTICS)
        print("Diagnostics counters reset.\n")
        time.sleep(0.2)

    if args.duration > 0:
        before = read_scan_health(device, "before")
        samples = collect_matrix_samples(device, args.duration, args.interval)
        after = read_scan_health(device, "after")
        windows = compute_windows(samples, args.max_gap)
        issue = scan_health_issue(before, after)
        if issue:
            print(f"Measurement excluded: {issue}", file=sys.stderr)
            for window in windows:
                window["valid"] = False
                window["invalid_reason"] = window["invalid_reason"] or issue
        if args.csv:
            write_csv(args.csv, samples, windows)
        print_scan_summary(summarize(samples, windows))
        if args.histograms:
            print_histograms(query_histograms(device))
        return

    send_time = time.monotonic()
    matrix_response = send_command_and_read_response(
        device, COMMAND_GET_MATRIX_SCAN_DIAGNOSTICS
    )
    receive_time = time.monotonic()
    matrix_diag = parse_matrix_diagnostics(matrix_response)
    if args.csv:
        matrix_sample = make_sample(matrix_diag, send_time, receive_time)
        write_csv(args.csv, [matrix_sample], [])
    print_matrix_diagnostics(matrix_diag)

    print()

    analog_response = send_command_and_read_response(
        device, COMMAND_GET_ANALOG_SCAN_DIAGNOSTICS
    )
    analog_diag = parse_analog_diagnostics(analog_response)
    print_analog_diagnostics(analog_diag)
    print_hw_failure_if_needed(device, analog_diag)
    if args.histograms:
        print_histograms(query_histograms(device))


if __name__ == "__main__":
    raise SystemExit(main())
