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
"""

import argparse
import csv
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

ALL_CSV_COLUMNS = CSV_COLUMNS + PROFILE_CSV_COLUMNS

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
            is_profile = "profile" in sample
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
            snapshot = sample.get("profile") if is_profile else None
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
        help="Maximum valid window gap in seconds (default: max(3*interval, 5))",
    )
    parser.add_argument(
        "--profile",
        action="store_true",
        help="Use the Phase 3-A scan profile snapshot API (command 170); "
        "with --reset this performs the bulk profile reset instead of the "
        "legacy matrix/analog resets",
    )
    parser.add_argument(
        "--task-csv",
        metavar="PATH",
        help="Write longitudinal per-task profile rows to CSV "
        "(requires --profile)",
    )
    args = parser.parse_args()

    if not args.duration >= 0:
        parser.error("--duration must be >= 0")
    if not args.interval > 0:
        parser.error("--interval must be > 0")
    if args.max_gap is None:
        args.max_gap = max(3.0 * args.interval, 5.0)
    elif not args.max_gap > 0:
        parser.error("--max-gap must be > 0")
    if getattr(args, "task_csv", None) and not getattr(args, "profile", False):
        parser.error("--task-csv requires --profile")
    if getattr(args, "profile", False) and (
        args.bootloader or args.diagnostic_mode
    ):
        parser.error(
            "--profile cannot be combined with --bootloader/--diagnostic-mode"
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

    if getattr(args, "profile", False):
        exit_code = run_profile_mode(device, args)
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
