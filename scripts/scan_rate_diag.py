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
COMMAND_UNKNOWN = 255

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


def _csv_cell(value):
    if value is None:
        return ""
    if isinstance(value, bool):
        return "1" if value else "0"
    return value


def write_csv(path: str, samples: list[dict], windows: list[dict]):
    with open(path, "w", encoding="utf-8", newline="") as csv_file:
        writer = csv.writer(csv_file)
        writer.writerow(CSV_COLUMNS)
        if not samples:
            return

        first_timestamp = samples[0]["timestamp_mid"]
        for index, sample in enumerate(samples):
            row = [
                index,
                sample["timestamp_mid"] - first_timestamp,
                sample["round_trip_s"] * 1000.0,
                sample["generation"],
                sample["matrix_scan_count"],
                sample["overload_missed"],
                sample["divider"],
            ]
            if index == 0:
                row.extend([""] * 11)
            else:
                window = windows[index - 1]
                row.extend(
                    [
                        window["dt"],
                        window["dG"],
                        window["dM"],
                        window["dL"],
                        window["raw_hz"],
                        window["actual_hz"],
                        window["expected_hz"],
                        window["effective_divider"],
                        window["missed_rate"],
                        window["valid"],
                        window["invalid_reason"],
                    ]
                )
            writer.writerow([_csv_cell(value) for value in row])


def print_scan_summary(summary: dict):
    print("=== Scan Rate Summary ===")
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
    args = parser.parse_args()

    if not args.duration >= 0:
        parser.error("--duration must be >= 0")
    if not args.interval > 0:
        parser.error("--interval must be > 0")
    if args.max_gap is None:
        args.max_gap = max(3.0 * args.interval, 5.0)
    elif not args.max_gap > 0:
        parser.error("--max-gap must be > 0")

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
    main()
