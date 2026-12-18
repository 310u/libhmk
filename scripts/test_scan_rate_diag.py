#!/usr/bin/env python3

import csv
import io
import os
import struct
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from types import SimpleNamespace
from unittest.mock import Mock, patch

import scan_rate_diag


class ScanRateDiagTest(unittest.TestCase):
    def test_first_scan_snapshot(self):
        data = struct.pack("<B15I3x", 169, 1, 4, 216000000, 1, 8, 32, 1,
                           0, 215, 0x140001, 0, 7, 3, 3, 100001)
        diag = scan_rate_diag.parse_hw_failure(data)
        self.assertEqual(diag["hw_failure_stage"], "first_scan_timeout")
        self.assertEqual(diag["hw_tmr2_overflow"], 1)
        self.assertEqual(diag["hw_adc_trigger_enabled"], 1)
        self.assertEqual(diag["hw_adc_trigger_source"], 2)
        self.assertEqual(diag["hw_dma_remaining"], 7)
        self.assertEqual(diag["hw_dma_complete_count"], 3)
        self.assertEqual(diag["hw_mux_channel"], 3)
        self.assertEqual(diag["hw_first_scan_elapsed_us"], 100001)

    def test_fallback_query_legacy_and_normal(self):
        device = Mock()
        device.write.return_value = 65
        device.read.return_value = bytes([255]) + bytes(63)
        with patch("builtins.print") as output:
            scan_rate_diag.print_hw_failure_if_needed(device, {"adc_start_path": 1})
            device.write.assert_not_called()
            scan_rate_diag.print_hw_failure_if_needed(device, {"adc_start_path": 2})
            self.assertEqual(device.write.call_args.args[0][1], 169)
            output.assert_called_once_with("ADC fallback snapshot unavailable on this firmware")

    def test_reject_invalid_snapshot(self):
        for data in (b"", bytes(64), bytes([169, 2]) + bytes(62)):
            with self.assertRaises(RuntimeError):
                scan_rate_diag.parse_hw_failure(data)

    def test_duration_reads_health_and_excludes_fallback(self):
        from types import SimpleNamespace

        samples = [self.sample(0, 100, 50), self.sample(1, 32100, 16050)]
        cli = SimpleNamespace(vid=None, pid=None, bootloader=False,
                              diagnostic_mode=None, reset=False, duration=1,
                              interval=1, max_gap=None, csv="run.csv", histograms=False,
                              profile=False, task_csv=None)
        info = dict(manufacturer_string="test", product_string="test",
                    vendor_id=1, product_id=1, path="mock")
        events = []

        def health(device, label):
            events.append(label)
            return dict(adc_start_path=1 if label == "before" else 2,
                        hw_fallback_count=int(label == "after"), dma_error_count=0)

        def collect(*args):
            events.append("samples")
            return samples

        with (
            patch.dict("sys.modules", {"hid": object()}),
            patch("argparse.ArgumentParser.parse_args", return_value=cli),
            patch.object(scan_rate_diag, "open_device", return_value=(None, info)),
            patch.object(scan_rate_diag, "read_scan_health", side_effect=health),
            patch.object(scan_rate_diag, "collect_matrix_samples", side_effect=collect),
            patch.object(scan_rate_diag, "write_csv") as save,
            patch.object(scan_rate_diag, "print_scan_summary") as report,
            patch("builtins.print"),
        ):
            scan_rate_diag.main()
        self.assertEqual(events, ["before", "samples", "after"])
        self.assertEqual(save.call_args.args[2][0]["invalid_reason"], "hardware_fallback")
        self.assertEqual(report.call_args.args[0]["valid_windows"], 0)

    def test_scan_health_routes_and_errors(self):
        check = scan_rate_diag.scan_health_issue
        hw = dict(adc_start_path=1, hw_fallback_count=0, dma_error_count=0)
        sw = dict(hw, adc_start_path=0)
        fallback = dict(hw, adc_start_path=2, hw_fallback_count=1)
        for route in (sw, hw):
            self.assertIsNone(check(route, route))
        self.assertEqual(check(fallback, fallback), "hardware_fallback")
        self.assertEqual(check(hw, sw), "adc_path_changed")
        self.assertEqual(check(hw, dict(hw, dma_error_count=1)), "dma_error_count_changed")

    def sample(
        self,
        timestamp_mid,
        generation,
        matrix_scan_count,
        overload_missed=0,
        divider=1,
        coalesced=0,
        budget_exhausted=0,
    ):
        return {
            "timestamp_mid": timestamp_mid,
            "round_trip_s": 0.001,
            "generation": generation,
            "matrix_scan_count": matrix_scan_count,
            "overload_missed": overload_missed,
            "divider": divider,
            "coalesced": coalesced,
            "budget_exhausted": budget_exhausted,
        }

    def test_uint32_wraparound(self):
        self.assertEqual(scan_rate_diag.uint32_delta(5, 0xFFFFFFFE), 7)

        samples = [
            self.sample(0.0, 0xFFFFFFFE, 0xFFFFFFFE),
            self.sample(1.0, 5, 8),
        ]
        window = scan_rate_diag.compute_windows(samples, 5.0)[0]

        self.assertEqual(window["dG"], 7)
        self.assertEqual(window["dM"], 10)
        self.assertAlmostEqual(window["raw_hz"], 7.0)
        self.assertAlmostEqual(window["actual_hz"], 10.0)
        self.assertTrue(window["valid"])

    def test_zero_denominators_give_none(self):
        zero_dt_samples = [
            self.sample(1.0, 10, 10),
            self.sample(1.0, 20, 20),
        ]
        zero_dt_window = scan_rate_diag.compute_windows(zero_dt_samples, 5.0)[0]
        self.assertIsNone(zero_dt_window["raw_hz"])
        self.assertIsNone(zero_dt_window["actual_hz"])
        self.assertIsNone(zero_dt_window["expected_hz"])
        self.assertFalse(zero_dt_window["valid"])
        self.assertEqual(zero_dt_window["invalid_reason"], "non_positive_dt")

        zero_divider_samples = [
            self.sample(0.0, 10, 10, divider=0),
            self.sample(1.0, 110, 60, divider=0),
        ]
        zero_divider_window = scan_rate_diag.compute_windows(
            zero_divider_samples, 5.0
        )[0]
        self.assertIsNone(zero_divider_window["expected_hz"])
        self.assertAlmostEqual(zero_divider_window["effective_divider"], 2.0)

        zero_count_samples = [
            self.sample(0.0, 10, 10),
            self.sample(1.0, 110, 10),
        ]
        zero_count_window = scan_rate_diag.compute_windows(
            zero_count_samples, 5.0
        )[0]
        self.assertIsNone(zero_count_window["effective_divider"])
        self.assertIsNone(zero_count_window["missed_rate"])

        summary = scan_rate_diag.summarize(
            zero_count_samples,
            [zero_count_window],
        )
        self.assertIsNone(summary["effective_divider"])
        self.assertIsNone(summary["missed_rate"])

    def test_counter_reset_is_discarded(self):
        samples = [
            self.sample(0.0, 0, 0),
            self.sample(1.0, 100, 50),
            self.sample(2.0, 300101, 100),
        ]
        windows = scan_rate_diag.compute_windows(samples, 5.0)

        self.assertTrue(windows[0]["valid"])
        self.assertFalse(windows[1]["valid"])
        self.assertEqual(windows[1]["invalid_reason"], "counter_reset")

        summary = scan_rate_diag.summarize(samples, windows)
        self.assertEqual(summary["valid_windows"], 1)
        self.assertEqual(summary["total_dt"], 1.0)
        self.assertEqual(summary["total_dG"], 100)
        self.assertEqual(summary["total_dM"], 50)

    def test_long_gap_is_discarded(self):
        samples = [
            self.sample(0.0, 0, 0),
            self.sample(1.0, 100, 50),
            self.sample(7.0, 220, 110),
        ]
        windows = scan_rate_diag.compute_windows(samples, 5.0)

        self.assertTrue(windows[0]["valid"])
        self.assertFalse(windows[1]["valid"])
        self.assertEqual(windows[1]["invalid_reason"], "long_gap")

        summary = scan_rate_diag.summarize(samples, windows)
        self.assertEqual(summary["valid_windows"], 1)
        self.assertEqual(summary["total_dt"], 1.0)
        self.assertEqual(summary["total_dG"], 100)
        self.assertEqual(summary["total_dM"], 50)

    def test_totals_are_sum_delta_over_sum_time_not_mean_of_rates(self):
        samples = [
            self.sample(0.0, 0, 0),
            self.sample(1.0, 100, 50),
            self.sample(4.0, 700, 250),
        ]
        windows = scan_rate_diag.compute_windows(samples, 5.0)
        summary = scan_rate_diag.summarize(samples, windows)

        self.assertAlmostEqual(windows[0]["raw_hz"], 100.0)
        self.assertAlmostEqual(windows[1]["raw_hz"], 200.0)
        self.assertAlmostEqual(summary["raw_hz"], 700.0 / 4.0)
        self.assertAlmostEqual(summary["raw_hz"], 175.0)
        self.assertNotAlmostEqual(summary["raw_hz"], 150.0)
        self.assertAlmostEqual(summary["actual_hz"], 250.0 / 4.0)
        self.assertAlmostEqual(summary["expected_hz"], 700.0 / 4.0)
        self.assertAlmostEqual(summary["effective_divider"], 700.0 / 250.0)
        self.assertEqual(summary["total_dt"], 4.0)
        self.assertEqual(summary["total_dG"], 700)
        self.assertEqual(summary["total_dM"], 250)
        self.assertEqual(summary["total_dL"], 0)

    def test_missed_rate_excludes_coalesced_and_budget(self):
        samples = [
            self.sample(0.0, 0, 0, overload_missed=0),
            self.sample(
                1.0,
                100,
                10,
                overload_missed=1,
                coalesced=1000,
                budget_exhausted=500,
            ),
        ]
        windows = scan_rate_diag.compute_windows(samples, 5.0)
        summary = scan_rate_diag.summarize(samples, windows)

        self.assertAlmostEqual(windows[0]["missed_rate"], 1.0 / 11.0)
        self.assertEqual(summary["total_dM"], 10)
        self.assertEqual(summary["total_dL"], 1)
        self.assertAlmostEqual(summary["missed_rate"], 1.0 / 11.0)

    def test_divider_change_is_invalid(self):
        samples = [
            self.sample(0.0, 0, 0, divider=1),
            self.sample(1.0, 100, 50, divider=1),
            self.sample(2.0, 200, 100, divider=2),
        ]
        windows = scan_rate_diag.compute_windows(samples, 5.0)

        self.assertTrue(windows[0]["valid"])
        self.assertFalse(windows[1]["valid"])
        self.assertEqual(windows[1]["invalid_reason"], "divider_changed")
        self.assertAlmostEqual(windows[1]["expected_hz"], 50.0)

        summary = scan_rate_diag.summarize(samples, windows)
        self.assertEqual(summary["valid_windows"], 1)
        self.assertEqual(summary["total_dt"], 1.0)
        self.assertEqual(summary["total_dG"], 100)
        self.assertEqual(summary["total_dM"], 50)

    def test_parse_histogram_response(self):
        payload = struct.pack(
            "<B3x6I",
            3,
            100,
            150,
            200,
            250,
            300,
            216000000,
        )
        response = (bytes([168]) + payload).ljust(64, b"\x00")

        parsed = scan_rate_diag.parse_histogram_response(response)

        self.assertEqual(
            parsed,
            {
                "index": 3,
                "count": 100,
                "median_cycles": 150,
                "p95_cycles": 200,
                "p99_cycles": 250,
                "max_cycles": 300,
                "cpu_hz": 216000000,
            },
        )

    def test_parse_histogram_unknown_returns_none(self):
        response = (bytes([255])).ljust(64, b"\x00")

        self.assertIsNone(scan_rate_diag.parse_histogram_response(response))

    def test_parse_histogram_wrong_command_raises(self):
        response = (bytes([149])).ljust(64, b"\x00")

        with self.assertRaises(RuntimeError):
            scan_rate_diag.parse_histogram_response(response)


PROFILE_CLOCK_HZ = 216_000_000
# Per-task net cycles per window; sums to 150M so that, with 50M IRQ
# cycles in a 216M-cycle window, unclassified time is 16M cycles.
PROFILE_TASK_NET = [10, 20, 15, 50, 5, 1, 4, 3, 10, 8, 2, 2, 15, 4, 1]


def profile_snapshot_bytes(scale=1, snapshot_id=1, reset_id=7, **overrides):
    fields = {
        "elapsed_cycles": scale * PROFILE_CLOCK_HZ,
        "generation": 34000 * scale,
        "matrix_scan_count": 11000 * scale,
        "overload_missed": 6000 * scale,
        "divider": 2,
        "clock_hz": PROFILE_CLOCK_HZ,
        "state_flags": 0b11,
        "reset_id": reset_id,
        "snapshot_id": snapshot_id,
        "irq_outer_cycles": 50_000_000 * scale,
        "dma_total": 274000 * scale,
        "dma_normal": 274000 * scale,
        "dma_error": 0,
        "dma_other": 0,
        "dma_cycles": 40_000_000 * scale,
        "dma_max_cycles": 500,
        "timer_count": 0,
        "timer_cycles": 0,
        "timer_max_cycles": 0,
        "read_fail_count": 0,
        "irq_gt_wall_count": 0,
        "pair_mismatch_count": 0,
        "matrix_calls": 17000 * scale,
        "matrix_executed": 11000 * scale,
        "matrix_pre_schedule": 6000 * scale,
        "matrix_other_return": 0,
        "matrix_resync": 0,
        "matrix_lag0": 5000 * scale,
        "matrix_lag1": 4000 * scale,
        "matrix_lag2": 1500 * scale,
        "matrix_lag3plus": 500 * scale,
        "fast_count": 11000 * scale,
        "fast_wall_cycles": 60_000_000 * scale,
        "fast_irq_cycles": 10_000_000 * scale,
        "fast_max_wall_cycles": 8000,
        "fast_max_net_cycles": 7000,
        "gap_count": 10999 * scale,
        "gap_cycles": 100_000_000 * scale,
        "gap_irq_cycles": 30_000_000 * scale,
        "gap_max_cycles": 20000,
        "period_count": 10999 * scale,
        "period_cycles": 210_000_000 * scale,
        "period_max_cycles": 30000,
        "period_gt_62p5_count": 9000 * scale,
        "period_gt_125_count": 1000 * scale,
        "period_gt_250_count": 10 * scale,
        "gap_gt_62p5_count": 8000 * scale,
        "gap_gt_125_count": 500 * scale,
        "gap_gt_250_count": 5 * scale,
        "budget_breaks_total": 105 * scale,
        "diagnostic_mode_active": 0,
        "main_loop_count": 20000 * scale,
        "adc_start_path": 1,
        "hw_fallback_count": 0,
        "analog_dma_error_count": 0,
        "threshold_62p5_cycles": 13500,
        "ambiguous_wrap_count": 0,
        "reserved": 0,
    }
    fields.update(overrides)
    layout = [
        ("elapsed_cycles", 0, "Q"), ("generation", 8, "I"),
        ("matrix_scan_count", 12, "I"), ("overload_missed", 16, "I"),
        ("divider", 20, "I"), ("clock_hz", 24, "I"),
        ("state_flags", 28, "I"), ("reset_id", 32, "I"),
        ("snapshot_id", 36, "I"), ("irq_outer_cycles", 40, "Q"),
        ("dma_total", 48, "I"), ("dma_normal", 52, "I"),
        ("dma_error", 56, "I"), ("dma_other", 60, "I"),
        ("dma_cycles", 64, "Q"), ("dma_max_cycles", 72, "I"),
        ("timer_count", 76, "I"), ("timer_cycles", 80, "Q"),
        ("timer_max_cycles", 88, "I"), ("read_fail_count", 92, "I"),
        ("irq_gt_wall_count", 96, "I"), ("pair_mismatch_count", 100, "I"),
        ("matrix_calls", 104, "I"), ("matrix_executed", 108, "I"),
        ("matrix_pre_schedule", 112, "I"), ("matrix_other_return", 116, "I"),
        ("matrix_resync", 120, "I"), ("matrix_lag0", 124, "I"),
        ("matrix_lag1", 128, "I"), ("matrix_lag2", 132, "I"),
        ("matrix_lag3plus", 136, "I"), ("fast_count", 140, "I"),
        ("fast_wall_cycles", 144, "Q"), ("fast_irq_cycles", 152, "Q"),
        ("fast_max_wall_cycles", 160, "I"), ("fast_max_net_cycles", 164, "I"),
        ("gap_count", 168, "I"), ("gap_cycles", 172, "Q"),
        ("gap_irq_cycles", 180, "Q"), ("gap_max_cycles", 188, "I"),
        ("period_count", 192, "I"), ("period_cycles", 196, "Q"),
        ("period_max_cycles", 204, "I"), ("period_gt_62p5_count", 208, "I"),
        ("period_gt_125_count", 212, "I"), ("period_gt_250_count", 216, "I"),
        ("gap_gt_62p5_count", 220, "I"), ("gap_gt_125_count", 224, "I"),
        ("gap_gt_250_count", 228, "I"), ("budget_breaks_total", 232, "I"),
        ("diagnostic_mode_active", 236, "I"), ("main_loop_count", 240, "Q"),
        ("adc_start_path", 248, "I"), ("hw_fallback_count", 252, "I"),
        ("analog_dma_error_count", 256, "I"),
        ("threshold_62p5_cycles", 260, "I"),
        ("ambiguous_wrap_count", 264, "I"), ("reserved", 268, "I"),
    ]
    data = bytearray(1112)
    for name, offset, fmt in layout:
        struct.pack_into("<" + fmt, data, offset, fields[name])
    for task_id, net_millions in enumerate(PROFILE_TASK_NET):
        base = 272 + task_id * 56
        net = net_millions * 1_000_000 * scale
        irq = net // 5
        struct.pack_into("<I", data, base + 0, (100 + task_id * 10) * scale)
        struct.pack_into("<I", data, base + 4, task_id * scale)
        struct.pack_into("<Q", data, base + 8, net + irq)
        struct.pack_into("<Q", data, base + 16, irq)
        struct.pack_into("<I", data, base + 24, 10000 + task_id)
        struct.pack_into("<I", data, base + 28, 9000 + task_id)
        struct.pack_into("<Q", data, base + 32, (1000 + task_id) * scale)
        struct.pack_into("<I", data, base + 40, 100 + task_id)
        struct.pack_into("<I", data, base + 44, task_id * scale)
        struct.pack_into("<I", data, base + 48, scale)
        struct.pack_into("<I", data, base + 52, 0)
    return bytes(data)


def parsed_snapshot(scale=1, snapshot_id=1, host=None, **overrides):
    snapshot = scan_rate_diag.parse_profile_snapshot(
        profile_snapshot_bytes(scale, snapshot_id, **overrides)
    )
    snapshot["host_timestamp_mid"] = host
    return snapshot


def profile_response(op, data=b"", page_index=0, page_count=1,
                     snapshot_id=0, reset_id=7, version=1, data_bytes=None):
    if data_bytes is None:
        data_bytes = len(data)
    header = struct.pack(
        "<BBHHHII", version, op, page_index, page_count, data_bytes,
        snapshot_id, reset_id,
    )
    payload = header + data.ljust(47, b"\x00")[:47]
    return bytes([170]) + payload


def profile_control_response(op, snapshot_id=0, reset_id=7, **overrides):
    values = {
        "features": 0xF,  # supported | snapshot | reset | tasks
        "clock_hz": PROFILE_CLOCK_HZ,
        "state_flags": 0b11,
        "snapshot_bytes": 1112,
        "max_pages": 24,
        "task_count": 15,
        "record_size": 56,
    }
    values.update(overrides)
    data = struct.pack(
        "<IIIIHBB",
        values["features"], values["clock_hz"], values["state_flags"],
        values["snapshot_bytes"], values["max_pages"], values["task_count"],
        values["record_size"],
    )
    return profile_response(op, data, snapshot_id=snapshot_id,
                            reset_id=reset_id)


class FakeProfileDevice:
    """Scripted command-170 device; each commit takes the next snapshot."""

    def __init__(self, snapshots=(), reset_id=7, unsupported=False):
        self.snapshots = list(snapshots)
        self.reset_id = reset_id
        self.unsupported = unsupported
        self.commands = []
        self.ops = []
        self.queue = []
        self.current = None
        self.commit_count = 0
        self.corrupt_commit_index = None
        self.corrupt_page = None
        self.missing_page = None
        self.short_page = None
        self.fail_page_op = False  # firmware answers 255 to page reads
        self.read_mode = None  # None, "timeout" or "short"

    def write(self, report):
        self.commands.append(report[1])
        if self.unsupported:
            self.queue.append(bytes([255]) + bytes(63))
            return len(report)
        payload = report[2:]
        op = payload[0]
        self.ops.append(op)
        if op == 0:
            snapshot_id = (
                struct.unpack_from("<I", self.current, 36)[0]
                if self.current else 0
            )
            self.queue.append(profile_control_response(
                op, snapshot_id=snapshot_id, reset_id=self.reset_id))
        elif op == 1:
            self.reset_id += 1
            self.current = None
            self.queue.append(profile_control_response(
                op, snapshot_id=0, reset_id=self.reset_id))
        elif op == 2:
            index = min(self.commit_count, len(self.snapshots) - 1)
            self.current = self.snapshots[index]
            self.commit_count += 1
            snapshot_id = struct.unpack_from("<I", self.current, 36)[0]
            reset_id = struct.unpack_from("<I", self.current, 32)[0]
            self.queue.append(profile_control_response(
                op, snapshot_id=snapshot_id, reset_id=reset_id))
        elif op == 3:
            if self.fail_page_op:
                self.queue.append(bytes([255]) + bytes(63))
                return len(report)
            page_index, expected_id = struct.unpack_from("<HI", payload, 1)
            snapshot_id = struct.unpack_from("<I", self.current, 36)[0]
            reset_id = struct.unpack_from("<I", self.current, 32)[0]
            assert expected_id == snapshot_id
            header_snapshot_id = snapshot_id
            header_page_index = page_index
            if (
                self.corrupt_commit_index == self.commit_count - 1
                and self.corrupt_page == page_index
            ):
                header_snapshot_id = snapshot_id + 999
            if self.missing_page == page_index:
                header_page_index = page_index + 1
            start = page_index * 47
            data = self.current[start:start + 47]
            data_bytes = len(data)
            if self.short_page == page_index:
                data_bytes = len(data) - 1
                data = data[:data_bytes]
            self.queue.append(profile_response(
                op, data, page_index=header_page_index, page_count=24,
                snapshot_id=header_snapshot_id, reset_id=reset_id,
                data_bytes=data_bytes))
        return len(report)

    def read(self, size, timeout_ms):
        if self.read_mode == "timeout":
            return []
        if self.read_mode == "short":
            return bytes(10)
        return self.queue.pop(0)


class ScanProfileTest(unittest.TestCase):
    def profile_args(self, **overrides):
        args = SimpleNamespace(
            duration=0.02, interval=0.01, reset=False, max_gap=5.0,
            csv=None, task_csv=None, histograms=False, profile=True,
        )
        for name, value in overrides.items():
            setattr(args, name, value)
        return args

    def test_parse_control_and_snapshot(self):
        control = scan_rate_diag.parse_profile_control(
            profile_control_response(0, snapshot_id=42, reset_id=7), 0
        )
        self.assertEqual(control["features"], 0xF)
        self.assertEqual(control["clock_hz"], PROFILE_CLOCK_HZ)
        self.assertEqual(control["snapshot_bytes"], 1112)
        self.assertEqual(control["max_pages"], 24)
        self.assertEqual(control["task_count"], 15)
        self.assertEqual(control["record_size"], 56)
        self.assertEqual(control["snapshot_id"], 42)

        snapshot = parsed_snapshot(scale=2, snapshot_id=42)
        self.assertEqual(snapshot["generation"], 68000)
        self.assertEqual(snapshot["matrix_scan_count"], 22000)
        self.assertEqual(snapshot["divider"], 2)
        self.assertEqual(snapshot["dma_total"], 548000)
        self.assertEqual(len(snapshot["tasks"]), 15)
        self.assertEqual(snapshot["tasks"][0]["task_name"], "main_usb_direct")
        self.assertEqual(snapshot["tasks"][3]["task_name"], "matrix_fast")
        self.assertEqual(snapshot["tasks"][14]["task_name"], "scheduler_other")
        self.assertEqual(snapshot["tasks"][3]["net_cycles"], 100_000_000)

    def test_parse_rejects_bad_version_and_layout(self):
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.parse_profile_header(
                profile_response(0, version=2)
            )
        self.assertEqual(ctx.exception.reason, "unsupported_profile_version")
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.parse_profile_control(
                profile_control_response(0, snapshot_bytes=100), 0
            )
        self.assertEqual(ctx.exception.reason, "unsupported_profile_layout")

    def test_64bit_values_restored(self):
        elapsed = 6_480_000_000 + 123  # 30 s at 216 MHz exceeds 32 bits
        snapshot = parsed_snapshot(
            elapsed_cycles=elapsed,
            irq_outer_cycles=5_000_000_001,
            dma_cycles=4_500_000_002,
            main_loop_count=9_000_000_003,
        )
        self.assertEqual(snapshot["elapsed_cycles"], elapsed)
        self.assertEqual(snapshot["irq_outer_cycles"], 5_000_000_001)
        self.assertEqual(snapshot["dma_cycles"], 4_500_000_002)
        self.assertEqual(snapshot["main_loop_count"], 9_000_000_003)

        # A window crossing the 32-bit cycle boundary still diffs cleanly.
        prev_elapsed = 2**32 - PROFILE_CLOCK_HZ // 2
        previous = parsed_snapshot(
            scale=1, snapshot_id=1, host=0.0, elapsed_cycles=prev_elapsed
        )
        current = parsed_snapshot(
            scale=2, snapshot_id=2, host=1.0,
            elapsed_cycles=prev_elapsed + PROFILE_CLOCK_HZ,
        )
        window = scan_rate_diag.compute_profile_window(previous, current)
        self.assertTrue(window["valid"], window["invalid_reason"])
        self.assertAlmostEqual(window["device_dt"], 1.0)
        self.assertAlmostEqual(window["raw_hz"], 34000.0)

    def test_fetch_snapshot_all_pages(self):
        device = FakeProfileDevice(
            [profile_snapshot_bytes(scale=3, snapshot_id=9)]
        )
        snapshot = scan_rate_diag.fetch_profile_snapshot(device)
        self.assertEqual(snapshot["snapshot_id"], 9)
        self.assertEqual(snapshot["generation"], 102000)
        self.assertEqual(device.ops, [2] + [3] * 24)

    def test_snapshot_id_mixed_pages_excluded(self):
        device = FakeProfileDevice(
            [profile_snapshot_bytes(scale=1, snapshot_id=9)]
        )
        device.corrupt_commit_index = 0
        device.corrupt_page = 5
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.fetch_profile_snapshot(device)
        self.assertEqual(ctx.exception.reason, "snapshot_id_mismatch")

    def test_missing_and_short_pages(self):
        for attribute, reason in (
            ("missing_page", "page_missing"),
            ("short_page", "page_short"),
        ):
            device = FakeProfileDevice(
                [profile_snapshot_bytes(scale=1, snapshot_id=9)]
            )
            setattr(device, attribute, 4)
            with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
                scan_rate_diag.fetch_profile_snapshot(device)
            self.assertEqual(ctx.exception.reason, reason)

    def test_page_read_255_is_window_failure_not_unsupported(self):
        # Firmware answers 255 both for an unknown command and for a page
        # read whose expected snapshot_id no longer matches; only the
        # query-time 255 means "unsupported".
        device = FakeProfileDevice(
            [profile_snapshot_bytes(scale=1, snapshot_id=9)]
        )
        device.fail_page_op = True
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.fetch_profile_snapshot(device)
        self.assertNotIsInstance(
            ctx.exception, scan_rate_diag.ProfileUnsupportedError
        )
        self.assertEqual(ctx.exception.reason, "page_read_failed")

    def test_short_response_and_timeout(self):
        for mode, reason in (("short", "short_response"),
                             ("timeout", "timeout")):
            device = FakeProfileDevice()
            device.read_mode = mode
            with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
                scan_rate_diag.profile_control(device, 0)
            self.assertEqual(ctx.exception.reason, reason)
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.parse_profile_header(bytes(10))
        self.assertEqual(ctx.exception.reason, "short_response")

    def test_unsupported_firmware_255(self):
        device = FakeProfileDevice(unsupported=True)
        with self.assertRaises(scan_rate_diag.ProfileUnsupportedError):
            scan_rate_diag.profile_control(device, 0)

        # run_profile_mode explains, exits nonzero and writes no CSV
        # (unsupported values are never treated as zero).
        with tempfile.TemporaryDirectory() as tmp:
            csv_path = os.path.join(tmp, "profile.csv")
            stderr = io.StringIO()
            with redirect_stdout(io.StringIO()), redirect_stderr(stderr):
                exit_code = scan_rate_diag.run_profile_mode(
                    FakeProfileDevice(unsupported=True),
                    self.profile_args(csv=csv_path),
                )
            self.assertEqual(exit_code, 1)
            self.assertIn("does not support", stderr.getvalue())
            self.assertIn("--profile", stderr.getvalue())
            self.assertFalse(os.path.exists(csv_path))

    def test_legacy_mode_never_sends_170(self):
        matrix = (bytes([149]) + struct.pack(
            "<15IHB", *([1000] * 15), 17000, 0)).ljust(64, b"\x00")
        analog = (bytes([151]) + struct.pack(
            "<2H14I", 1, 8, *([0] * 14))).ljust(64, b"\x00")
        sent = []

        def fake_send(device, command_id, payload=b""):
            sent.append(command_id)
            return matrix if command_id == 149 else analog

        cli = SimpleNamespace(
            vid=None, pid=None, bootloader=False, diagnostic_mode=None,
            reset=False, duration=0, interval=1, max_gap=None, csv=None,
            histograms=False, profile=False, task_csv=None,
        )
        info = dict(manufacturer_string="test", product_string="test",
                    vendor_id=1, product_id=1, path="mock")
        with (
            patch.dict("sys.modules", {"hid": object()}),
            patch("argparse.ArgumentParser.parse_args", return_value=cli),
            patch.object(scan_rate_diag, "open_device",
                         return_value=(None, info)),
            patch.object(scan_rate_diag, "send_command_and_read_response",
                         side_effect=fake_send),
            patch("builtins.print"),
        ):
            scan_rate_diag.main()
        self.assertEqual(sent, [149, 151])

    def test_valid_window_and_summary_device_time(self):
        snapshots = [
            parsed_snapshot(scale=1, snapshot_id=1, host=0.0),
            parsed_snapshot(scale=2, snapshot_id=2, host=1.02),
            parsed_snapshot(scale=3, snapshot_id=3, host=2.04),
        ]
        windows = scan_rate_diag.compute_profile_windows(snapshots)
        window = windows[0]
        self.assertTrue(window["valid"], window["invalid_reason"])
        self.assertAlmostEqual(window["device_dt"], 1.0)
        self.assertAlmostEqual(window["host_dt"], 1.02)
        self.assertAlmostEqual(window["raw_hz"], 34000.0)
        self.assertAlmostEqual(window["actual_hz"], 11000.0)
        self.assertAlmostEqual(window["expected_hz"], 17000.0)
        self.assertAlmostEqual(window["raw_hz_host"], 34000 / 1.02)
        self.assertAlmostEqual(window["missed_rate"], 6000 / 17000)
        self.assertEqual(window["dma_irq_count"], 274000)
        self.assertAlmostEqual(window["dma_pct"], 100 * 40 / 216)
        self.assertEqual(window["fast_net_cycles"], 50_000_000)
        self.assertEqual(window["gap_cycles"], 100_000_000)
        self.assertEqual(window["gap_irq_cycles"], 30_000_000)
        self.assertAlmostEqual(window["unclassified_pct"], 100 * 16 / 216)
        self.assertEqual(window["budget_breaks"], 105)
        self.assertEqual(window["period_gt_62p5_count"], 9000)
        self.assertIsNone(window["exclude_reason"])

        summary = scan_rate_diag.summarize_profile(windows)
        self.assertEqual(summary["valid_windows"], 2)
        self.assertAlmostEqual(summary["total_device_dt"], 2.0)
        self.assertAlmostEqual(summary["total_host_dt"], 2.04)
        self.assertAlmostEqual(summary["raw_hz"], 34000.0)
        self.assertAlmostEqual(summary["actual_hz"], 11000.0)
        self.assertAlmostEqual(summary["expected_hz"], 17000.0)
        self.assertAlmostEqual(summary["dma_pct"], 100 * 40 / 216)
        self.assertAlmostEqual(summary["unclassified_pct"], 100 * 16 / 216)

    def test_window_exclusion_reasons(self):
        previous = parsed_snapshot(scale=1, snapshot_id=1, host=0.0)
        cases = [
            ("reset_id_changed", dict(reset_id=8)),
            ("clock_hz_changed", dict(clock_hz=200_000_000)),
            ("divider_changed", dict(divider=4)),
            ("hw_fallback", dict(adc_start_path=2, hw_fallback_count=1)),
            ("dma_error", dict(dma_error=1, dma_normal=274000 * 2 - 1)),
            ("dma_other", dict(dma_other=1, dma_normal=274000 * 2 - 1)),
            ("generation_resync", dict(matrix_resync=1)),
            ("counter_regression", dict(generation=100)),
            ("elapsed_non_monotonic",
             dict(elapsed_cycles=PROFILE_CLOCK_HZ)),
            ("snapshot_id_duplicate", dict()),
            ("unclassified_negative",
             dict(irq_outer_cycles=50_000_000 + 300_000_000)),
            ("clock_anomaly", dict(irq_gt_wall_count=1)),
        ]
        for reason, overrides in cases:
            with self.subTest(reason=reason):
                snapshot_id = 1 if reason == "snapshot_id_duplicate" else 2
                current = parsed_snapshot(
                    scale=2, snapshot_id=snapshot_id, host=1.0, **overrides
                )
                window = scan_rate_diag.compute_profile_window(
                    previous, current
                )
                self.assertFalse(window["valid"])
                self.assertIn(reason, window["reasons"])
                self.assertEqual(window["exclude_reason"],
                                 window["invalid_reason"])

    def test_summary_zero_denominators(self):
        summary = scan_rate_diag.summarize_profile([])
        self.assertEqual(summary["valid_windows"], 0)
        self.assertIsNone(summary["raw_hz"])
        self.assertIsNone(summary["dma_pct"])
        self.assertIsNone(summary["missed_rate"])

        previous = parsed_snapshot(scale=1, snapshot_id=1, host=0.0,
                                   divider=0)
        current = parsed_snapshot(scale=2, snapshot_id=2, host=1.0,
                                  divider=0)
        window = scan_rate_diag.compute_profile_window(previous, current)
        self.assertIsNone(window["expected_hz"])
        self.assertIsNone(
            scan_rate_diag.summarize_profile([window])["expected_hz"]
        )

    def test_all_windows_invalid_is_failure(self):
        snapshots = [
            profile_snapshot_bytes(scale=1, snapshot_id=1),
            profile_snapshot_bytes(scale=2, snapshot_id=2, dma_error=1,
                                   dma_normal=274000 * 2 - 1),
            profile_snapshot_bytes(scale=3, snapshot_id=3, dma_error=2,
                                   dma_normal=274000 * 3 - 2),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            csv_path = os.path.join(tmp, "profile.csv")
            task_path = os.path.join(tmp, "tasks.csv")
            stderr = io.StringIO()
            with redirect_stdout(io.StringIO()), redirect_stderr(stderr):
                exit_code = scan_rate_diag.run_profile_mode(
                    FakeProfileDevice(snapshots),
                    self.profile_args(csv=csv_path, task_csv=task_path),
                )
            self.assertEqual(exit_code, 1)
            self.assertIn("all profile windows were excluded",
                          stderr.getvalue())
            with open(csv_path, newline="") as f:
                rows = list(csv.DictReader(f))
            self.assertEqual([row["valid"] for row in rows[1:]], ["0", "0"])
            self.assertIn("dma_error", rows[1]["exclude_reason"])
            self.assertEqual(rows[1]["exclude_reason"],
                             rows[1]["invalid_reason"])
            with open(task_path, newline="") as f:
                task_rows = list(csv.DictReader(f))
            self.assertEqual(len(task_rows), 30)

    def test_reset_flow_uses_bulk_reset_and_baseline(self):
        snapshots = [
            profile_snapshot_bytes(scale=1, snapshot_id=10, reset_id=8),
            profile_snapshot_bytes(scale=2, snapshot_id=11, reset_id=8),
        ]
        device = FakeProfileDevice(snapshots, reset_id=7)
        with redirect_stdout(io.StringIO()):
            samples, windows = scan_rate_diag.collect_profile_samples(
                device, duration=0.01, interval=0.01, reset=True,
                max_gap=5.0,
            )
        # query, bulk reset, baseline commit+pages, window commit+pages.
        self.assertEqual(device.ops, [0, 1] + [2] + [3] * 24 + [2] + [3] * 24)
        self.assertEqual(set(device.commands), {170})
        self.assertEqual(samples[0]["profile"]["reset_id"], 8)
        self.assertEqual(len(windows), 1)
        self.assertTrue(windows[0]["valid"], windows[0]["invalid_reason"])

    def test_failed_window_rebaselines(self):
        snapshots = [
            profile_snapshot_bytes(scale=1, snapshot_id=1),
            profile_snapshot_bytes(scale=2, snapshot_id=2),
            profile_snapshot_bytes(scale=3, snapshot_id=3),
            profile_snapshot_bytes(scale=4, snapshot_id=4),
        ]
        device = FakeProfileDevice(snapshots)
        device.corrupt_commit_index = 1  # first window fetch
        device.corrupt_page = 0
        with redirect_stdout(io.StringIO()):
            samples, windows = scan_rate_diag.collect_profile_samples(
                device, duration=0.03, interval=0.01, reset=False,
                max_gap=5.0,
            )
        self.assertEqual(len(samples), 4)
        self.assertEqual([w["window_id"] for w in windows], [1, 3])
        self.assertFalse(windows[0]["valid"])
        self.assertEqual(windows[0]["exclude_reason"],
                         "snapshot_id_mismatch")
        self.assertTrue(windows[1]["valid"], windows[1]["invalid_reason"])
        # The failed row has unknown values, not zeros.
        self.assertIsNone(samples[1]["generation"])
        self.assertIsNone(samples[1]["profile"])

    def test_baseline_retries_until_valid(self):
        snapshots = [
            profile_snapshot_bytes(scale=1, snapshot_id=1, state_flags=0b10),
            profile_snapshot_bytes(scale=1, snapshot_id=2),
        ]
        device = FakeProfileDevice(snapshots)
        baseline = scan_rate_diag.fetch_profile_baseline(device)
        self.assertEqual(baseline["snapshot_id"], 2)

    def test_profile_single_snapshot(self):
        device = FakeProfileDevice(
            [profile_snapshot_bytes(scale=1, snapshot_id=5)]
        )
        with tempfile.TemporaryDirectory() as tmp:
            task_path = os.path.join(tmp, "tasks.csv")
            with redirect_stdout(io.StringIO()):
                exit_code = scan_rate_diag.run_profile_mode(
                    device,
                    self.profile_args(duration=0, task_csv=task_path),
                )
            with open(task_path, newline="") as f:
                task_rows = list(csv.DictReader(f))
        self.assertEqual(exit_code, 0)
        self.assertEqual(device.ops, [0, 2] + [3] * 24)
        self.assertEqual(len(task_rows), 15)
        self.assertEqual(task_rows[3]["window_id"], "0")
        self.assertEqual(task_rows[3]["calls"], "")
        self.assertEqual(task_rows[3]["calls_since_reset"], "130")
        self.assertEqual(task_rows[3]["net_cycles_since_reset"], "50000000")

    def test_csv_column_compatibility(self):
        legacy_sample = {
            "timestamp_mid": 0.0, "round_trip_s": 0.001,
            "generation": 100, "matrix_scan_count": 50,
            "overload_missed": 0, "divider": 2,
        }
        legacy_sample2 = dict(legacy_sample, timestamp_mid=1.0,
                              generation=34100, matrix_scan_count=11050)
        windows = scan_rate_diag.compute_windows(
            [legacy_sample, legacy_sample2], 5.0
        )
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "legacy.csv")
            scan_rate_diag.write_csv(
                path, [legacy_sample, legacy_sample2], windows
            )
            with open(path, newline="") as f:
                rows = list(csv.reader(f))
        header = rows[0]
        legacy_columns = list(scan_rate_diag.CSV_COLUMNS)
        self.assertEqual(header[:len(legacy_columns)], legacy_columns)
        self.assertEqual(
            header[len(legacy_columns):],
            list(scan_rate_diag.PROFILE_CSV_COLUMNS),
        )
        # Profile columns stay blank in legacy mode.
        self.assertEqual(rows[1][len(legacy_columns):],
                         [""] * len(scan_rate_diag.PROFILE_CSV_COLUMNS))
        self.assertEqual(rows[2][len(legacy_columns):],
                         [""] * len(scan_rate_diag.PROFILE_CSV_COLUMNS))

    def test_profile_csv_and_task_csv(self):
        previous = parsed_snapshot(scale=1, snapshot_id=1, host=0.0)
        current = parsed_snapshot(scale=2, snapshot_id=2, host=1.0)
        window = scan_rate_diag.compute_profile_window(previous, current)
        samples = [
            scan_rate_diag.make_profile_sample(previous),
            scan_rate_diag.make_profile_sample(current, window=window),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            csv_path = os.path.join(tmp, "profile.csv")
            task_path = os.path.join(tmp, "tasks.csv")
            scan_rate_diag.write_csv(csv_path, samples, [window])
            scan_rate_diag.write_task_csv(task_path, [window])
            with open(csv_path, newline="") as f:
                rows = list(csv.DictReader(f))
            with open(task_path, newline="") as f:
                task_rows = list(csv.DictReader(f))

        self.assertEqual(rows[0]["reset_id"], "7")
        self.assertEqual(rows[0]["snapshot_id"], "1")
        self.assertEqual(rows[0]["dma_irq_count"], "")  # baseline: no diff
        self.assertEqual(rows[1]["snapshot_id"], "2")
        self.assertEqual(rows[1]["elapsed_cycles"],
                         str(2 * PROFILE_CLOCK_HZ))
        self.assertEqual(rows[1]["clock_hz"], str(PROFILE_CLOCK_HZ))
        self.assertEqual(rows[1]["dma_irq_count"], "274000")
        self.assertAlmostEqual(float(rows[1]["dma_pct"]), 100 * 40 / 216)
        self.assertEqual(rows[1]["fast_count"], "11000")
        self.assertEqual(rows[1]["fast_net_cycles"], "50000000")
        self.assertEqual(rows[1]["gap_cycles"], "100000000")
        self.assertEqual(rows[1]["period_gt_62p5_count"], "9000")
        self.assertEqual(rows[1]["budget_breaks"], "105")
        self.assertAlmostEqual(float(rows[1]["unclassified_pct"]),
                               100 * 16 / 216)
        self.assertEqual(rows[1]["valid"], "1")
        self.assertEqual(rows[1]["exclude_reason"], "")
        self.assertEqual(rows[1]["invalid_reason"], "")

        self.assertEqual(len(task_rows), 15)
        self.assertEqual(list(task_rows[0].keys()),
                         list(scan_rate_diag.TASK_CSV_COLUMNS))
        fast = task_rows[3]
        self.assertEqual(fast["window_id"], "1")
        self.assertEqual(fast["task_id"], "3")
        self.assertEqual(fast["task_name"], "matrix_fast")
        self.assertEqual(fast["calls"], "130")
        self.assertEqual(fast["calls_since_reset"], "260")
        self.assertEqual(fast["net_cycles_window"], "50000000")
        self.assertEqual(fast["net_cycles_since_reset"], "100000000")
        # Maximum values are since-reset, never window-subtracted.
        self.assertEqual(fast["max_wall_cycles_since_reset"], "10003")
        self.assertEqual(fast["max_net_cycles_since_reset"], "9003")
        self.assertEqual(fast["delay_total_us_window"], "1003")
        self.assertEqual(fast["delay_max_us_since_reset"], "103")
        self.assertEqual(fast["delay_ge_period_count"], "3")
        self.assertEqual(fast["matrix_deadline_crossed_count"], "1")
        self.assertEqual(fast["budget_break_count"], "3")


if __name__ == "__main__":
    unittest.main()
