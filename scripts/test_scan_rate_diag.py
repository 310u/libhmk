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
        appended = (
            list(scan_rate_diag.PROFILE_CSV_COLUMNS)
            + list(scan_rate_diag.LITE_CSV_COLUMNS)
            + list(scan_rate_diag.MUX_CSV_COLUMNS)
        )
        self.assertEqual(header[len(legacy_columns):], appended)
        # Profile, lite and mux columns stay blank in legacy mode.
        self.assertEqual(rows[1][len(legacy_columns):],
                         [""] * len(appended))
        self.assertEqual(rows[2][len(legacy_columns):],
                         [""] * len(appended))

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
        # Lite append columns stay blank in profile task rows.
        self.assertEqual(fast["sample_count_window"], "")
        self.assertEqual(fast["mean_wall_cycles_sample"], "")
        self.assertEqual(fast["measured"], "")
        # Lite CSV columns stay blank in profile rows.
        self.assertEqual(rows[1]["lite_build_mode"], "")
        self.assertEqual(rows[1]["dma_body_pct_est"], "")


LITE_CLOCK_HZ = 216_000_000


def lite_snapshot_bytes(scale=1, snapshot_id=1, reset_id=7, **overrides):
    # One scale unit is a 1 s window: elapsed 216M cycles, dG 32000,
    # DMA sampled mean 500 cycles (508 samples/step), fast mean
    # 5000 cycles.  scale=0 is a just-reset baseline.
    fields = {
        "cycle": scale * LITE_CLOCK_HZ,
        "generation": 32000 * scale,
        "matrix_scan_count": 16000 * scale,
        "overload_missed": 0,
        "divider": 2,
        "clock_hz": LITE_CLOCK_HZ,
        "state_flags": 0b11,
        "reset_id": reset_id,
        "snapshot_id": snapshot_id,
        "adc_start_path": 1,
        "hw_fallback_count": 0,
        "analog_dma_error_count": 0,
        "read_width_cycles": 100,
        "diagnostic_mode": 0,
        "dma_sample_count": 4064 * scale,
        "dma_sample_cycles_sum": 2_032_000 * scale,
        "dma_sample_max_since_reset": 600,
        "dma_anomaly_count": 0,
        "fast_sample_count": 1000 * scale,
        "fast_duration_cycles_sum": 5_000_000 * scale,
        "fast_duration_max_since_reset": 8000,
        "fast_pair_count": 999 * scale,
        "fast_period_cycles_sum": 13_500_000 * scale,
        "fast_period_max_since_reset": 30000,
        "fast_gap_cycles_sum": 8_500_000 * scale,
        "fast_gap_max_since_reset": 20000,
        "fast_period_gt_62p5_count": 250 * scale,
    }
    step_counts = overrides.pop(
        "dma_step_sample_counts", [508 * scale] * 8
    )
    step_sums = overrides.pop(
        "dma_step_sample_cycles_sums", [254_000 * scale] * 8
    )
    task_overrides = overrides.pop("task_overrides", {})
    fields.update(overrides)
    layout = [
        ("cycle", 0), ("generation", 4), ("matrix_scan_count", 8),
        ("overload_missed", 12), ("divider", 16), ("clock_hz", 20),
        ("state_flags", 24), ("reset_id", 28), ("snapshot_id", 32),
        ("adc_start_path", 36), ("hw_fallback_count", 40),
        ("analog_dma_error_count", 44), ("read_width_cycles", 48),
        ("diagnostic_mode", 52), ("dma_sample_count", 56),
        ("dma_sample_cycles_sum", 60), ("dma_sample_max_since_reset", 64),
        ("dma_anomaly_count", 132), ("fast_sample_count", 136),
        ("fast_duration_cycles_sum", 140),
        ("fast_duration_max_since_reset", 144), ("fast_pair_count", 148),
        ("fast_period_cycles_sum", 152),
        ("fast_period_max_since_reset", 156), ("fast_gap_cycles_sum", 160),
        ("fast_gap_max_since_reset", 164),
        ("fast_period_gt_62p5_count", 168),
    ]
    data = bytearray(364)
    for name, offset in layout:
        struct.pack_into("<I", data, offset, fields[name] & 0xFFFFFFFF)
    for step in range(8):
        struct.pack_into("<I", data, 68 + 4 * step,
                         step_counts[step] & 0xFFFFFFFF)
        struct.pack_into("<I", data, 100 + 4 * step,
                         step_sums[step] & 0xFFFFFFFF)
    for task_id in range(8):
        base = 172 + task_id * 24
        task = {
            "calls": (100 + task_id * 10) * scale,
            "sample_count": 50 * scale,
            "sample_cycles_sum": 50_000 * scale,
            "sample_max_since_reset": 2000 + task_id,
            "budget_breaks": task_id * scale,
            "flags": 1,
        }
        task.update(task_overrides.get(task_id, {}))
        for offset, name in enumerate(
            ("calls", "sample_count", "sample_cycles_sum",
             "sample_max_since_reset", "budget_breaks", "flags")
        ):
            struct.pack_into("<I", data, base + 4 * offset,
                             task[name] & 0xFFFFFFFF)
    return bytes(data)


def parsed_lite_snapshot(scale=1, snapshot_id=1, host=None, build_mode=3,
                         **overrides):
    snapshot = scan_rate_diag.parse_lite_snapshot(
        lite_snapshot_bytes(scale, snapshot_id, **overrides)
    )
    snapshot["host_timestamp_mid"] = host
    snapshot["build_mode"] = build_mode
    return snapshot


def lite_response(op, data=b"", page_index=0, page_count=1,
                  snapshot_id=0, reset_id=7, version=1, data_bytes=None):
    if data_bytes is None:
        data_bytes = len(data)
    header = struct.pack(
        "<BBHHHII", version, op, page_index, page_count, data_bytes,
        snapshot_id, reset_id,
    )
    payload = header + data.ljust(47, b"\x00")[:47]
    return bytes([171]) + payload


def lite_control_response(op, snapshot_id=0, reset_id=7, **overrides):
    values = {
        "features": 0x3F,  # supported|snapshot|reset|tasks|irq|fg
        "clock_hz": LITE_CLOCK_HZ,
        "state_flags": 0b11,
        "snapshot_bytes": 364,
        "max_pages": 8,
        "task_count": 8,
        "record_size": 24,
        "build_mode": 3,
        "dma_stride": 63,
        "fg_stride": 16,
    }
    values.update(overrides)
    data = struct.pack(
        "<IIIIHBBBBBB",
        values["features"], values["clock_hz"], values["state_flags"],
        values["snapshot_bytes"], values["max_pages"], values["task_count"],
        values["record_size"], values["build_mode"], values["dma_stride"],
        values["fg_stride"], 0,
    )
    return lite_response(op, data, snapshot_id=snapshot_id,
                         reset_id=reset_id)


class FakeLiteDevice:
    """Scripted command-171 device; each commit takes the next snapshot."""

    def __init__(self, snapshots=(), reset_id=7, unsupported=False,
                 build_mode=3):
        self.snapshots = list(snapshots)
        self.reset_id = reset_id
        self.unsupported = unsupported
        self.build_mode = build_mode
        self.commands = []
        self.ops = []
        self.queue = []
        self.current = None
        self.commit_count = 0
        self.corrupt_commit_index = None
        self.corrupt_page = None
        self.missing_page = None
        self.short_page = None
        self.fail_page_op = False
        self.read_mode = None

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
                struct.unpack_from("<I", self.current, 32)[0]
                if self.current else 0
            )
            self.queue.append(lite_control_response(
                op, snapshot_id=snapshot_id, reset_id=self.reset_id,
                build_mode=self.build_mode))
        elif op == 1:
            self.reset_id += 1
            self.current = None
            self.queue.append(lite_control_response(
                op, snapshot_id=0, reset_id=self.reset_id,
                build_mode=self.build_mode))
        elif op == 2:
            index = min(self.commit_count, len(self.snapshots) - 1)
            self.current = self.snapshots[index]
            self.commit_count += 1
            snapshot_id = struct.unpack_from("<I", self.current, 32)[0]
            reset_id = struct.unpack_from("<I", self.current, 28)[0]
            self.queue.append(lite_control_response(
                op, snapshot_id=snapshot_id, reset_id=reset_id,
                build_mode=self.build_mode))
        elif op == 3:
            if self.fail_page_op:
                self.queue.append(bytes([255]) + bytes(63))
                return len(report)
            page_index, expected_id = struct.unpack_from("<HI", payload, 1)
            snapshot_id = struct.unpack_from("<I", self.current, 32)[0]
            reset_id = struct.unpack_from("<I", self.current, 28)[0]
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
            self.queue.append(lite_response(
                op, data, page_index=header_page_index, page_count=8,
                snapshot_id=header_snapshot_id, reset_id=reset_id,
                data_bytes=data_bytes))
        return len(report)

    def read(self, size, timeout_ms):
        if self.read_mode == "timeout":
            return []
        if self.read_mode == "short":
            return bytes(10)
        return self.queue.pop(0)


class ScanLiteTest(unittest.TestCase):
    def test_read_failure_invalidates_both_adjacent_windows(self):
        snapshots = [
            parsed_lite_snapshot(scale=i + 1, snapshot_id=i + 1, host=float(i))
            for i in range(5)
        ]
        for snapshot in snapshots[1:3]:
            snapshot["state_flags"] |= scan_rate_diag.LITE_STATE_READ_FAILED
        for a, b in zip(snapshots[:3], snapshots[1:4]):
            window = scan_rate_diag.compute_lite_window(a, b)
            self.assertFalse(window["valid"])
            self.assertIn("read_failed", window["reasons"])
        self.assertTrue(scan_rate_diag.compute_lite_window(
            snapshots[3], snapshots[4]
        )["valid"])

    def test_failed_baseline_is_retried(self):
        failed = parsed_lite_snapshot()
        failed["state_flags"] |= scan_rate_diag.LITE_STATE_READ_FAILED
        good = parsed_lite_snapshot(snapshot_id=2)
        with patch.object(scan_rate_diag, "fetch_lite_snapshot",
                          side_effect=[failed, good]):
            self.assertIs(scan_rate_diag.fetch_lite_baseline(None), good)

    def lite_args(self, **overrides):
        args = SimpleNamespace(
            duration=0.02, interval=0.01, reset=False, max_gap=None,
            csv=None, task_csv=None, histograms=False, profile=False,
            lite=True,
        )
        for name, value in overrides.items():
            setattr(args, name, value)
        return args

    def test_parse_control_snapshot_and_build_modes(self):
        for build_mode, label in ((1, "I"), (2, "F"), (3, "L")):
            control = scan_rate_diag.parse_lite_control(
                lite_control_response(0, snapshot_id=42, build_mode=build_mode),
                0,
            )
            self.assertEqual(control["build_mode"], build_mode)
            self.assertEqual(
                scan_rate_diag.lite_build_mode_label(build_mode), label
            )
            self.assertIn(
                label,
                scan_rate_diag.lite_build_mode_description(
                    build_mode, control["features"]
                ),
            )
        control = scan_rate_diag.parse_lite_control(
            lite_control_response(0, snapshot_id=42, reset_id=7), 0
        )
        self.assertEqual(control["snapshot_bytes"], 364)
        self.assertEqual(control["max_pages"], 8)
        self.assertEqual(control["task_count"], 8)
        self.assertEqual(control["record_size"], 24)
        self.assertEqual(control["dma_stride"], 63)
        self.assertEqual(control["fg_stride"], 16)

        snapshot = parsed_lite_snapshot(scale=2, snapshot_id=42)
        self.assertEqual(snapshot["cycle"], 2 * LITE_CLOCK_HZ)
        self.assertEqual(snapshot["generation"], 64000)
        self.assertEqual(snapshot["dma_step_sample_counts"], [1016] * 8)
        self.assertEqual(snapshot["dma_step_sample_cycles_sums"],
                         [508_000] * 8)
        self.assertEqual(snapshot["fast_period_gt_62p5_count"], 500)
        self.assertEqual(
            [task["task_name"] for task in snapshot["tasks"]],
            list(scan_rate_diag.LITE_TASK_NAMES),
        )
        self.assertTrue(all(task["measured"] for task in snapshot["tasks"]))

    def test_parse_rejects_bad_version_and_layout(self):
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.parse_lite_header(lite_response(0, version=2))
        self.assertEqual(ctx.exception.reason, "unsupported_lite_version")
        for overrides in (
            {"snapshot_bytes": 360},
            {"build_mode": 9},
            {"dma_stride": 32},
            {"task_count": 15},
            {"record_size": 56},
        ):
            with self.subTest(overrides=overrides):
                with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
                    scan_rate_diag.parse_lite_control(
                        lite_control_response(0, **overrides), 0
                    )
                self.assertEqual(ctx.exception.reason,
                                 "unsupported_lite_layout")

    def test_calculation_example(self):
        # 1 s, elapsed 216,000,000, dG 32,000, DMA mean 500 cycles:
        # completions 256,000, body 59.2593 %.
        previous = parsed_lite_snapshot(scale=1, snapshot_id=1, host=0.0)
        current = parsed_lite_snapshot(scale=2, snapshot_id=2, host=1.0)
        window = scan_rate_diag.compute_lite_window(previous, current)
        self.assertTrue(window["valid"], window["invalid_reason"])
        self.assertEqual(window["d_elapsed_cycles"], 216_000_000)
        self.assertEqual(window["dG"], 32000)
        self.assertEqual(window["dma_completions_est"], 256_000)
        self.assertAlmostEqual(window["dma_mean_sample_cycles"], 500.0)
        self.assertAlmostEqual(window["dma_body_pct_est"], 59.259259,
                               places=5)
        self.assertEqual(window["dma_step_sample_counts"], [508] * 8)
        self.assertAlmostEqual(window["raw_hz"], 32000.0)       # host
        self.assertAlmostEqual(window["actual_hz"], 16000.0)    # host
        self.assertAlmostEqual(window["raw_hz_device"], 32000.0)
        self.assertAlmostEqual(window["actual_hz_device"], 16000.0)
        self.assertAlmostEqual(window["fast_wall_us_sample_mean"],
                               5000 * 1e6 / LITE_CLOCK_HZ)
        self.assertAlmostEqual(window["period_gt_62p5_sample_frac"],
                               250 / 999)
        self.assertIsNone(window["lite_note"])

    def test_cycle_wrap_window(self):
        previous = parsed_lite_snapshot(
            scale=1, snapshot_id=1, host=0.0,
            cycle=2**32 - LITE_CLOCK_HZ // 2,
        )
        current = parsed_lite_snapshot(
            scale=2, snapshot_id=2, host=1.0, cycle=LITE_CLOCK_HZ // 2
        )
        window = scan_rate_diag.compute_lite_window(previous, current)
        self.assertTrue(window["valid"], window["invalid_reason"])
        self.assertEqual(window["d_elapsed_cycles"], LITE_CLOCK_HZ)
        self.assertAlmostEqual(window["dma_body_pct_est"], 59.259259,
                               places=5)

    def test_zero_samples_are_na_not_zero(self):
        previous = parsed_lite_snapshot(scale=0, snapshot_id=1, host=0.0)
        current = parsed_lite_snapshot(
            scale=1, snapshot_id=2, host=1.0,
            dma_sample_count=0, dma_sample_cycles_sum=0,
            dma_step_sample_counts=[0] * 8,
            dma_step_sample_cycles_sums=[0] * 8,
            fast_sample_count=0, fast_duration_cycles_sum=0,
            fast_pair_count=0, fast_period_gt_62p5_count=0,
        )
        window = scan_rate_diag.compute_lite_window(previous, current)
        self.assertTrue(window["valid"], window["invalid_reason"])
        self.assertIsNone(window["dma_mean_sample_cycles"])
        self.assertIsNone(window["dma_body_pct_est"])
        self.assertIsNone(window["fast_wall_us_sample_mean"])
        self.assertIsNone(window["period_gt_62p5_sample_frac"])
        self.assertIn("dma_no_samples", window["lite_note"])
        self.assertIn("fast_no_samples", window["lite_note"])
        summary = scan_rate_diag.summarize_lite([window])
        self.assertIsNone(summary["dma_body_pct_est"])
        self.assertIsNone(summary["fast_wall_us_sample_mean"])

    def test_step_missing_holds_estimate(self):
        previous = parsed_lite_snapshot(scale=0, snapshot_id=1, host=0.0)
        current = parsed_lite_snapshot(
            scale=1, snapshot_id=2, host=1.0,
            dma_sample_count=508 * 7,
            dma_sample_cycles_sum=254_000 * 7,
            dma_step_sample_counts=[508] * 7 + [0],
            dma_step_sample_cycles_sums=[254_000] * 7 + [0],
        )
        window = scan_rate_diag.compute_lite_window(previous, current)
        self.assertTrue(window["valid"], window["invalid_reason"])
        self.assertIsNone(window["dma_mean_sample_cycles"])
        self.assertIsNone(window["dma_body_pct_est"])
        self.assertIn("dma_step_missing:7", window["lite_note"])

    def test_step_skew_uses_equal_weight_mean(self):
        previous = parsed_lite_snapshot(scale=0, snapshot_id=1, host=0.0)
        step_counts = [800] + [100] * 7
        step_sums = [80_000] + [20_000] * 7  # step means 100, 200 x7
        current = parsed_lite_snapshot(
            scale=1, snapshot_id=2, host=1.0,
            dma_sample_count=sum(step_counts),
            dma_sample_cycles_sum=sum(step_sums),
            dma_step_sample_counts=step_counts,
            dma_step_sample_cycles_sums=step_sums,
        )
        window = scan_rate_diag.compute_lite_window(previous, current)
        self.assertTrue(window["valid"], window["invalid_reason"])
        # Equal-weight mean, not the pooled 220000/1500 = 146.67.
        self.assertAlmostEqual(window["dma_mean_sample_cycles"], 187.5)
        self.assertIn("dma_step_weighted", window["lite_note"])

    def test_fetch_pages_missing_corrupt_short(self):
        device = FakeLiteDevice([lite_snapshot_bytes(scale=3, snapshot_id=9)])
        snapshot = scan_rate_diag.fetch_lite_snapshot(device)
        self.assertEqual(snapshot["snapshot_id"], 9)
        self.assertEqual(snapshot["build_mode"], 3)
        self.assertEqual(device.ops, [2] + [3] * 8)
        self.assertEqual(set(device.commands), {171})

        for attribute, reason in (
            ("missing_page", "page_missing"),
            ("short_page", "page_short"),
        ):
            device = FakeLiteDevice(
                [lite_snapshot_bytes(scale=1, snapshot_id=9)]
            )
            setattr(device, attribute, 4)
            with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
                scan_rate_diag.fetch_lite_snapshot(device)
            self.assertEqual(ctx.exception.reason, reason)

        device = FakeLiteDevice([lite_snapshot_bytes(scale=1, snapshot_id=9)])
        device.corrupt_commit_index = 0
        device.corrupt_page = 5
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.fetch_lite_snapshot(device)
        self.assertEqual(ctx.exception.reason, "snapshot_id_mismatch")

    def test_snapshot_regression_long_gap_elapsed_ambiguous(self):
        previous = parsed_lite_snapshot(scale=1, snapshot_id=5, host=0.0)
        old = parsed_lite_snapshot(scale=2, snapshot_id=4, host=1.0)
        window = scan_rate_diag.compute_lite_window(previous, old)
        self.assertFalse(window["valid"])
        self.assertIn("snapshot_id_regression", window["reasons"])

        duplicate = parsed_lite_snapshot(scale=2, snapshot_id=5, host=1.0)
        window = scan_rate_diag.compute_lite_window(previous, duplicate)
        self.assertIn("snapshot_id_duplicate", window["reasons"])

        # Host interval over 15 s is a long dropout; 10 s is not.
        current = parsed_lite_snapshot(scale=2, snapshot_id=6, host=16.0)
        window = scan_rate_diag.compute_lite_window(previous, current)
        self.assertFalse(window["valid"])
        self.assertIn("long_gap", window["reasons"])
        current = parsed_lite_snapshot(scale=2, snapshot_id=6, host=10.0)
        window = scan_rate_diag.compute_lite_window(previous, current)
        self.assertTrue(window["valid"], window["invalid_reason"])

        current = parsed_lite_snapshot(
            scale=2, snapshot_id=6, host=1.0,
            cycle=LITE_CLOCK_HZ + 2**31,
        )
        window = scan_rate_diag.compute_lite_window(previous, current)
        self.assertFalse(window["valid"])
        self.assertIn("elapsed_ambiguous", window["reasons"])

    def test_window_exclusion_reasons(self):
        previous = parsed_lite_snapshot(scale=1, snapshot_id=1, host=0.0)
        cases = [
            ("reset_id_changed", dict(reset_id=8)),
            ("clock_hz_changed", dict(clock_hz=200_000_000)),
            ("divider_changed", dict(divider=4)),
            ("hw_fallback", dict(hw_fallback_count=1)),
            ("analog_dma_error", dict(analog_dma_error_count=1)),
            ("dma_anomaly", dict(dma_anomaly_count=1)),
            ("read_failed", dict(state_flags=0b111)),
            ("snapshot_invalid", dict(state_flags=0b10)),
        ]
        for reason, overrides in cases:
            with self.subTest(reason=reason):
                current = parsed_lite_snapshot(
                    scale=2, snapshot_id=2, host=1.0, **overrides
                )
                window = scan_rate_diag.compute_lite_window(previous, current)
                self.assertFalse(window["valid"])
                self.assertIn(reason, window["reasons"])
                self.assertEqual(window["exclude_reason"],
                                 window["invalid_reason"])

    def test_unsupported_firmware_255(self):
        device = FakeLiteDevice(unsupported=True)
        with self.assertRaises(scan_rate_diag.LiteUnsupportedError):
            scan_rate_diag.lite_control(device, 0)

        with tempfile.TemporaryDirectory() as tmp:
            csv_path = os.path.join(tmp, "lite.csv")
            stderr = io.StringIO()
            with redirect_stdout(io.StringIO()), redirect_stderr(stderr):
                exit_code = scan_rate_diag.run_lite_mode(
                    FakeLiteDevice(unsupported=True),
                    self.lite_args(csv=csv_path),
                )
            self.assertEqual(exit_code, 1)
            self.assertIn("does not support", stderr.getvalue())
            self.assertIn("--lite", stderr.getvalue())
            self.assertIn("D/Full", stderr.getvalue())
            self.assertFalse(os.path.exists(csv_path))

        # A 255 to a page read is a window failure, not "unsupported".
        device = FakeLiteDevice([lite_snapshot_bytes(scale=1, snapshot_id=9)])
        device.fail_page_op = True
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.fetch_lite_snapshot(device)
        self.assertNotIsInstance(
            ctx.exception, scan_rate_diag.LiteUnsupportedError
        )
        self.assertEqual(ctx.exception.reason, "page_read_failed")

    def test_argparse_exclusion_and_task_csv_alone(self):
        for argv in (
            ["prog", "--profile", "--lite"],
            ["prog", "--task-csv", "tasks.csv"],
            ["prog", "--lite", "--bootloader"],
        ):
            with self.subTest(argv=argv):
                with patch("sys.argv", argv), redirect_stderr(io.StringIO()):
                    with self.assertRaises(SystemExit) as ctx:
                        scan_rate_diag.main()
                self.assertEqual(ctx.exception.code, 2)

    def test_reset_flow_uses_lite_reset_and_baseline(self):
        snapshots = [
            lite_snapshot_bytes(scale=1, snapshot_id=10, reset_id=8),
            lite_snapshot_bytes(scale=2, snapshot_id=11, reset_id=8),
        ]
        device = FakeLiteDevice(snapshots, reset_id=7)
        with redirect_stdout(io.StringIO()):
            samples, windows = scan_rate_diag.collect_lite_samples(
                device, duration=0.01, interval=0.01, reset=True,
            )
        self.assertEqual(device.ops, [0, 1] + [2] + [3] * 8 + [2] + [3] * 8)
        self.assertEqual(set(device.commands), {171})
        self.assertEqual(samples[0]["lite"]["reset_id"], 8)
        self.assertEqual(len(windows), 1)
        self.assertTrue(windows[0]["valid"], windows[0]["invalid_reason"])

    def test_failed_window_rebaselines(self):
        snapshots = [
            lite_snapshot_bytes(scale=1, snapshot_id=1),
            lite_snapshot_bytes(scale=2, snapshot_id=2),
            lite_snapshot_bytes(scale=3, snapshot_id=3),
            lite_snapshot_bytes(scale=4, snapshot_id=4),
        ]
        device = FakeLiteDevice(snapshots)
        device.corrupt_commit_index = 1  # first window fetch
        device.corrupt_page = 0
        with redirect_stdout(io.StringIO()):
            samples, windows = scan_rate_diag.collect_lite_samples(
                device, duration=0.03, interval=0.01, reset=False,
            )
        self.assertEqual(len(samples), 4)
        self.assertEqual([w["window_id"] for w in windows], [1, 3])
        self.assertFalse(windows[0]["valid"])
        self.assertEqual(windows[0]["exclude_reason"],
                         "snapshot_id_mismatch")
        self.assertTrue(windows[1]["valid"], windows[1]["invalid_reason"])
        self.assertIsNone(samples[1]["generation"])
        self.assertIsNone(samples[1]["lite"])

    def test_all_windows_invalid_is_failure(self):
        snapshots = [
            lite_snapshot_bytes(scale=1, snapshot_id=1),
            lite_snapshot_bytes(scale=2, snapshot_id=2, hw_fallback_count=1),
            lite_snapshot_bytes(scale=3, snapshot_id=3, hw_fallback_count=2),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            csv_path = os.path.join(tmp, "lite.csv")
            task_path = os.path.join(tmp, "tasks.csv")
            stderr = io.StringIO()
            with redirect_stdout(io.StringIO()), redirect_stderr(stderr):
                exit_code = scan_rate_diag.run_lite_mode(
                    FakeLiteDevice(snapshots),
                    self.lite_args(csv=csv_path, task_csv=task_path),
                )
            self.assertEqual(exit_code, 1)
            self.assertIn("all lite windows were excluded",
                          stderr.getvalue())
            with open(csv_path, newline="") as f:
                rows = list(csv.DictReader(f))
            self.assertEqual([row["valid"] for row in rows[1:]], ["0", "0"])
            self.assertIn("hw_fallback", rows[1]["exclude_reason"])
            with open(task_path, newline="") as f:
                task_rows = list(csv.DictReader(f))
            self.assertEqual(len(task_rows), 16)

    def test_summary_is_weighted_not_mean_of_percentages(self):
        # Window 1: 1 s, est 128M cycles (59.2593 %).
        # Window 2: 2 s, dG 32000, mean 250 -> est 64M (14.8148 %).
        snapshots = [
            parsed_lite_snapshot(scale=1, snapshot_id=1, host=0.0),
            parsed_lite_snapshot(scale=2, snapshot_id=2, host=1.0),
            parsed_lite_snapshot(
                scale=4, snapshot_id=3, host=3.0,
                generation=96000, matrix_scan_count=48000,
                dma_sample_count=4064 * 3,
                dma_sample_cycles_sum=2_032_000 * 2 + 1_016_000,
                dma_step_sample_counts=[508 * 3] * 8,
                dma_step_sample_cycles_sums=[254_000 * 2 + 127_000] * 8,
            ),
        ]
        windows = scan_rate_diag.compute_lite_windows(snapshots)
        self.assertTrue(all(w["valid"] for w in windows),
                        [w["invalid_reason"] for w in windows])
        summary = scan_rate_diag.summarize_lite(windows)
        # Total estimated cycles / total elapsed, not mean(59.26, 14.81).
        self.assertAlmostEqual(
            summary["dma_body_pct_est"],
            100.0 * 192_000_000 / 648_000_000,
        )
        self.assertNotAlmostEqual(summary["dma_body_pct_est"], 37.037,
                                  places=2)
        self.assertAlmostEqual(summary["raw_hz_device"], 64000 / 3.0)
        self.assertAlmostEqual(summary["actual_hz_device"], 32000 / 3.0)
        self.assertEqual(summary["dma_estimate_windows"], 2)
        self.assertEqual(summary["lite_build_mode"], "L")

    def test_lite_csv_and_task_csv(self):
        previous = parsed_lite_snapshot(scale=1, snapshot_id=1, host=0.0)
        current = parsed_lite_snapshot(scale=2, snapshot_id=2, host=1.0)
        window = scan_rate_diag.compute_lite_window(previous, current)
        samples = [
            scan_rate_diag.make_lite_sample(previous),
            scan_rate_diag.make_lite_sample(current, window=window),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            csv_path = os.path.join(tmp, "lite.csv")
            task_path = os.path.join(tmp, "tasks.csv")
            scan_rate_diag.write_csv(csv_path, samples, [window])
            scan_rate_diag.write_task_csv(task_path, [window])
            with open(csv_path, newline="") as f:
                reader = csv.DictReader(f)
                header = reader.fieldnames
                rows = list(reader)
            with open(task_path, newline="") as f:
                task_rows = list(csv.DictReader(f))

        self.assertEqual(
            header,
            list(scan_rate_diag.CSV_COLUMNS)
            + list(scan_rate_diag.PROFILE_CSV_COLUMNS)
            + list(scan_rate_diag.LITE_CSV_COLUMNS)
            + list(scan_rate_diag.MUX_CSV_COLUMNS),
        )
        self.assertEqual(rows[0]["lite_build_mode"], "L")
        self.assertEqual(rows[0]["dma_sample_count"], "")  # baseline
        self.assertEqual(rows[1]["reset_id"], "7")
        self.assertEqual(rows[1]["snapshot_id"], "2")
        self.assertEqual(rows[1]["elapsed_cycles"], str(2 * LITE_CLOCK_HZ))
        self.assertEqual(rows[1]["clock_hz"], str(LITE_CLOCK_HZ))
        # Full-only profile diff columns stay blank in lite mode.
        for column in ("dma_irq_count", "dma_cycles", "dma_pct",
                       "fast_count", "fast_wall_cycles", "fast_net_cycles",
                       "gap_cycles", "gap_irq_cycles",
                       "period_gt_62p5_count", "budget_breaks",
                       "unclassified_pct"):
            self.assertEqual(rows[1][column], "", column)
        self.assertEqual(rows[1]["lite_build_mode"], "L")
        self.assertEqual(rows[1]["dma_sample_count"], "4064")
        self.assertEqual(rows[1]["dma_sample_cycles_sum"], "2032000")
        self.assertAlmostEqual(float(rows[1]["dma_mean_sample_cycles"]), 500.0)
        self.assertEqual(rows[1]["dma_sample_max_since_reset"], "600")
        self.assertEqual(rows[1]["dma_completions_est"], "256000")
        self.assertAlmostEqual(float(rows[1]["dma_body_pct_est"]),
                               59.259259, places=5)
        self.assertEqual(rows[1]["dma_step_sample_counts"],
                         ";".join(["508"] * 8))
        self.assertEqual(rows[1]["fast_sample_count"], "1000")
        self.assertAlmostEqual(float(rows[1]["actual_hz_device"]), 16000.0)
        self.assertAlmostEqual(float(rows[1]["raw_hz_device"]), 32000.0)
        self.assertEqual(rows[1]["valid"], "1")
        self.assertEqual(rows[1]["exclude_reason"], "")

        self.assertEqual(len(task_rows), 8)
        self.assertEqual(list(task_rows[0].keys()),
                         list(scan_rate_diag.TASK_CSV_COLUMNS))
        usb = task_rows[1]
        self.assertEqual(usb["task_name"], "scheduler_usb")
        self.assertEqual(usb["calls"], "110")
        self.assertEqual(usb["calls_since_reset"], "220")
        self.assertEqual(usb["wall_cycles_window"], "50000")
        self.assertEqual(usb["wall_cycles_since_reset"], "100000")
        self.assertEqual(usb["max_wall_cycles_since_reset"], "2001")
        self.assertEqual(usb["budget_break_count"], "1")
        self.assertEqual(usb["sample_count_window"], "50")
        self.assertAlmostEqual(float(usb["mean_wall_cycles_sample"]), 1000.0)
        self.assertEqual(usb["measured"], "1")
        # Net/delay/deadline columns stay blank in lite rows.
        for column in ("net_cycles_window", "net_cycles_since_reset",
                       "max_net_cycles_since_reset",
                       "delay_total_us_window", "delay_max_us_since_reset",
                       "delay_ge_period_count",
                       "matrix_deadline_crossed_count",
                       "matrix_overdue_at_start_count"):
            self.assertEqual(usb[column], "", column)

    def test_lite_single_snapshot(self):
        device = FakeLiteDevice(
            [lite_snapshot_bytes(scale=1, snapshot_id=5)], build_mode=1
        )
        with tempfile.TemporaryDirectory() as tmp:
            task_path = os.path.join(tmp, "tasks.csv")
            stdout = io.StringIO()
            with redirect_stdout(stdout):
                exit_code = scan_rate_diag.run_lite_mode(
                    device,
                    self.lite_args(duration=0, task_csv=task_path),
                )
            with open(task_path, newline="") as f:
                task_rows = list(csv.DictReader(f))
        self.assertEqual(exit_code, 0)
        self.assertEqual(device.ops, [0, 2] + [3] * 8)
        self.assertIn("I (irq only)", stdout.getvalue())
        self.assertEqual(len(task_rows), 8)
        self.assertEqual(task_rows[0]["window_id"], "0")
        self.assertEqual(task_rows[0]["calls"], "")
        self.assertEqual(task_rows[0]["calls_since_reset"], "100")
        self.assertEqual(task_rows[0]["sample_count_window"], "")
        self.assertEqual(task_rows[0]["measured"], "1")


MUX_CLOCK_HZ = 216_000_000

# Frozen Phase 3-C snapshot field order (48 u32LE), spelled out here so
# a reordering in the implementation cannot pass unnoticed.
MUX_FIELD_ORDER = (
    "version", "mode", "state_flags", "reset_id", "snapshot_id",
    "clock_hz", "hclk_hz", "pclk1_hz", "pclk2_hz", "tmr2_hz",
    "adc_hz", "adc_div_field", "cctrl_after_div_set",
    "cctrl_after_reset", "cctrl_after_reapply", "cctrl_after_cal",
    "cctrl_runtime", "spt1_raw", "spt2_raw", "osq1_raw", "osq2_raw",
    "osq3_raw", "seq_len", "sample_time_code", "tmr_period_n",
    "tmr_compare_k", "requested_delay_us", "computed_wait_cycles",
    "observed_wait_cycles", "gpio_dma_remaining", "adc_dma_remaining",
    "half_count", "full_count", "irq_entries", "published_generations",
    "rejected_frames", "error_count", "fallback_count", "fault_reason",
    "max_isr_cycles", "full_scan_generation", "adc_start_path",
    "matrix_scan_count", "missed_generation_count",
    "device_cycle_count", "gpio_dma_error_count", "recovery_count",
    "reserved0",
)


def mux_snapshot_bytes(scale=1, snapshot_id=1, reset_id=7, **overrides):
    # One scale unit is a 1 s window at 216 MHz: 32000 published
    # generations, 32000 half + 32000 full, 64000 IRQ entries.
    fields = {
        "version": 1,
        "mode": 1,
        "state_flags": 0b11,
        "reset_id": reset_id,
        "snapshot_id": snapshot_id,
        "clock_hz": MUX_CLOCK_HZ,
        "hclk_hz": MUX_CLOCK_HZ,
        "pclk1_hz": 108_000_000,
        "pclk2_hz": 216_000_000,
        "tmr2_hz": 216_000_000,
        "adc_hz": 54_000_000,
        "adc_div_field": 3,
        "cctrl_after_div_set": 0x11,
        "cctrl_after_reset": 0x22,
        "cctrl_after_reapply": 0x33,
        "cctrl_after_cal": 0x44,
        "cctrl_runtime": 0x55,
        "spt1_raw": 1,
        "spt2_raw": 2,
        "osq1_raw": 3,
        "osq2_raw": 4,
        "osq3_raw": 5,
        "seq_len": 8,
        "sample_time_code": 6,
        "tmr_period_n": 6750,
        "tmr_compare_k": 100,
        "requested_delay_us": 5,
        "computed_wait_cycles": 1080,
        "observed_wait_cycles": 0,  # unmeasured
        "gpio_dma_remaining": 7,
        "adc_dma_remaining": 3,
        "half_count": 32000 * scale,
        "full_count": 32000 * scale,
        "irq_entries": 64000 * scale,
        "published_generations": 32000 * scale,
        "rejected_frames": 0,
        "error_count": 0,
        "fallback_count": 0,
        "fault_reason": 0,
        "max_isr_cycles": 500,
        "full_scan_generation": 32000 * scale,
        "adc_start_path": 1 if overrides.get("mode") == 0 else 3,
        "matrix_scan_count": 16000 * scale,
        "missed_generation_count": 0,
        "device_cycle_count": scale * MUX_CLOCK_HZ,
        "gpio_dma_error_count": 0,
        "recovery_count": 0,
        "reserved0": 0,
    }
    fields.update(overrides)
    return struct.pack(
        "<" + "I" * len(MUX_FIELD_ORDER),
        *[fields[name] & 0xFFFFFFFF for name in MUX_FIELD_ORDER],
    )


def parsed_mux_snapshot(scale=1, snapshot_id=1, host=None, **overrides):
    snapshot = scan_rate_diag.parse_mux_snapshot(
        mux_snapshot_bytes(scale, snapshot_id, **overrides)
    )
    snapshot["host_timestamp_mid"] = host
    return snapshot


def mux_response(op, data=b"", page_index=0, page_count=1,
                 snapshot_id=0, reset_id=7, version=1, data_bytes=None):
    if data_bytes is None:
        data_bytes = len(data)
    header = struct.pack(
        "<BBHHHII", version, op, page_index, page_count, data_bytes,
        snapshot_id, reset_id,
    )
    payload = header + data.ljust(47, b"\x00")[:47]
    return bytes([172]) + payload


def mux_control_response(op, snapshot_id=0, reset_id=7, **overrides):
    values = {
        "features": 0x1F,  # supported|snapshot|reset|audit|mux_dma
        "clock_hz": MUX_CLOCK_HZ,
        "state_flags": 0b11,
        "snapshot_bytes": 192,
        "max_pages": 5,
        "mode": 1,
        "period_n": 6750,
    }
    values.update(overrides)
    data = struct.pack(
        "<IIIIHBBI",
        values["features"], values["clock_hz"], values["state_flags"],
        values["snapshot_bytes"], values["max_pages"], values["mode"],
        0, values["period_n"],
    )
    return mux_response(op, data, snapshot_id=snapshot_id,
                        reset_id=reset_id)


class FakeMuxDevice:
    """Scripted command-172 device; each commit takes the next snapshot."""

    def __init__(self, snapshots=(), reset_id=7, unsupported=False,
                 mode=1, features=0x1F):
        self.snapshots = list(snapshots)
        self.reset_id = reset_id
        self.unsupported = unsupported
        self.mode = mode
        self.features = features
        self.commands = []
        self.ops = []
        self.queue = []
        self.current = None
        self.commit_count = 0
        self.corrupt_commit_index = None
        self.corrupt_page = None
        self.missing_page = None
        self.short_page = None
        self.fail_page_op = False

    def _control(self, op, snapshot_id=0, reset_id=None, mode=None):
        return mux_control_response(
            op, snapshot_id=snapshot_id,
            reset_id=self.reset_id if reset_id is None else reset_id,
            mode=self.mode if mode is None else mode,
            features=self.features,
        )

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
                struct.unpack_from("<I", self.current, 16)[0]
                if self.current else 0
            )
            self.queue.append(self._control(op, snapshot_id=snapshot_id))
        elif op == 1:
            self.reset_id += 1
            self.current = None
            self.queue.append(self._control(op))
        elif op == 2:
            index = min(self.commit_count, len(self.snapshots) - 1)
            self.current = self.snapshots[index]
            self.commit_count += 1
            snapshot_id = struct.unpack_from("<I", self.current, 16)[0]
            reset_id = struct.unpack_from("<I", self.current, 12)[0]
            mode = struct.unpack_from("<I", self.current, 4)[0]
            self.queue.append(self._control(
                op, snapshot_id=snapshot_id, reset_id=reset_id, mode=mode))
        elif op == 3:
            if self.fail_page_op:
                self.queue.append(bytes([255]) + bytes(63))
                return len(report)
            page_index, expected_id = struct.unpack_from("<HI", payload, 1)
            snapshot_id = struct.unpack_from("<I", self.current, 16)[0]
            reset_id = struct.unpack_from("<I", self.current, 12)[0]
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
            self.queue.append(mux_response(
                op, data, page_index=header_page_index, page_count=5,
                snapshot_id=header_snapshot_id, reset_id=reset_id,
                data_bytes=data_bytes))
        return len(report)

    def read(self, size, timeout_ms):
        return self.queue.pop(0)


class FakeClock:
    """Deterministic monotonic clock; sleep() advances it."""

    def __init__(self, now=1000.0):
        self.now = now

    def monotonic(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds


def fake_clock_patches(clock):
    return (
        patch.object(scan_rate_diag.time, "monotonic", clock.monotonic),
        patch.object(scan_rate_diag.time, "sleep", clock.sleep),
    )


class ScanMuxTest(unittest.TestCase):
    def test_audit_uses_generation_and_measured_irqs(self):
        a, b = [
            parsed_mux_snapshot(scale=i, snapshot_id=i, host=float(i), mode=0,
                                published_generations=0, irq_entries=255999*i,
                                half_count=0, full_count=0)
            for i in (1, 2)
        ]
        w = scan_rate_diag.compute_mux_window(a, b)
        self.assertTrue(w["valid"])
        self.assertEqual(w["published_hz"], 32000)
        self.assertEqual(w["irq_hz"], 255999)
        b["irq_entries"] = a["irq_entries"]
        self.assertIn("scan_stalled",
                      scan_rate_diag.compute_mux_window(a, b)["reasons"])

    def test_already_fallen_back_is_not_a_mux_run(self):
        a, b = [
            parsed_mux_snapshot(scale=i, snapshot_id=i, host=float(i),
                                adc_start_path=1, fallback_count=1)
            for i in (1, 2)
        ]
        w = scan_rate_diag.compute_mux_window(a, b)
        self.assertIn("route_inactive", w["reasons"])

    def mux_args(self, **overrides):
        args = SimpleNamespace(
            duration=1.0, interval=1.0, reset=False, max_gap=5.0,
            csv=None, task_csv=None, histograms=False, mux_dma=True,
        )
        for name, value in overrides.items():
            setattr(args, name, value)
        return args

    def test_parse_control_and_snapshot(self):
        self.assertEqual(
            list(scan_rate_diag.MUX_SNAPSHOT_FIELDS), list(MUX_FIELD_ORDER)
        )
        control = scan_rate_diag.parse_mux_control(
            mux_control_response(0, snapshot_id=42), 0
        )
        self.assertEqual(control["features"], 0x1F)
        self.assertEqual(control["clock_hz"], MUX_CLOCK_HZ)
        self.assertEqual(control["snapshot_bytes"], 192)
        self.assertEqual(control["max_pages"], 5)
        self.assertEqual(control["mode"], 1)
        self.assertEqual(control["period_n"], 6750)
        self.assertEqual(control["snapshot_id"], 42)

        # C0 audit mode is backed by the audit feature alone.
        control = scan_rate_diag.parse_mux_control(
            mux_control_response(0, mode=0, features=0xF), 0
        )
        self.assertEqual(control["mode"], 0)

        snapshot = parsed_mux_snapshot(scale=2, snapshot_id=42)
        self.assertEqual(snapshot["mode"], 1)
        self.assertEqual(snapshot["adc_hz"], 54_000_000)
        self.assertEqual(snapshot["adc_div_field"], 3)
        self.assertEqual(snapshot["cctrl_after_reset"], 0x22)
        self.assertEqual(snapshot["cctrl_runtime"], 0x55)
        self.assertEqual(snapshot["tmr_period_n"], 6750)
        self.assertEqual(snapshot["tmr_compare_k"], 100)
        self.assertEqual(snapshot["requested_delay_us"], 5)
        self.assertEqual(snapshot["observed_wait_cycles"], 0)
        self.assertEqual(snapshot["published_generations"], 64000)
        self.assertEqual(snapshot["device_cycle_count"], 2 * MUX_CLOCK_HZ)
        self.assertEqual(snapshot["full_scan_generation"], 64000)
        self.assertEqual(snapshot["matrix_scan_count"], 32000)

    def test_parse_rejects_bad_version_mode_and_layout(self):
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.parse_mux_header(mux_response(0, version=2))
        self.assertEqual(ctx.exception.reason, "unsupported_mux_version")
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.parse_mux_snapshot(
                mux_snapshot_bytes(version=2)
            )
        self.assertEqual(ctx.exception.reason, "unsupported_mux_version")

        # Mode must be 0 (C0) or 1 (C1), in control and snapshot alike.
        for parse in (
            lambda: scan_rate_diag.parse_mux_control(
                mux_control_response(0, mode=2), 0),
            lambda: scan_rate_diag.parse_mux_snapshot(
                mux_snapshot_bytes(mode=2)),
        ):
            with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
                parse()
            self.assertEqual(ctx.exception.reason, "unsupported_mux_mode")

        for overrides in (
            {"snapshot_bytes": 191},
            {"snapshot_bytes": 196},
            {"max_pages": 4},
            {"max_pages": 6},
            # C1 without the mux_dma feature bit.
            {"features": 0xF},
            # C0 without the audit feature bit.
            {"mode": 0, "features": 0x17},
            # Without supported/snapshot.
            {"features": 0x1C},
        ):
            with self.subTest(overrides=overrides):
                with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
                    scan_rate_diag.parse_mux_control(
                        mux_control_response(0, **overrides), 0
                    )
                self.assertEqual(
                    ctx.exception.reason, "unsupported_mux_layout"
                )

    def test_fetch_snapshot_all_pages(self):
        device = FakeMuxDevice([mux_snapshot_bytes(scale=3, snapshot_id=9)])
        snapshot = scan_rate_diag.fetch_mux_snapshot(device)
        self.assertEqual(snapshot["snapshot_id"], 9)
        self.assertEqual(snapshot["published_generations"], 96000)
        self.assertEqual(device.ops, [2] + [3] * 5)
        self.assertEqual(set(device.commands), {172})

    def test_page_missing_mixed_and_short(self):
        for attribute, reason in (
            ("missing_page", "page_missing"),
            ("short_page", "page_short"),
        ):
            device = FakeMuxDevice(
                [mux_snapshot_bytes(scale=1, snapshot_id=9)]
            )
            setattr(device, attribute, 2)
            with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
                scan_rate_diag.fetch_mux_snapshot(device)
            self.assertEqual(ctx.exception.reason, reason)

        # A page from another snapshot must not be mixed in.
        device = FakeMuxDevice([mux_snapshot_bytes(scale=1, snapshot_id=9)])
        device.corrupt_commit_index = 0
        device.corrupt_page = 3
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.fetch_mux_snapshot(device)
        self.assertEqual(ctx.exception.reason, "snapshot_id_mismatch")

        # A 255 to a page read is a window failure, not "unsupported".
        device = FakeMuxDevice([mux_snapshot_bytes(scale=1, snapshot_id=9)])
        device.fail_page_op = True
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.fetch_mux_snapshot(device)
        self.assertNotIsInstance(
            ctx.exception, scan_rate_diag.MuxUnsupportedError
        )
        self.assertEqual(ctx.exception.reason, "page_read_failed")

    def test_unsupported_firmware_255(self):
        device = FakeMuxDevice(unsupported=True)
        with self.assertRaises(scan_rate_diag.MuxUnsupportedError):
            scan_rate_diag.mux_control(device, 0)

        # run_mux_mode explains, exits nonzero and writes no CSV
        # (unsupported values are never treated as zero).
        with tempfile.TemporaryDirectory() as tmp:
            csv_path = os.path.join(tmp, "mux.csv")
            stderr = io.StringIO()
            with redirect_stdout(io.StringIO()), redirect_stderr(stderr):
                exit_code = scan_rate_diag.run_mux_mode(
                    FakeMuxDevice(unsupported=True),
                    self.mux_args(csv=csv_path),
                )
            self.assertEqual(exit_code, 1)
            self.assertIn("does not support", stderr.getvalue())
            self.assertIn("--mux-dma", stderr.getvalue())
            self.assertIn("172", stderr.getvalue())
            self.assertFalse(os.path.exists(csv_path))

    def test_valid_window_and_weighted_summary(self):
        snapshots = [
            parsed_mux_snapshot(scale=1, snapshot_id=1, host=0.0),
            parsed_mux_snapshot(scale=2, snapshot_id=2, host=1.0),
            # 2 s window with the same counter deltas as the 1 s one.
            parsed_mux_snapshot(
                scale=3, snapshot_id=3, host=3.0,
                device_cycle_count=4 * MUX_CLOCK_HZ,
            ),
        ]
        windows = scan_rate_diag.compute_mux_windows(snapshots)
        window = windows[0]
        self.assertTrue(window["valid"], window["invalid_reason"])
        self.assertAlmostEqual(window["host_dt"], 1.0)
        self.assertAlmostEqual(window["device_dt"], 1.0)
        self.assertEqual(window["delta_published"], 32000)
        self.assertEqual(window["delta_half"], 32000)
        self.assertEqual(window["delta_full"], 32000)
        self.assertEqual(window["delta_irq"], 64000)
        self.assertAlmostEqual(window["published_hz"], 32000.0)
        self.assertAlmostEqual(window["half_hz"], 32000.0)
        self.assertAlmostEqual(window["full_hz"], 32000.0)
        self.assertAlmostEqual(window["irq_hz"], 64000.0)
        self.assertIsNone(window["exclude_reason"])
        self.assertTrue(windows[1]["valid"], windows[1]["invalid_reason"])
        self.assertAlmostEqual(windows[1]["published_hz"], 16000.0)

        summary = scan_rate_diag.summarize_mux(windows)
        self.assertEqual(summary["valid_windows"], 2)
        self.assertEqual(summary["mux_mode"], "C1")
        self.assertAlmostEqual(summary["total_host_dt"], 3.0)
        # Total delta / total valid time, not mean(32000, 16000).
        self.assertAlmostEqual(summary["published_hz"], 64000 / 3.0)
        self.assertNotAlmostEqual(summary["published_hz"], 24000.0)
        self.assertAlmostEqual(summary["irq_hz"], 128000 / 3.0)

        empty = scan_rate_diag.summarize_mux([])
        self.assertEqual(empty["valid_windows"], 0)
        self.assertIsNone(empty["published_hz"])

    def test_window_exclusion_reasons(self):
        previous = parsed_mux_snapshot(scale=1, snapshot_id=1, host=0.0)
        cases = [
            ("reset_id_changed", dict(reset_id=8)),
            ("mode_changed", dict(mode=0)),
            ("clock_hz_changed", dict(clock_hz=200_000_000)),
            ("fault_latched",
             dict(state_flags=0b11 | scan_rate_diag.MUX_STATE_FAULT_LATCHED)),
            ("dma_error",
             dict(state_flags=0b11 | scan_rate_diag.MUX_STATE_DMA_ERROR)),
            ("hw_fallback",
             dict(state_flags=0b11 | scan_rate_diag.MUX_STATE_HW_FALLBACK)),
            ("clock_rejected",
             dict(state_flags=0b11
                  | scan_rate_diag.MUX_STATE_CLOCK_REJECTED)),
            ("read_failed",
             dict(state_flags=0b11 | scan_rate_diag.MUX_STATE_READ_FAILED)),
            ("snapshot_invalid", dict(state_flags=0b10)),
            ("error_count_increased", dict(error_count=1)),
            ("fallback_count_increased", dict(fallback_count=1)),
            ("rejected_frames_increased", dict(rejected_frames=1)),
            ("counter_regression", dict(half_count=100)),
            ("device_cycle_ambiguous",
             dict(device_cycle_count=MUX_CLOCK_HZ + 2**31 + 1000)),
            ("device_cycle_host_mismatch",
             dict(device_cycle_count=MUX_CLOCK_HZ + MUX_CLOCK_HZ // 2)),
        ]
        for reason, overrides in cases:
            with self.subTest(reason=reason):
                current = parsed_mux_snapshot(
                    scale=2, snapshot_id=2, host=1.0, **overrides
                )
                window = scan_rate_diag.compute_mux_window(
                    previous, current
                )
                self.assertFalse(window["valid"])
                self.assertIn(reason, window["reasons"])
                self.assertEqual(window["exclude_reason"],
                                 window["invalid_reason"])

        # Duplicate and stale (regressed) snapshot ids are excluded.
        for snapshot_id, reason in (
            (1, "snapshot_id_duplicate"),
            (0, "snapshot_id_regression"),
        ):
            current = parsed_mux_snapshot(
                scale=2, snapshot_id=snapshot_id, host=1.0
            )
            window = scan_rate_diag.compute_mux_window(previous, current)
            self.assertFalse(window["valid"])
            self.assertIn(reason, window["reasons"])

    def test_baseline_read_failed_is_retried(self):
        snapshots = [
            mux_snapshot_bytes(
                scale=1, snapshot_id=1,
                state_flags=0b11 | scan_rate_diag.MUX_STATE_READ_FAILED,
            ),
            mux_snapshot_bytes(scale=1, snapshot_id=2),
        ]
        device = FakeMuxDevice(snapshots)
        baseline = scan_rate_diag.fetch_mux_baseline(device)
        self.assertEqual(baseline["snapshot_id"], 2)
        self.assertEqual(device.commit_count, 2)

    def test_reset_flow_uses_mux_reset_and_baseline(self):
        snapshots = [
            mux_snapshot_bytes(scale=1, snapshot_id=10, reset_id=8),
            mux_snapshot_bytes(scale=2, snapshot_id=11, reset_id=8),
        ]
        device = FakeMuxDevice(snapshots, reset_id=7)
        clock = FakeClock()
        monotonic_patch, sleep_patch = fake_clock_patches(clock)
        with monotonic_patch, sleep_patch, redirect_stdout(io.StringIO()):
            samples, windows = scan_rate_diag.collect_mux_samples(
                device, duration=1.0, interval=1.0, reset=True,
                max_gap=5.0,
            )
        # query, reset, baseline commit+pages, window commit+pages.
        self.assertEqual(device.ops, [0, 1] + [2] + [3] * 5 + [2] + [3] * 5)
        self.assertEqual(set(device.commands), {172})
        self.assertEqual(samples[0]["mux"]["reset_id"], 8)
        self.assertEqual(len(windows), 1)
        self.assertTrue(windows[0]["valid"], windows[0]["invalid_reason"])
        self.assertAlmostEqual(windows[0]["published_hz"], 32000.0)

        # --reset without the reset feature bit fails before resetting.
        device = FakeMuxDevice(snapshots, features=0x1B)
        with redirect_stdout(io.StringIO()):
            with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
                scan_rate_diag.collect_mux_samples(
                    device, duration=1.0, interval=1.0, reset=True,
                )
        self.assertEqual(ctx.exception.reason, "unsupported_mux_features")
        self.assertEqual(device.ops, [0])

    def test_failed_window_rebaselines(self):
        snapshots = [
            mux_snapshot_bytes(scale=1, snapshot_id=1),
            mux_snapshot_bytes(scale=2, snapshot_id=2),
            mux_snapshot_bytes(scale=3, snapshot_id=3),
            mux_snapshot_bytes(scale=4, snapshot_id=4),
        ]
        device = FakeMuxDevice(snapshots)
        device.corrupt_commit_index = 1  # first window fetch
        device.corrupt_page = 0
        clock = FakeClock()
        monotonic_patch, sleep_patch = fake_clock_patches(clock)
        with monotonic_patch, sleep_patch, redirect_stdout(io.StringIO()):
            samples, windows = scan_rate_diag.collect_mux_samples(
                device, duration=3.0, interval=1.0, reset=False,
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
        self.assertIsNone(samples[1]["mux"])

    def test_all_windows_invalid_is_failure(self):
        fault = 0b11 | scan_rate_diag.MUX_STATE_FAULT_LATCHED
        snapshots = [
            mux_snapshot_bytes(scale=1, snapshot_id=1),
            mux_snapshot_bytes(scale=2, snapshot_id=2,
                               state_flags=fault, error_count=1),
            mux_snapshot_bytes(scale=3, snapshot_id=3,
                               state_flags=fault, error_count=2),
        ]
        clock = FakeClock()
        monotonic_patch, sleep_patch = fake_clock_patches(clock)
        with tempfile.TemporaryDirectory() as tmp:
            csv_path = os.path.join(tmp, "mux.csv")
            stderr = io.StringIO()
            with (
                monotonic_patch, sleep_patch,
                redirect_stdout(io.StringIO()), redirect_stderr(stderr),
            ):
                exit_code = scan_rate_diag.run_mux_mode(
                    FakeMuxDevice(snapshots),
                    self.mux_args(duration=2.0, csv=csv_path),
                )
            self.assertEqual(exit_code, 1)
            self.assertIn("all mux-dma windows were excluded",
                          stderr.getvalue())
            with open(csv_path, newline="") as f:
                rows = list(csv.DictReader(f))
            self.assertEqual([row["valid"] for row in rows[1:]], ["0", "0"])
            self.assertIn("fault_latched", rows[1]["exclude_reason"])
            self.assertEqual(rows[1]["exclude_reason"],
                             rows[1]["invalid_reason"])

    def test_argparse_exclusion_and_task_csv(self):
        for argv in (
            ["prog", "--profile", "--mux-dma"],
            ["prog", "--lite", "--mux-dma"],
            ["prog", "--mux-dma", "--task-csv", "tasks.csv"],
            ["prog", "--mux-dma", "--bootloader"],
        ):
            with self.subTest(argv=argv):
                with patch("sys.argv", argv), redirect_stderr(io.StringIO()):
                    with self.assertRaises(SystemExit) as ctx:
                        scan_rate_diag.main()
                self.assertEqual(ctx.exception.code, 2)

    def test_mux_csv_and_observed_blank(self):
        previous = parsed_mux_snapshot(
            scale=1, snapshot_id=1, host=0.0, observed_wait_cycles=999
        )
        current = parsed_mux_snapshot(scale=2, snapshot_id=2, host=1.0)
        window = scan_rate_diag.compute_mux_window(previous, current)
        samples = [
            scan_rate_diag.make_mux_sample(previous),
            scan_rate_diag.make_mux_sample(current, window=window),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            csv_path = os.path.join(tmp, "mux.csv")
            scan_rate_diag.write_csv(csv_path, samples, [window])
            with open(csv_path, newline="") as f:
                reader = csv.DictReader(f)
                header = reader.fieldnames
                rows = list(reader)

        self.assertEqual(
            header,
            list(scan_rate_diag.CSV_COLUMNS)
            + list(scan_rate_diag.PROFILE_CSV_COLUMNS)
            + list(scan_rate_diag.LITE_CSV_COLUMNS)
            + list(scan_rate_diag.MUX_CSV_COLUMNS),
        )
        # Baseline: snapshot fields only, no window diff yet.
        self.assertEqual(rows[0]["mode"], "1")
        self.assertEqual(rows[0]["observed_wait_cycles"], "999")
        self.assertEqual(rows[0]["delta_published"], "")
        self.assertEqual(rows[0]["published_hz"], "")

        self.assertEqual(rows[1]["reset_id"], "7")
        self.assertEqual(rows[1]["snapshot_id"], "2")
        self.assertEqual(rows[1]["clock_hz"], str(MUX_CLOCK_HZ))
        self.assertEqual(rows[1]["mode"], "1")
        self.assertEqual(rows[1]["state_flags"], "3")
        self.assertEqual(rows[1]["device_cycle_count"],
                         str(2 * MUX_CLOCK_HZ))
        self.assertEqual(rows[1]["adc_hz"], "54000000")
        self.assertEqual(rows[1]["adc_div_field"], "3")
        self.assertEqual(rows[1]["cctrl_after_reset"], str(0x22))
        self.assertEqual(rows[1]["cctrl_runtime"], str(0x55))
        self.assertEqual(rows[1]["tmr_period_n"], "6750")
        self.assertEqual(rows[1]["tmr_compare_k"], "100")
        self.assertEqual(rows[1]["requested_delay_us"], "5")
        # 0 means unmeasured: blank, never a measured zero.
        self.assertEqual(rows[1]["observed_wait_cycles"], "")
        self.assertEqual(rows[1]["gpio_dma_remaining"], "7")
        self.assertEqual(rows[1]["adc_dma_remaining"], "3")
        self.assertEqual(rows[1]["half_count"], "64000")
        self.assertEqual(rows[1]["full_count"], "64000")
        self.assertEqual(rows[1]["irq_entries"], "128000")
        self.assertEqual(rows[1]["published_generations"], "64000")
        self.assertEqual(rows[1]["rejected_frames"], "0")
        self.assertEqual(rows[1]["error_count"], "0")
        self.assertEqual(rows[1]["fallback_count"], "0")
        self.assertEqual(rows[1]["fault_reason"], "0")
        self.assertEqual(rows[1]["max_isr_cycles"], "500")
        self.assertEqual(rows[1]["full_scan_generation"], "64000")
        self.assertEqual(rows[1]["adc_start_path"], "3")
        self.assertEqual(rows[1]["delta_published"], "32000")
        self.assertEqual(rows[1]["delta_half"], "32000")
        self.assertEqual(rows[1]["delta_full"], "32000")
        self.assertEqual(rows[1]["delta_irq"], "64000")
        self.assertAlmostEqual(float(rows[1]["published_hz"]), 32000.0)
        self.assertAlmostEqual(float(rows[1]["half_hz"]), 32000.0)
        self.assertAlmostEqual(float(rows[1]["full_hz"]), 32000.0)
        self.assertAlmostEqual(float(rows[1]["irq_hz"]), 64000.0)
        self.assertEqual(rows[1]["valid"], "1")
        self.assertEqual(rows[1]["exclude_reason"], "")
        # Lite and profile-diff columns stay blank in mux rows.
        self.assertEqual(rows[1]["lite_build_mode"], "")
        self.assertEqual(rows[1]["dma_irq_count"], "")

    def test_mux_single_snapshot_and_summary_notes(self):
        device = FakeMuxDevice(
            [mux_snapshot_bytes(scale=1, snapshot_id=5, mode=0)],
            mode=0, features=0xF,
        )
        stdout = io.StringIO()
        with redirect_stdout(stdout):
            exit_code = scan_rate_diag.run_mux_mode(
                device, self.mux_args(duration=0)
            )
        self.assertEqual(exit_code, 0)
        self.assertEqual(device.ops, [0, 2] + [3] * 5)
        self.assertIn("C0 (audit)", stdout.getvalue())
        self.assertIn("N/A (unmeasured)", stdout.getvalue())

        snapshots = [
            mux_snapshot_bytes(scale=1, snapshot_id=1),
            mux_snapshot_bytes(scale=2, snapshot_id=2),
        ]
        clock = FakeClock()
        monotonic_patch, sleep_patch = fake_clock_patches(clock)
        stdout = io.StringIO()
        with monotonic_patch, sleep_patch, redirect_stdout(stdout):
            exit_code = scan_rate_diag.run_mux_mode(
                FakeMuxDevice(snapshots), self.mux_args(duration=1.0)
            )
        self.assertEqual(exit_code, 0)
        output = stdout.getvalue()
        self.assertIn("C1 (mux DMA)", output)
        self.assertIn("8x delta-G", output)
        self.assertIn("not guaranteed", output)
        self.assertIn("published_hz", output)


def mux_fault_record_bytes(**overrides):
    """Synthetic first-fault record: reason 6 / GPIO_RANGE, raw gpio 7."""
    fields = {name: 0 for name in scan_rate_diag.MUX_FAULT_FIELDS}
    fields.update(
        version=1,
        byte_length=384,
        record_id=1,
        reset_id_at_fault=0,
        source=1,
        stage=1,
        fault_reason=6,
        detail_reason=4,  # GPIO_RANGE
        fail_mask=1 << 3,
        uptime_ms=6480,
        isr_entry_cycle=1000000,
        detect_cycle=1000500,
        prev_good_entry_cycle=984400,
        entry_delta_cycles=15600,
        hclk_hz=216_000_000,
        tmr2_hz=216_000_000,
        adc_hz=27_000_000,
        prev_good_isr_cycles=4924,
        max_isr_cycles_at_fault=4924,
        adc_start_path_at_fault=3,
        start_serial=1,
        requested_delay_us=2,
        tmr_period_n=1944,
        tmr_compare_k=540,
        expected_boundary=56,
        expect_half=1,
        first_ht_pending=0,
        dma1_flags=1,
        adc_dma_remaining=56,
        dma2_flags=1,
        gpio_attempt_count=1,
        attempt0_before=7,
        attempt0_after=7,
        attempt0_odt=0,
        attempt0_cnt=100,
        gpio_remaining_raw=7,
        gpio_remaining_normalized=0,
        odt_final=0,
        timer_count_final=100,
        half_count=15136,
        full_count=15136,
        irq_entries=30273,
        published_generations=30270,
        rejected_frames=0,
        full_scan_generation=30270,
        mode=1,
    )
    fields.update(overrides)
    # Every field except the unexecuted attempts 1/2 and post-copy flags
    # is observed in this synthetic record.
    unobserved = {
        "attempt1_before", "attempt1_after", "attempt1_odt", "attempt1_cnt",
        "attempt2_before", "attempt2_after", "attempt2_odt", "attempt2_cnt",
        "post_copy_flags",
    }
    masks = [0, 0, 0]
    for index, name in enumerate(scan_rate_diag.MUX_FAULT_FIELDS):
        if name not in unobserved:
            masks[index // 32] |= 1 << (index % 32)
    fields["valid_mask_0"], fields["valid_mask_1"], fields["valid_mask_2"] = masks
    return struct.pack(
        "<" + "I" * len(scan_rate_diag.MUX_FAULT_FIELDS),
        *[fields[name] & 0xFFFFFFFF for name in scan_rate_diag.MUX_FAULT_FIELDS],
    )


def mux_fault_ext_record_bytes(**overrides):
    """Synthetic extension matching mux_fault_record_bytes defaults."""
    fields = {name: 0 for name in scan_rate_diag.MUX_FAULT_EXT_FIELDS}
    fields.update(
        version=1,
        byte_length=336,
        record_id=1,
        match_isr_entry_cycle=1000000,
        match_detect_cycle=1000500,
        match_start_serial=1,
        match_uptime_ms=6480,
        entry_to_first_gpio_cycles=321,
        attempt0_t0_delta=200,
        attempt0_t1_delta=260,
        attempt0_adc_before=56,
        attempt0_adc_after=56,
        attempt0_cnt_before=90,
        attempt0_cnt_after=100,
        attempt0_gpio_before=7,
        attempt0_gpio_after=7,
        attempt0_odt=1,
        attempt0_flags_before=0x11,
        attempt0_flags_after=0x10,
        retry_reason0=2,
        time_limit_exceeded_count=0,
        observation_span_cycles=60,
        timer_wrap_suspected=0,
        adc_changed_during_attempts=0,
        old_fault_reason=6,
        old_detail_reason=4,
        old_fail_mask=1 << 3,
        new_fault_reason=6,
        new_detail_reason=4,
        new_fail_mask=1 << 3,
        new_gpio_normalized=0,
        prev_good_t0_cycle=984600,
        prev_good_adc_after=112,
        prev_good_gpio_after=8,
        prev_good_cnt_after=30,
        prev_good_start_serial=1,
        adc_sts_at_judgement=0x12,
        dma1_sts_entry=1,
        dma1_sts_at_judgement=0,
        dma2_sts_entry=3,
        dma2_sts_at_judgement=2,
        tmr_iden_at_judgement=1 << 8,
        tmr_ists_at_judgement=0,
        tmr_ctrl1_at_judgement=1,
        adc_ctrl2_at_judgement=1 << 20,
        tmr_dma_request_enabled=1,
        adc_trigger_enabled=1,
        initial_ht_state=0,
        reconfig_source=1,
        reconfig_requested_delay_us=2,
        reconfig_old_period_n=0,
        reconfig_old_compare_k=0,
        reconfig_new_period_n=1944,
        reconfig_new_compare_k=540,
        published_since_restart=30270,
        delay_reconfig_in_progress=0,
    )
    fields.update(overrides)
    unobserved = {"adc_overrun"} | {
        f"attempt{i}_{part}"
        for i in (1, 2)
        for part in ("t0_delta", "t1_delta", "adc_before", "adc_after",
                     "cnt_before", "cnt_after", "gpio_before",
                     "gpio_after", "odt", "flags_before", "flags_after")
    } | {"retry_reason1", "retry_reason2"}
    masks = [0, 0, 0]
    for index, name in enumerate(scan_rate_diag.MUX_FAULT_EXT_FIELDS):
        if name not in unobserved:
            masks[index // 32] |= 1 << (index % 32)
    fields["valid_mask_0"], fields["valid_mask_1"], \
        fields["valid_mask_2"] = masks
    return struct.pack(
        "<" + "I" * len(scan_rate_diag.MUX_FAULT_EXT_FIELDS),
        *[fields[name] & 0xFFFFFFFF
          for name in scan_rate_diag.MUX_FAULT_EXT_FIELDS],
    )


class FakeMuxFaultDevice:
    """Scripted fault device (ops 4/5 v1, ops 6/7 extension)."""

    def __init__(self, state=2, record=None, unsupported=False,
                 writing_reads=0, current_path=1, current_reset_id=2,
                 secondary=0, ext_record=None, ext_mode="ok"):
        self.state = state
        self.record = record if record is not None else mux_fault_record_bytes()
        self.unsupported = unsupported
        self.writing_reads = writing_reads
        self.current_path = current_path
        self.current_reset_id = current_reset_id
        self.secondary = secondary
        self.ops = []
        self.queue = []
        self.corrupt_page = None
        self.missing_page = None
        self.short_page = None
        self.duplicate_page = None
        self.info_version = 1
        self.info_byte_length = 384
        self.ext_record = (ext_record if ext_record is not None
                           else mux_fault_ext_record_bytes())
        # ok | unsupported | corrupt_page | mismatch | missing
        self.ext_mode = ext_mode
        self.ext_corrupt_page = None

    def _info(self, state):
        record_id = 0 if state == 0 else 1
        data = struct.pack(
            "<IIIIIIIIII", state, self.info_version, self.info_byte_length,
            record_id, 9, self.secondary, self.current_reset_id,
            self.current_path, 6 if state == 2 else 0,
            4 if state == 2 else 0,
        )
        return mux_response(
            4, data, page_index=0,
            page_count=9 if state == 2 else 0,
            snapshot_id=record_id, reset_id=self.current_reset_id,
        )

    def _ext_info(self):
        # Match fields mirror the synthetic v1 record defaults.
        data = struct.pack(
            "<IIIIIIIIII", self.state, 1, 336, 1, 8, self.secondary,
            self.current_reset_id, 1000500, 1, 1000000,
        )
        return mux_response(
            6, data, page_index=0, page_count=8, snapshot_id=1,
            reset_id=self.current_reset_id,
        )

    def write(self, report):
        if self.unsupported:
            self.queue.append(bytes([255]) + bytes(63))
            return len(report)
        payload = report[2:]
        op = payload[0]
        self.ops.append(op)
        if op == 4:
            if self.writing_reads > 0:
                self.writing_reads -= 1
                self.queue.append(self._info(1))
            else:
                self.queue.append(self._info(self.state))
        elif op == 5:
            page_index, expected_id = struct.unpack_from("<HI", payload, 1)
            assert expected_id == 1
            header_id = expected_id
            header_page = page_index
            if self.corrupt_page == page_index:
                header_id = expected_id + 9
            if self.missing_page == page_index:
                header_page = page_index + 1
            if self.duplicate_page == page_index and page_index > 0:
                header_page = page_index - 1
            start = page_index * 47
            data = self.record[start:start + 47]
            data_bytes = len(data)
            if self.short_page == page_index:
                data_bytes = len(data) - 1
                data = data[:data_bytes]
            self.queue.append(mux_response(
                op, data, page_index=header_page, page_count=9,
                snapshot_id=header_id, reset_id=self.current_reset_id,
                data_bytes=data_bytes))
        elif op == 6:
            if self.ext_mode == "unsupported":
                self.queue.append(bytes([255]) + bytes(63))
            elif self.ext_mode == "missing":
                # Extension claims EMPTY while v1 is VALID.
                data = struct.pack(
                    "<IIIIIIIIII", 0, 1, 336, 0, 8, self.secondary,
                    self.current_reset_id, 0, 0, 0,
                )
                self.queue.append(mux_response(
                    6, data, page_index=0, page_count=0, snapshot_id=0,
                    reset_id=self.current_reset_id))
            else:
                self.queue.append(self._ext_info())
        elif op == 7:
            page_index, expected_id = struct.unpack_from(
                "<HI", payload, 1)
            assert expected_id == 1
            header_id = expected_id
            if self.ext_corrupt_page == page_index:
                header_id = expected_id + 9
            start = page_index * 47
            data = self.ext_record[start:start + 47]
            self.queue.append(mux_response(
                op, data, page_index=page_index, page_count=8,
                snapshot_id=header_id, reset_id=self.current_reset_id,
                data_bytes=len(data)))
        else:
            raise AssertionError(f"unexpected op {op}")
        return len(report)

    def read(self, size, timeout_ms):
        return self.queue.pop(0)


class ScanMuxFaultTest(unittest.TestCase):
    def fault_args(self, **overrides):
        args = SimpleNamespace(mux_fault=True, fault_json=None)
        for name, value in overrides.items():
            setattr(args, name, value)
        return args

    def test_valid_record_fetch_and_json(self):
        device = FakeMuxFaultDevice(state=2, secondary=3)
        result = scan_rate_diag.fetch_mux_fault(device)
        # FAULT_INFO first; no QUERY/COMMIT/RESET precedes it.
        self.assertEqual(device.ops, [4] + [5] * 9 + [6] + [7] * 8)
        record = result["record"]
        self.assertEqual(record["fault_reason"], 6)
        self.assertEqual(record["detail_reason"], 4)
        self.assertEqual(record["gpio_remaining_raw"], 7)
        self.assertEqual(record["gpio_remaining_normalized"], 0)
        # Unexecuted attempts are null, not measured zeroes.
        self.assertIsNone(record["attempt1_before"])
        self.assertIsNone(record["post_copy_flags"])
        obj = scan_rate_diag.mux_fault_json_obj(result)
        self.assertEqual(obj["state"], "VALID")
        self.assertTrue(obj["fault_detected"])
        self.assertEqual(obj["secondary_fault_count"], 3)
        # At-fault path (C1) and current path (C0 fallback) stay distinct.
        self.assertEqual(obj["current_adc_start_path"], 1)
        self.assertEqual(
            obj["record"]["fields"]["adc_start_path_at_fault"], 3)
        self.assertEqual(obj["record"]["detail_reason_name"], "GPIO_RANGE")
        self.assertEqual(obj["record"]["fail_bits"], ["GPIO_RANGE"])
        self.assertEqual(obj["record"]["units"]["uptime_ms"], "ms")
        self.assertEqual(obj["record"]["units"]["hclk_hz"], "Hz")
        self.assertIsNone(obj["record"]["fields"]["attempt2_cnt"])

    def test_empty_is_explicit_and_writing_retries(self):
        device = FakeMuxFaultDevice(state=0)
        stdout = io.StringIO()
        with redirect_stdout(stdout):
            exit_code = scan_rate_diag.run_mux_fault_mode(
                device, self.fault_args())
        self.assertEqual(exit_code, 0)
        self.assertEqual(device.ops, [4])
        self.assertIn("EMPTY", stdout.getvalue())

        device = FakeMuxFaultDevice(state=2, writing_reads=2)
        result = scan_rate_diag.fetch_mux_fault(
            device, writing_retries=5, retry_sleep_s=0)
        self.assertEqual(result["info"]["state_name"], "VALID")
        self.assertEqual(device.ops[:3], [4, 4, 4])

        device = FakeMuxFaultDevice(state=2, writing_reads=99)
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.fetch_mux_fault(
                device, writing_retries=2, retry_sleep_s=0)
        self.assertEqual(ctx.exception.reason, "fault_record_writing")

    def test_unsupported_and_corrupt_are_nonzero(self):
        stdout, stderr = io.StringIO(), io.StringIO()
        with redirect_stdout(stdout), redirect_stderr(stderr):
            exit_code = scan_rate_diag.run_mux_fault_mode(
                FakeMuxFaultDevice(unsupported=True), self.fault_args())
        self.assertEqual(exit_code, 1)
        self.assertIn("mux_fault_unsupported", stderr.getvalue())

        for mutate, reason in (
            (lambda d: setattr(d, "corrupt_page", 3),
             "fault_record_id_mismatch"),
            (lambda d: setattr(d, "missing_page", 3), "page_missing"),
            (lambda d: setattr(d, "duplicate_page", 3), "page_missing"),
            (lambda d: setattr(d, "short_page", 3), "page_short"),
            (lambda d: setattr(d, "info_version", 2),
             "unsupported_fault_version"),
            (lambda d: setattr(d, "info_byte_length", 100),
             "unsupported_fault_layout"),
        ):
            device = FakeMuxFaultDevice(state=2)
            mutate(device)
            with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
                scan_rate_diag.fetch_mux_fault(device)
            self.assertEqual(ctx.exception.reason, reason)

        # Unknown record version / wrong body id / bad length in record.
        for record, reason in (
            (mux_fault_record_bytes(version=2), "unsupported_fault_version"),
            (mux_fault_record_bytes(record_id=7),
             "fault_record_id_mismatch"),
            (mux_fault_record_bytes(byte_length=10),
             "corrupt_fault_record"),
            (mux_fault_record_bytes(detail_reason=99),
             "corrupt_fault_record"),
        ):
            device = FakeMuxFaultDevice(state=2, record=record)
            with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
                scan_rate_diag.fetch_mux_fault(device)
            self.assertEqual(ctx.exception.reason, reason)

    def test_fault_json_file_and_cycle_wrap_delta(self):
        # Entry delta is an unsigned 32-bit subtraction across the wrap.
        record = mux_fault_record_bytes(
            isr_entry_cycle=100, prev_good_entry_cycle=0xFFFFFF00,
            entry_delta_cycles=(100 - 0xFFFFFF00) & 0xFFFFFFFF,
        )
        device = FakeMuxFaultDevice(
            state=2, record=record,
            ext_record=mux_fault_ext_record_bytes(
                match_isr_entry_cycle=100))
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "fault.json")
            stdout = io.StringIO()
            with redirect_stdout(stdout):
                exit_code = scan_rate_diag.run_mux_fault_mode(
                    device, self.fault_args(fault_json=path))
            self.assertEqual(exit_code, 0)
            self.assertIn("VALID", stdout.getvalue())
            with open(path, encoding="utf-8") as f:
                import json
                obj = json.load(f)
        self.assertEqual(
            obj["record"]["fields"]["entry_delta_cycles"],
            (100 - 0xFFFFFF00) & 0xFFFFFFFF,
        )
        self.assertEqual(obj["record"]["units"]["entry_delta_cycles"],
                         "cycles")

    def test_extension_fetch_and_json(self):
        device = FakeMuxFaultDevice(state=2, secondary=3)
        result = scan_rate_diag.fetch_mux_fault(device)
        self.assertEqual(device.ops, [4] + [5] * 9 + [6] + [7] * 8)
        ext = result["extension"]
        self.assertEqual(ext["status"], "ok")
        record = ext["record"]
        self.assertEqual(record["entry_to_first_gpio_cycles"], 321)
        self.assertEqual(record["attempt0_adc_before"], 56)
        self.assertEqual(record["attempt0_adc_after"], 56)
        self.assertEqual(record["attempt0_gpio_before"], 7)
        self.assertEqual(record["old_fault_reason"], 6)
        self.assertEqual(record["new_detail_reason"], 4)
        # Unobserved extension fields are null, never zero.
        self.assertIsNone(record["adc_overrun"])
        self.assertIsNone(record["attempt1_t0_delta"])
        self.assertIsNone(record["retry_reason1"])
        obj = scan_rate_diag.mux_fault_json_obj(result)
        self.assertEqual(obj["schema"], "libhmk-mux-fault-v1")
        self.assertEqual(obj["extension"]["status"], "ok")
        self.assertEqual(
            obj["extension"]["record"]["fields"]
            ["entry_to_first_gpio_cycles"], 321)
        self.assertEqual(
            obj["extension"]["record"]["retry_reason_names"][0],
            "PHASE_MISMATCH")
        self.assertEqual(
            obj["extension"]["record"]["reconfig_source_name"],
            "INITIAL")
        self.assertIsNone(
            obj["extension"]["record"]["fields"]["adc_overrun"])
        # v1 JSON meaning is unchanged alongside the extension.
        self.assertEqual(obj["record"]["fields"]["fault_reason"], 6)

    def test_extension_unsupported_keeps_v1(self):
        # New CLI + old firmware: op 6 answers 255.  Distinct from
        # corruption; v1 record kept and the run succeeds.
        device = FakeMuxFaultDevice(state=2, ext_mode="unsupported")
        result = scan_rate_diag.fetch_mux_fault(device)
        self.assertEqual(device.ops, [4] + [5] * 9 + [6])
        self.assertEqual(result["record"]["fault_reason"], 6)
        self.assertEqual(result["extension"]["status"], "unsupported")
        self.assertEqual(result["extension"]["error_reason"],
                         "mux_fault_ext_unsupported")
        stdout = io.StringIO()
        with redirect_stdout(stdout):
            exit_code = scan_rate_diag.run_mux_fault_mode(
                FakeMuxFaultDevice(state=2, ext_mode="unsupported"),
                self.fault_args())
        self.assertEqual(exit_code, 0)
        self.assertIn("extension=unsupported", stdout.getvalue())
        self.assertIn("v1 record kept", stdout.getvalue())

    def test_extension_corrupt_and_mismatch_keep_v1(self):
        cases = []
        device = FakeMuxFaultDevice(state=2)
        device.ext_corrupt_page = 2
        cases.append((device, "fault_ext_record_id_mismatch"))
        cases.append((
            FakeMuxFaultDevice(
                state=2,
                ext_record=mux_fault_ext_record_bytes(
                    match_detect_cycle=999)),
            "fault_ext_mismatch"))
        cases.append((
            FakeMuxFaultDevice(
                state=2,
                ext_record=mux_fault_ext_record_bytes(
                    match_start_serial=9)),
            "fault_ext_mismatch"))
        cases.append((
            FakeMuxFaultDevice(
                state=2,
                ext_record=mux_fault_ext_record_bytes(version=2)),
            "unsupported_fault_ext_version"))
        cases.append((
            FakeMuxFaultDevice(state=2, ext_mode="missing"),
            "corrupt_fault_ext_info"))
        for device, reason in cases:
            result = scan_rate_diag.fetch_mux_fault(device)
            self.assertEqual(result["record"]["fault_reason"], 6)
            self.assertEqual(result["extension"]["status"], "corrupt")
            self.assertEqual(result["extension"]["error_reason"], reason)
            obj = scan_rate_diag.mux_fault_json_obj(result)
            self.assertEqual(obj["extension"]["status"], "corrupt")
            self.assertEqual(obj["record"]["fields"]["detail_reason"], 4)

    def test_old_cli_v1_compat(self):
        # Old CLI + new firmware: ops 4/5 responses are byte-identical
        # in meaning; an old CLI never sends ops 6/7 and still parses
        # the v1 record.  Simulate by parsing only the v1 pages.
        device = FakeMuxFaultDevice(state=2)
        result = scan_rate_diag.fetch_mux_fault(device)
        v1_only = {"info": result["info"], "record": result["record"]}
        obj = scan_rate_diag.mux_fault_json_obj(v1_only)
        self.assertEqual(obj["record"]["fields"]["gpio_remaining_raw"], 7)
        self.assertIsNone(obj["extension"])

    def test_field_tables_match_firmware_header(self):
        # The Python field tables must mirror the C enums name for name.
        import os
        import re
        header = os.path.join(
            os.path.dirname(os.path.abspath(__file__)), "..", "include",
            "mux_dma.h")
        with open(header, encoding="utf-8") as f:
            text = f.read()
        for prefix, fields in (
            ("MUX_DMA_FF_", scan_rate_diag.MUX_FAULT_FIELDS),
            ("MUX_DMA_FE_", scan_rate_diag.MUX_FAULT_EXT_FIELDS),
        ):
            names = re.findall(rf"^\s+{prefix}([A-Z0-9_]+)(?: = \d+)?,",
                               text, re.MULTILINE)
            self.assertEqual([n.lower() for n in names], list(fields))

    def test_fault_cli_combination_rejected(self):
        # --mux-fault with --mux-dma or --reset is refused by argparse
        # validation before any device is opened.
        for argv in (
            ["scan_rate_diag.py", "--mux-fault", "--mux-dma"],
            ["scan_rate_diag.py", "--mux-fault", "--reset"],
            ["scan_rate_diag.py", "--fault-json", "x.json"],
        ):
            with patch.object(scan_rate_diag.sys, "argv", argv):
                with redirect_stderr(io.StringIO()):
                    with self.assertRaises(SystemExit) as ctx:
                        scan_rate_diag.main()
            self.assertNotEqual(ctx.exception.code, 0)



def mux_phase_record_bytes(**overrides):
    """Synthetic B1 aggregate: measured candidate as first mismatch."""
    fields = {name: 0 for name in scan_rate_diag.MUX_PHASE_FIELDS}
    fields.update(
        version=1,
        byte_length=scan_rate_diag.MUX_PHASE_AGG_BYTES,
        snapshot_id=5,
        allow_one_step=0,
        legacy_comparison_active=1,
        mode=1,
        total_comparisons=479079,
        both_accept=479078,
        both_reject=1,
        old_only_accept=0,
        new_only_accept=0,
        additional_observation_needed=0,
        normal_selected=479078,
        one_step_phase_candidates=1,
        one_step_selected=0,
        one_step_adopted=0,
        continuity_confirmed=0,
        continuity_unknown=1,
        continuity_mismatch=0,
        max_isr_cycles=900,
        max_entry_to_first_gpio_cycles=281,
        irq_entry_interval_min_cycles=15000,
        irq_entry_interval_max_cycles=17449,
        irq_entry_interval_last_cycles=17449,
        irq_entry_interval_bucket1=479078,
        published_since_restart=479078,
        current_start_serial=2,
        current_adc_start_path=1,
        first_mismatch_valid=1,
        first_mismatch_old_fault_reason=6,
        first_mismatch_old_detail_reason=4,
        first_mismatch_old_fail_mask=0x09,
        first_mismatch_new_classification=0,
        first_mismatch_new_reject_reason=21,  # CONTINUITY_UNKNOWN
        first_mismatch_selected_attempt=0,
        first_mismatch_attempt_count=3,
        first_mismatch_boundary=56,
        first_mismatch_half_flag=1,
        first_mismatch_start_serial=2,
        first_mismatch_entry_cycle=1000000,
        first_mismatch_prev_cnt_after=167,
        first_mismatch_prev_position=0,
        first_mismatch_curr_t0_cycle=1000222,
        first_mismatch_curr_t1_cycle=1000364,
        first_mismatch_curr_cnt_after=147,
        first_mismatch_curr_position=1,
        first_mismatch_flags_before=0x31,
        first_mismatch_flags_after=0x20,
        first_phase_fault_valid=1,
        last_reject_valid=1,
        reject_count_continuity_unknown=1,
    )
    # First phase fault / last reject mirror the mismatch block here.
    for prefix in ("first_phase_fault", "last_reject"):
        for name in scan_rate_diag.MUX_PHASE_BLOCK_FIELDS:
            fields[f"{prefix}_{name}"] = fields[f"first_mismatch_{name}"]
    fields.update(overrides)
    unobserved = {"irq_disable_max_cycles"}
    masks = [0] * 5
    for index, name in enumerate(scan_rate_diag.MUX_PHASE_FIELDS):
        if name not in unobserved:
            masks[index // 32] |= 1 << (index % 32)
    for i in range(5):
        fields[f"valid_mask_{i}"] = masks[i]
    return struct.pack(
        "<" + "I" * len(scan_rate_diag.MUX_PHASE_FIELDS),
        *[fields[name] & 0xFFFFFFFF
          for name in scan_rate_diag.MUX_PHASE_FIELDS],
    )


def mux_phase_ext_record_bytes(**overrides):
    """Synthetic B1.1 extension aggregate."""
    fields = {name: 0 for name in scan_rate_diag.MUX_PHASE_EXT_FIELDS}
    fields.update(
        version=1,
        byte_length=scan_rate_diag.MUX_PHASE_EXT_AGG_BYTES,
        snapshot_id=5,
        allow_step0_complete=0,
        comparison_retry_enabled=1,
        step0_candidates=1,
        step0_continuity_unknown=1,
        one_step_candidates=1,
        one_step_continuity_unknown=1,
        additional_observation_executed=2,
        additional_observation_attempts=2,
        additional_observation_recovered=1,
        additional_observation_unconfirmed=1,
        additional_observation_max_cycles=900,
        entry_gpio_count=100,
        entry_gpio_max_cycles=908,
        entry_gpio_bucket0=10,
        entry_gpio_bucket1=60,
        entry_gpio_bucket2=20,
        entry_gpio_bucket3=5,
        entry_gpio_bucket4=4,
        entry_gpio_bucket5=1,
        path_normal_publish_count=98,
        path_normal_publish_max_cycles=2000,
        path_first_fault_count=1,
        path_first_fault_max_cycles=9000,
        path_comparison_retry_count=2,
        path_comparison_retry_max_cycles=3000,
        first_step0_valid=1,
        first_step0_new_classification=4,
        first_step0_new_reject_reason=21,
        first_step0_selected_attempt=0xFFFFFFFF,
        first_step0_attempt_count=1,
        first_step0_boundary=112,
        first_step0_start_serial=2,
        first_step0_entry_cycle=58298291,
        first_step0_curr_t0_cycle=58299129,
        first_step0_curr_t1_cycle=58299275,
        first_step0_curr_cnt_after=1939,
        first_step0_curr_position=0,
    )
    fields.update(overrides)
    masks = [0] * 3
    for index, name in enumerate(scan_rate_diag.MUX_PHASE_EXT_FIELDS):
        masks[index // 32] |= 1 << (index % 32)
    for i in range(3):
        fields[f"valid_mask_{i}"] = masks[i]
    return struct.pack(
        "<" + "I" * len(scan_rate_diag.MUX_PHASE_EXT_FIELDS),
        *[fields[name] & 0xFFFFFFFF
          for name in scan_rate_diag.MUX_PHASE_EXT_FIELDS],
    )


def mux_phase_retry_record_bytes(**overrides):
    """Synthetic B1.2 retry aggregate, identity-consistent."""
    fields = {name: 0 for name in scan_rate_diag.MUX_PHASE_RETRY_FIELDS}
    fields.update(
        version=1,
        byte_length=scan_rate_diag.MUX_PHASE_RETRY_AGG_BYTES,
        snapshot_id=5,
        allow_one_step=0,
        allow_step0_complete=0,
        comparison_retry_enabled=1,
        pre_old_only=1,
        post_old_only=0,
        pre_old_only_reject_adc_unstable=1,
        requested=3,
        executed=2,
        attempts=2,
        skipped_cap=1,
        recovered=1,
        unresolved=1,
        unresolved_cap=1,
        unexpected_extra=0,
        recovered_normal=1,
        identities_ok=1,
        entry_to_t0_max_cycles=400,
        t0_to_first_gpio_max_cycles=64,
        first_t1_to_decision_max_cycles=40,
        first_t0_to_final_t1_max_cycles=900,
        retry_isr_count=2,
        retry_isr_max_cycles=3000,
        entry_gpio_over1200_first_fault=1,
        entry_gpio_max_example_cycles=1907,
        entry_gpio_max_example_route=2,
        entry_gpio_max_example_interval_cycles=15552,
        entry_gpio_max_example_cmd_id=172,
        entry_gpio_max_example_cmd_op=8,
    )
    for prefix, main_cause in (("first_skipped", 4),
                               ("first_unresolved", 4),
                               ("first_recovered", 0)):
        fields.update({
            f"{prefix}_valid": 1,
            f"{prefix}_half_flag": 0,
            f"{prefix}_start_serial": 2,
            f"{prefix}_legacy_count": 1,
            f"{prefix}_phase_count": 2,
            f"{prefix}_pre_reject_reason": 1,
            f"{prefix}_post_reject_reason": 0,
            f"{prefix}_post_classification": 2,
            f"{prefix}_main_cause": main_cause,
            f"{prefix}_cause_bits": 1,
            f"{prefix}_decision_delta_cycles": 168,
            f"{prefix}_extra_start_delta_cycles": 200,
            f"{prefix}_final_t1_delta_cycles": 328,
            # Bits 0-12 plus attempt slots 0 and 1 (14, 15).
            f"{prefix}_valid_mask": 0xDFFF,
            f"{prefix}_attempt0_adc_before": 107,
            f"{prefix}_attempt0_adc_after": 106,
            f"{prefix}_attempt0_gpio_before": 8,
            f"{prefix}_attempt0_gpio_after": 8,
            f"{prefix}_attempt0_cnt_before": 100,
            f"{prefix}_attempt0_cnt_after": 160,
            f"{prefix}_attempt1_t0_delta": 200,
            f"{prefix}_attempt1_t1_delta": 328,
            f"{prefix}_attempt1_adc_before": 106,
            f"{prefix}_attempt1_adc_after": 106,
            f"{prefix}_attempt1_gpio_before": 8,
            f"{prefix}_attempt1_gpio_after": 8,
            f"{prefix}_attempt1_cnt_before": 200,
            f"{prefix}_attempt1_cnt_after": 260,
        })
    fields.update(overrides)
    unobserved = {"skipped_other_detail",
                  "entry_gpio_max_example_cmd_page"}
    masks = [0] * 9
    for index, name in enumerate(scan_rate_diag.MUX_PHASE_RETRY_FIELDS):
        if name not in unobserved:
            masks[index // 32] |= 1 << (index % 32)
    for i in range(9):
        fields[f"valid_mask_{i}"] = masks[i]
    return struct.pack(
        "<" + "I" * len(scan_rate_diag.MUX_PHASE_RETRY_FIELDS),
        *[fields[name] & 0xFFFFFFFF
          for name in scan_rate_diag.MUX_PHASE_RETRY_FIELDS],
    )


def mux_phase_b13_record_bytes(profile=True, **overrides):
    """Synthetic B1.3 profile + retry-follow aggregate."""
    fields = {name: 0 for name in scan_rate_diag.MUX_PHASE_B13_FIELDS}
    fields.update(
        version=1,
        byte_length=scan_rate_diag.MUX_PHASE_B13_AGG_BYTES,
        snapshot_id=5,
        profile_enabled=1 if profile else 0,
        allow_one_step=0,
        allow_step0_complete=0,
        comparison_retry_enabled=1,
        retry_follow_count=2,
        retry_follow_fault_count=1,
        retry_follow_gpio_range=1,
        retry_follow_interval_max_cycles=19699,
        retry_follow_prev_isr_max_cycles=18579,
        retry_follow_entry_to_gpio_max_cycles=500,
        first_follow_fault_valid=1,
        first_follow_fault_start_serial=2,
        first_follow_fault_reset_id=2,
        first_follow_fault_prev_entry_cycle=900,
        first_follow_fault_prev_isr_cycles=18579,
        first_follow_fault_prev_half_flag=0,
        first_follow_fault_prev_extra_attempts=1,
        first_follow_fault_prev_early_cause_bits=0x204,
        first_follow_fault_prev_decision_delta_cycles=538,
        first_follow_fault_prev_extra_start_delta_cycles=1755,
        first_follow_fault_prev_legacy_accepted=1,
        first_follow_fault_prev_post_reject_reason=1,
        first_follow_fault_follow_entry_cycle=20599,
        first_follow_fault_follow_interval_cycles=19699,
        first_follow_fault_follow_entry_to_gpio_cycles=500,
        first_follow_fault_follow_half_flag=1,
        first_follow_fault_follow_legacy_fault_reason=6,
        first_follow_fault_follow_legacy_detail_reason=4,
        first_follow_fault_follow_phase_reject_reason=5,
        first_follow_fault_follow_outcome_fault=1,
        first_follow_fault_follow_attempt_count=1,
        first_follow_fault_follow_adc_before=42,
        first_follow_fault_follow_gpio_before=6,
        first_follow_fault_follow_gpio_after=6,
        first_follow_fault_follow_odt=2,
        first_follow_fault_follow_cnt_after=1143,
        first_follow_fault_follow_flags_after=0x20,
        first_follow_fault_valid_mask=(1 << 28) - 1,
    )
    unobserved = set()
    if profile:
        fields.update(
            profile_max_isr_total_cycles=7800,
            profile_isr_count=2,
            extra_attempt_max_cycles=500,
            extra_attempt_total_count=1,
        )
        for i, segment in enumerate(
                scan_rate_diag.MUX_PROFILE_SEGMENT_NAMES):
            fields[f"segment_{segment}_count"] = 2
            fields[f"segment_{segment}_max_cycles"] = 100 * (i + 1)
            fields[f"segment_{segment}_cumulative_lo"] =                 150 * (i + 1)
            fields[f"segment_{segment}_cumulative_hi"] = 0
            fields[f"segment_{segment}_at_max_isr_cycles"] =                 100 * (i + 1)
        # T3/T4/T8 ran in only one ISR.
        for segment in ("t3_decision_to_extra", "t4_extra_obs",
                        "t8_post_select"):
            fields[f"segment_{segment}_count"] = 1
    else:
        unobserved.update(
            name for name in scan_rate_diag.MUX_PHASE_B13_FIELDS
            if name.startswith("segment_")
            or name in ("profile_max_isr_total_cycles",
                        "profile_isr_count",
                        "extra_attempt_max_cycles",
                        "extra_attempt_total_count"))
    # Fix1 F1 anomaly encoding lives in spare valid_mask_3 bits,
    # not in a field; default is Fix1 firmware with count 0.
    anomaly = overrides.pop("profile_anomaly_count", 0 if profile
                            else None)
    fields.update(overrides)
    masks = [0] * 4
    for index, name in enumerate(scan_rate_diag.MUX_PHASE_B13_FIELDS):
        if name not in unobserved:
            masks[index // 32] |= 1 << (index % 32)
    if anomaly is not None:
        masks[3] |= (1 << 15) | (min(anomaly, 0xFFFF) << 16)
    for i in range(4):
        fields[f"valid_mask_{i}"] = masks[i]
    return struct.pack(
        "<" + "I" * len(scan_rate_diag.MUX_PHASE_B13_FIELDS),
        *[fields[name] & 0xFFFFFFFF
          for name in scan_rate_diag.MUX_PHASE_B13_FIELDS],
    )


def mux_phase_diag1_record_bytes(evidence=False, **overrides):
    """Synthetic Diag1 aggregate, identity-consistent.

    Default: 479079 ADC ISRs (matching mux_phase_record_bytes
    total_comparisons), all no-USB.  evidence=True moves one
    ISR to the USB group with a max_t0 / first_t0_over block
    (T0 2037, overlap 1698, residual 339; synthetic).
    """
    fields = {name: 0 for name in scan_rate_diag.MUX_PHASE_DIAG1_V1_FIELDS}
    total = 479079
    fields.update(
        version=1,
        byte_length=scan_rate_diag.MUX_PHASE_DIAG1_V1_BYTES,
        snapshot_id=5,
        diag_enabled=1,
        allow_one_step=0,
        allow_step0_complete=0,
        profile_enabled=0,
        reset_id=2,
        start_serial=2,
        hclk_hz=216000000,
        pclk1_hz=54000000,
        pclk2_hz=108000000,
        tmr2_hz=216000000,
        adc_hz=27000000,
        period_n=1944,
        compare_k=540,
        requested_delay_us=2,
        c1_active=1,
        c1_start_count=1,
        c1_end_count=0,
        c1_start_cycle=6000,
        c1_start_ms=60,
        nvic_prigroup=3,
        nvic_prio_otghs=0,
        nvic_prio_wkup=0,
        nvic_prio_dma1_ch1=1,
        nvic_prio_dma2_ch1=1,
        nvic_prio_systick=15,
        nvic_enable_otghs=1,
        nvic_enable_wkup=1,
        nvic_enable_dma1_ch1=1,
        nvic_enable_dma2_ch1=1,
        nvic_systick_tickint=1,
        nvic_systick_enable=1,
        nvic_unexpected_mask=0,
        nvic_snapshot_cycle=6000,
        nvic_snapshot_ms=60,
        otghs_clock_enabled=1,
        gint_read_enabled=1,
        crm_ahben1=0x20000000,
        crm_apb2en=0,
        mount_count=1,
        first_mount_cycle=5000,
        first_mount_ms=50,
        first_mount_before_diag_init=0,
        transition_total=1,
        transition_overwritten=0,
        transition0_type=0,
        transition0_cycle=5000,
        transition0_ms=50,
        transition0_valid_flags=5,
        adc_isr_count=total,
        t0_no_usb_count=total,
        t0_no_usb_total_lo=(total * 300) & 0xFFFFFFFF,
        t0_no_usb_total_hi=(total * 300) >> 32,
        t0_no_usb_max_cycles=500,
        t0_no_usb_over1200_count=0,
        usb_log_max_cycles=42,
        adc_finalize_max_cycles=123,
        adc_finalize_last_cycles=100,
        ring_latest_seq=0,
        ring_consumed_seq=0,
    )
    unobserved = {
        "c1_end_cycle", "c1_end_ms", "c1_end_reason",
        "last_adc_exit_cycle", "last_adc_uptime_ms", "last_adc_seq",
    }
    unobserved.update(
        f"transition{i}_{name}"
        for i in range(1, 8)
        for name in ("type", "cycle", "ms", "valid_flags"))
    for prefix in ("usb", "usb_c1"):
        unobserved.update({
            f"{prefix}_max_cycles", f"{prefix}_max_irq_id",
            f"{prefix}_max_pending", f"{prefix}_max_gintsts",
            f"{prefix}_first_usbrst_seq",
            f"{prefix}_first_usbrst_cycle",
            f"{prefix}_first_usbrst_ms",
            f"{prefix}_first_enumdne_seq",
            f"{prefix}_first_enumdne_cycle",
            f"{prefix}_first_enumdne_ms",
        })
    unobserved.update({"t0_usb_max_cycles", "t0_unknown_max_cycles"})
    # Evidence blocks absent by default.
    unobserved.update(
        name for name in scan_rate_diag.MUX_PHASE_DIAG1_V1_FIELDS
        if any(name.startswith(f"{kind}_")
               for kind in scan_rate_diag.MUX_DIAG1_EVIDENCE_KINDS))
    if evidence:
        fields.update(
            usb_hs_count=1, usb_total_count=1, usb_max_cycles=1698,
            usb_max_irq_id=0, usb_max_pending=1 << 4,
            usb_max_gintsts=1 << 4, usb_cumulative_lo=1698,
            usb_cause_rxflvl_count=1,
            usb_c1_hs_count=1, usb_c1_total_count=1,
            usb_c1_max_cycles=1698, usb_c1_max_irq_id=0,
            usb_c1_max_pending=1 << 4, usb_c1_max_gintsts=1 << 4,
            usb_c1_cumulative_lo=1698,
            usb_c1_cause_rxflvl_count=1,
            usb_events_overlapping=1, adc_isr_with_usb=1,
            total_overlap_lo=1698,
            segment_t0_event_count=1, segment_t0_isr_count=1,
            segment_t0_overlap_lo=1698,
            t0_usb_count=1, t0_usb_total_lo=2037,
            t0_usb_max_cycles=2037, t0_usb_over1200_count=1,
            t0_no_usb_count=total - 1,
            t0_no_usb_total_lo=((total - 1) * 300) & 0xFFFFFFFF,
            t0_no_usb_total_hi=((total - 1) * 300) >> 32,
            t0_over_count=1,
            ring_latest_seq=1, ring_consumed_seq=1,
        )
        unobserved.discard("t0_usb_max_cycles")
        for prefix in ("usb", "usb_c1"):
            for name in ("max_cycles", "max_irq_id", "max_pending",
                         "max_gintsts"):
                unobserved.discard(f"{prefix}_{name}")
        for kind in ("first_t0_over", "max_t0"):
            block = {
                "valid": 1, "adc_seq": total, "reset_id": 2,
                "start_serial": 2, "entry_cycle": 100000,
                "first_t0_cycle": 102037,
                "first_gpio_pre_cycle": 102057,
                "exit_cycle": 106000, "t0_cycles": 2037,
                "entry_to_gpio_cycles": 2057, "isr_cycles": 6000,
                "uptime_ms": 100, "half_flag": 1, "boundary": 56,
                "legacy_count": 1, "total_count": 1,
                "publish_outcome": 1, "first_fault_relation": 0,
                "usb_class": 1, "usb_overlap_t0_cycles": 1698,
                "usb_overlap_total_cycles": 1698,
                "unclassified_cycles": 0, "usb_event_count": 1,
                "usb_omitted_count": 0, "missing_count": 0,
                "early_action": 3, "early_cause_bits": 0,
                "valid_mask_0": 0xFFFFFFFF,
                "valid_mask_1": 0x7F,
                "attempt0_t0_delta": 2037,
                "attempt0_t1_delta": 2183,
                "attempt0_adc_before": 49,
                "attempt0_adc_after": 49,
                "attempt0_gpio_before": 7,
                "attempt0_gpio_after": 7,
                "attempt0_odt": 1,
                "attempt0_cnt_before": 10,
                "attempt0_cnt_after": 69,
                "attempt0_valid_mask": 0x1FF,
                "usb0_seq": 1, "usb0_irq_id": 0,
                "usb0_entry_cycle": 100100,
                "usb0_exit_cycle": 101798,
                "usb0_gintsts": 1 << 4,
                "usb0_gintmsk": 0xFFFFFFFF,
                "usb0_pending": 1 << 4,
                "usb0_flags": 0x0B,
                "usb0_overlap_t0_cycles": 1698,
                "usb0_overlap_total_cycles": 1698,
                "usb0_ms_at_exit": 100,
            }
            for name, value in block.items():
                fields[f"{kind}_{name}"] = value
                unobserved.discard(f"{kind}_{name}")
            # prev-good / decision deltas unobtained inside the
            # block header mask (null, never zero).
            fields[f"{kind}_valid_mask_0"] = (
                0xFFFFFFFF & ~((1 << 12) | (1 << 13) | (1 << 14)))
            fields[f"{kind}_valid_mask_1"] = (
                0x7F & ~((1 << 3) | (1 << 4)))
    fields.update(overrides)
    masks = [0] * 28
    for index, name in enumerate(
            scan_rate_diag.MUX_PHASE_DIAG1_V1_FIELDS):
        if name not in unobserved:
            masks[index // 32] |= 1 << (index % 32)
    for i in range(28):
        fields[f"valid_mask_{i}"] = masks[i]
    return struct.pack(
        "<" + "I" * len(scan_rate_diag.MUX_PHASE_DIAG1_V1_FIELDS),
        *[fields[name] & 0xFFFFFFFF
          for name in scan_rate_diag.MUX_PHASE_DIAG1_V1_FIELDS],
    )


def mux_phase_diag1_v2_record_bytes(evidence=False, version=2,
                                    **overrides):
    """Synthetic Diag1 v2 aggregate, identity-consistent.

    evidence=True: one USB ISR, T0 2539, handler overlap 1700,
    occupied overlap 2200 (residuals 839/339), core 6000,
    post_core 500, inclusive 6500, C1 config serial 2
    1944/540 while current config is serial 3 432/0.
    """
    layout = scan_rate_diag.MUX_PHASE_DIAG1_LAYOUTS[version]
    names = layout[0]
    fields = {name: 0 for name in names}
    total = 479079
    fields.update(
        version=version,
        byte_length=layout[1],
        snapshot_id=5, diag_enabled=1, reset_id=2, start_serial=3,
        hclk_hz=216000000, pclk1_hz=54000000, pclk2_hz=108000000,
        tmr2_hz=216000000, adc_hz=27000000, period_n=432,
        compare_k=0, requested_delay_us=0,
        current_config_start_serial=3, current_config_reset_id=2,
        current_config_hclk_hz=216000000,
        current_config_pclk1_hz=54000000,
        current_config_pclk2_hz=108000000,
        current_config_tmr2_hz=216000000,
        current_config_adc_hz=27000000,
        current_config_period_n=432, current_config_compare_k=0,
        current_config_requested_delay_us=0,
        current_config_valid=1,
        c1_config_start_serial=2, c1_config_reset_id=2,
        c1_config_start_cycle=6000, c1_config_start_ms=60,
        c1_config_hclk_hz=216000000, c1_config_pclk1_hz=54000000,
        c1_config_pclk2_hz=108000000, c1_config_tmr2_hz=216000000,
        c1_config_adc_hz=27000000, c1_config_period_n=1944,
        c1_config_compare_k=540, c1_config_requested_delay_us=2,
        c1_config_valid=1,
        c1_active=0, c1_start_count=1, c1_end_count=1,
        c1_start_cycle=6000, c1_start_ms=60,
        c1_latest_start_cycle=6000, c1_latest_start_ms=60,
        c1_end_cycle=9000, c1_end_ms=90, c1_end_reason=2,
        nvic_prigroup=3, nvic_prio_dma1_ch1=1,
        nvic_prio_dma2_ch1=1, nvic_prio_systick=15,
        nvic_enable_otghs=1, nvic_enable_wkup=1,
        nvic_enable_dma1_ch1=1, nvic_enable_dma2_ch1=1,
        nvic_systick_tickint=1, nvic_systick_enable=1,
        nvic_snapshot_cycle=6000, nvic_snapshot_ms=60,
        otghs_clock_enabled=1, gint_read_enabled=1,
        crm_ahben1=0x20000000, mount_count=1,
        first_mount_cycle=5000, first_mount_ms=50,
        transition_total=1, transition0_type=0,
        transition0_cycle=5000, transition0_ms=50,
        transition0_valid_flags=5,
        adc_isr_count=total, t0_no_usb_count=total,
        t0_no_usb_total_lo=(total * 300) & 0xFFFFFFFF,
        t0_no_usb_total_hi=(total * 300) >> 32,
        t0_no_usb_max_cycles=500, usb_log_max_cycles=500,
        adc_finalize_max_cycles=400, adc_finalize_last_cycles=300,
        adc_core_max_cycles=6000, adc_inclusive_max_cycles=6500,
        adc_inclusive_max_adc_seq=total,
        adc_inclusive_max_core_cycles=6000,
        adc_inclusive_max_post_core_cycles=500,
        adc_inclusive_max_route=0,
        adc_route_normal_count=total,
        adc_route_normal_inclusive_max_cycles=6500,
    )
    if version >= 4:
        fields.update(
            deferred_queue_capacity=8, deferred_per_call_max=2,
            deferred_budget_cycles=8000,
            deferred_enqueued_count=1 if evidence else 0,
            deferred_processed_count=1 if evidence else 0,
            deferred_pending_count=0, deferred_dropped_count=0,
            deferred_pool_incomplete_count=0,
            deferred_expired_count=0, deferred_cutoff_count=0,
            deferred_cutoff_start_seq=0,
            deferred_fast_no_count=total - 1 if evidence else total,
            deferred_prio_unknown_count=0,
            deferred_queue_max_depth=1 if evidence else 0,
            deferred_processed_through_seq=total if evidence else 0,
            deferred_final_adc_seq=total,
            deferred_calls=1 if evidence else 0,
            deferred_budget_exhausted_count=0,
            deferred_max_cycles=900 if evidence else 0,
            deferred_last_cycles=800 if evidence else 0,
            deferred_total_lo=900 if evidence else 0,
            deferred_total_hi=0,
            deferred_max_residence_cycles=5000 if evidence else 0,
            deferred_max_residence_seq_diff=3 if evidence else 0,
            deferred_capture_max_cycles=400,
            deferred_capture_last_cycles=300,
        )
    unobserved = {
        "last_adc_exit_cycle", "last_adc_uptime_ms", "last_adc_seq",
        "adc_retry_inclusive_max_cycles",
    }
    unobserved.update(
        f"transition{i}_{name}" for i in range(1, 8)
        for name in ("type", "cycle", "ms", "valid_flags"))
    for prefix in ("usb", "usb_c1"):
        unobserved.update({
            f"{prefix}_max_cycles", f"{prefix}_max_irq_id",
            f"{prefix}_max_pending", f"{prefix}_max_gintsts",
            f"{prefix}_first_usbrst_seq",
            f"{prefix}_first_usbrst_cycle",
            f"{prefix}_first_usbrst_ms",
            f"{prefix}_first_enumdne_seq",
            f"{prefix}_first_enumdne_cycle",
            f"{prefix}_first_enumdne_ms",
        })
    unobserved.update({"t0_usb_max_cycles", "t0_unknown_max_cycles"})
    for route in scan_rate_diag.MUX_DIAG1_ROUTE_NAMES[1:]:
        unobserved.add(f"adc_route_{route}_inclusive_max_cycles")
    unobserved.update(
        name for name in names
        if any(name.startswith(f"{kind}_")
               for kind in scan_rate_diag.MUX_DIAG1_EVIDENCE_KINDS))
    if version >= 4:
        unobserved.update(
            name for name in names if name.startswith("first_ht_"))
    if version >= 5:
        unobserved.update(
            name for name in names
            if name.startswith("event_") or
            (name.startswith("path_") and not name.startswith("path_tail_mask_") and
             not name.endswith(("_count",
                                "_over_period_count"))))
    if version >= 6:
        unobserved.update(
            name for name in names
            if name.startswith("occ_") or
            (name.startswith("post_a2_") and
             name != "post_a2_enabled") or
            (name.startswith("primary_relation_") and
             name != "primary_relation_state"))
    if evidence:
        fields.update(
            usb_hs_count=1, usb_total_count=1, usb_max_cycles=1700,
            usb_max_irq_id=0, usb_max_pending=1 << 4,
            usb_max_gintsts=1 << 4, usb_cumulative_lo=1700,
            usb_cause_rxflvl_count=1, usb_dma1_active_count=1,
            usb_occupied_max_cycles=2200,
            usb_event_log_max_cycles=500,
            usb_occupied_cumulative_lo=2200,
            usb_log_cumulative_lo=500,
            usb_c1_hs_count=1, usb_c1_total_count=1,
            usb_c1_max_cycles=1700, usb_c1_max_irq_id=0,
            usb_c1_max_pending=1 << 4, usb_c1_max_gintsts=1 << 4,
            usb_c1_cumulative_lo=1700,
            usb_c1_cause_rxflvl_count=1,
            usb_c1_dma1_active_count=1,
            usb_c1_occupied_max_cycles=2200,
            usb_c1_event_log_max_cycles=500,
            usb_c1_occupied_cumulative_lo=2200,
            usb_c1_log_cumulative_lo=500,
            usb_events_overlapping=1, adc_isr_with_usb=1,
            total_overlap_lo=1700, segment_t0_event_count=1,
            segment_t0_isr_count=1, segment_t0_overlap_lo=1700,
            t0_usb_count=1, t0_usb_total_lo=2539,
            t0_usb_max_cycles=2539, t0_usb_over1200_count=1,
            t0_no_usb_count=total - 1,
            t0_no_usb_total_lo=((total - 1) * 300) & 0xFFFFFFFF,
            t0_no_usb_total_hi=((total - 1) * 300) >> 32,
            t0_over_count=1, ring_latest_seq=1, ring_consumed_seq=1,
            t0_raw_overlap_isr_count=1,
            t0_raw_overlap_event_count=1,
        )
        unobserved.discard("t0_usb_max_cycles")
        for prefix in ("usb", "usb_c1"):
            for name in ("max_cycles", "max_irq_id", "max_pending",
                         "max_gintsts"):
                unobserved.discard(f"{prefix}_{name}")
        for kind in ("first_t0_over", "max_t0"):
            block = {
                "valid": 1, "adc_seq": total, "reset_id": 2,
                "start_serial": 2, "entry_cycle": 100000,
                "first_t0_cycle": 102539,
                "first_gpio_pre_cycle": 102559,
                "exit_cycle": 106000, "t0_cycles": 2539,
                "entry_to_gpio_cycles": 2559, "isr_cycles": 6000,
                "uptime_ms": 100, "half_flag": 1, "boundary": 56,
                "legacy_count": 1, "total_count": 1,
                "publish_outcome": 1, "first_fault_relation": 0,
                "usb_class": 1, "usb_overlap_t0_cycles": 1700,
                "usb_overlap_total_cycles": 1700,
                "unclassified_cycles": 0, "usb_event_count": 1,
                "usb_omitted_count": 0, "missing_count": 0,
                "early_action": 3, "early_cause_bits": 0,
                "t0_handler_overlap_cycles": 1700,
                "t0_occupied_overlap_cycles": 2200,
                "t0_handler_residual_valid": 1,
                "t0_occupied_residual_valid": 1,
                "t0_residual_reason": 0, "usb_unknown_reason": 0,
                "contradiction_event_count": 0,
                "t0_handler_event_count": 1,
                "t0_occupied_event_count": 1,
                "core_cycles": 6000, "post_core_cycles": 500,
                "inclusive_cycles": 6500, "finalize_cycles": 400,
                "route": 0, "retry": 0,
                "unresolved_deadline_next_start": 0,
                "segment_unknown": 0,
                "c1_config_start_serial": 2,
                "c1_config_reset_id": 2,
                "c1_config_start_cycle": 6000,
                "c1_config_hclk_hz": 216000000,
                "c1_config_pclk1_hz": 54000000,
                "c1_config_pclk2_hz": 108000000,
                "c1_config_tmr2_hz": 216000000,
                "c1_config_adc_hz": 27000000,
                "c1_config_period_n": 1944,
                "c1_config_compare_k": 540,
                "c1_config_requested_delay_us": 2,
                "c1_config_valid": 1,
                **({"usb_evidence_candidate_count": 1,
                    "usb_stored_count": 1,
                    "usb_evidence_omitted_count": 0,
                    "t0_occupied_overlap_raw_cycles": 2200,
                    "t0_occupied_complete": 1}
                   if version >= 3 else {}),
                "attempt0_t0_delta": 2539,
                "attempt0_t1_delta": 2685,
                "attempt0_adc_before": 49, "attempt0_adc_after": 49,
                "attempt0_gpio_before": 7, "attempt0_gpio_after": 7,
                "attempt0_odt": 1, "attempt0_cnt_before": 10,
                "attempt0_cnt_after": 69,
                "attempt0_valid_mask": 0x1FF,
                "usb0_seq": 1, "usb0_irq_id": 0,
                "usb0_entry_cycle": 100339,
                "usb0_exit_cycle": 102039,
                "usb0_gintsts": 1 << 4,
                "usb0_gintmsk": 0xFFFFFFFF,
                "usb0_pending": 1 << 4,
                "usb0_flags": 0xFB,
                "usb0_overlap_t0_cycles": 1700,
                "usb0_overlap_total_cycles": 1700,
                "usb0_ms_at_exit": 100,
                "usb0_log_end_cycle": 102539,
                "usb0_overlap_t0_handler_cycles": 1700,
                "usb0_overlap_t0_occupied_cycles": 2200,
            }
            for name, value in block.items():
                fields[f"{kind}_{name}"] = value
                unobserved.discard(f"{kind}_{name}")
            if version >= 4:
                for name, value in (
                        ("capture_cycles", 350),
                        ("deferred_cycles", 900),
                        ("reason_mask", 0x19),
                        ("usb_captured_count", 1)):
                    fields[f"{kind}_{name}"] = value
                    unobserved.discard(f"{kind}_{name}")
            header = layout[4]
            masks = [0, 0, 0]
            for index, name in enumerate(header):
                if (name in block
                        and not (version >= 4
                                 and name == "finalize_cycles")) \
                        or name.startswith("valid_mask_"):
                    masks[index // 32] |= 1 << (index % 32)
            for i in range(3):
                fields[f"{kind}_valid_mask_{i}"] = masks[i]
                unobserved.discard(f"{kind}_valid_mask_{i}")
    unobserved.update(overrides.pop("_unobserved", ()))
    unobserved.difference_update(overrides.pop("_observed", ()))
    fields.update(overrides)
    masks = [0] * layout[3]
    segments = []
    if version >= 4:
        segments.append((
            len(scan_rate_diag.MUX_PHASE_DIAG1_V3_FIELDS),
            len(scan_rate_diag.MUX_PHASE_DIAG1_V4_TAIL_FIELDS),
            [0, 0, 0], "deferred_tail_mask_"))
    if version >= 5:
        segments.append((
            len(scan_rate_diag.MUX_PHASE_DIAG1_V4_FIELDS),
            len(scan_rate_diag.MUX_PHASE_DIAG1_V5_TAIL_FIELDS),
            [0, 0, 0, 0], "path_tail_mask_"))
    if version >= 6:
        segments.append((
            len(scan_rate_diag.MUX_PHASE_DIAG1_V5_FIELDS),
            len(scan_rate_diag.MUX_PHASE_DIAG1_V6_TAIL_FIELDS),
            [0] * 9, "fix7_tail_mask_"))
    for index, name in enumerate(names):
        if name in unobserved:
            continue
        placed = False
        for seg_start, seg_len, seg_masks, _prefix in segments:
            if seg_start <= index < seg_start + seg_len:
                offset = index - seg_start
                seg_masks[offset // 32] |= 1 << (offset % 32)
                placed = True
                break
        if not placed:
            masks[index // 32] |= 1 << (index % 32)
    for i in range(layout[3]):
        fields[f"valid_mask_{i}"] = masks[i]
    for _start, _len, seg_masks, prefix in segments:
        for i, mask in enumerate(seg_masks):
            fields[f"{prefix}{i}"] = mask
    return struct.pack(
        "<" + "I" * len(names),
        *[fields[name] & 0xFFFFFFFF for name in names],
    )


def mux_phase_diag1_v3_record_bytes(evidence=False, **overrides):
    return mux_phase_diag1_v2_record_bytes(
        evidence=evidence, version=3, **overrides)


def mux_phase_diag1_v4_record_bytes(evidence=False, **overrides):
    return mux_phase_diag1_v2_record_bytes(
        evidence=evidence, version=4, **overrides)


def mux_phase_diag1_v5_record_bytes(evidence=False, **overrides):
    return mux_phase_diag1_v2_record_bytes(
        evidence=evidence, version=5, **overrides)


def mux_phase_diag1_v6_record_bytes(evidence=False, **overrides):
    return mux_phase_diag1_v2_record_bytes(
        evidence=evidence, version=6, **overrides)


class FakeMuxPhaseDevice:
    """Scripted phase-aggregate device (ops 8/9, B1.1 ext 10/11)."""

    def __init__(self, record=None, unsupported=False, allow=0,
                 corrupt_page=None, ext="unsupported",
                 ext_record=None, ext_corrupt_page=None,
                 query_features=0x1F, query_reset_id=2,
                 query_response=None, retry="unsupported",
                 retry_record=None, retry_corrupt_page=None,
                 b13="unsupported", b13_record=None,
                 b13_corrupt_page=None, b13_profile=1,
                 diag1="unsupported", diag1_record=None,
                 diag1_corrupt_page=None, diag1_version=1):
        self.record = (record if record is not None
                       else mux_phase_record_bytes())
        self.unsupported = unsupported
        self.allow = allow
        self.corrupt_page = corrupt_page
        self.ext = ext
        self.ext_record = (ext_record if ext_record is not None
                           else mux_phase_ext_record_bytes())
        self.ext_corrupt_page = ext_corrupt_page
        # Follow-up QUERY after an op-10 255: old firmware by
        # default (no phase-ext feature bit, same reset_id).
        self.query_features = query_features
        self.query_reset_id = query_reset_id
        self.query_response = query_response
        self.retry = retry
        self.retry_record = (retry_record if retry_record is not None
                             else mux_phase_retry_record_bytes())
        self.retry_corrupt_page = retry_corrupt_page
        self.b13 = b13
        self.b13_record = (b13_record if b13_record is not None
                           else mux_phase_b13_record_bytes())
        self.b13_corrupt_page = b13_corrupt_page
        self.b13_profile = b13_profile
        self.diag1 = diag1
        self.diag1_record = (diag1_record if diag1_record is not None
                             else mux_phase_diag1_record_bytes(
                                 evidence=True))
        self.diag1_corrupt_page = diag1_corrupt_page
        self.diag1_version = diag1_version
        self.ops = []
        self.queue = []

    def write(self, report):
        if self.unsupported:
            self.queue.append(bytes([255]) + bytes(63))
            return len(report)
        payload = report[2:]
        op = payload[0]
        self.ops.append(op)
        if op == 0:
            if self.query_response is not None:
                self.queue.append(self.query_response)
            else:
                self.queue.append(mux_control_response(
                    0, reset_id=self.query_reset_id,
                    features=self.query_features))
        elif op == 8:
            data = struct.pack(
                "<IIIIII", 1, scan_rate_diag.MUX_PHASE_AGG_BYTES,
                scan_rate_diag.MUX_PHASE_AGG_PAGE_COUNT, 5, self.allow, 1,
            )
            self.queue.append(mux_response(
                op, data, page_index=0,
                page_count=scan_rate_diag.MUX_PHASE_AGG_PAGE_COUNT,
                snapshot_id=5, reset_id=2))
        elif op == 9:
            page_index, expected_id = struct.unpack_from(
                "<HI", payload, 1)
            assert expected_id == 5
            header_id = expected_id
            if self.corrupt_page == page_index:
                header_id = expected_id + 9
            start = page_index * 47
            data = self.record[start:start + 47]
            self.queue.append(mux_response(
                op, data, page_index=page_index,
                page_count=scan_rate_diag.MUX_PHASE_AGG_PAGE_COUNT,
                snapshot_id=header_id, reset_id=2,
                data_bytes=len(data)))
        elif op == 10:
            if self.ext == "unsupported":
                self.queue.append(bytes([255]) + bytes(63))
            else:
                data = struct.pack(
                    "<IIIIII", 1,
                    scan_rate_diag.MUX_PHASE_EXT_AGG_BYTES,
                    scan_rate_diag.MUX_PHASE_EXT_AGG_PAGE_COUNT, 5, 0, 1,
                )
                self.queue.append(mux_response(
                    op, data, page_index=0,
                    page_count=scan_rate_diag.MUX_PHASE_EXT_AGG_PAGE_COUNT,
                    snapshot_id=5, reset_id=2))
        elif op == 11:
            page_index, expected_id = struct.unpack_from(
                "<HI", payload, 1)
            assert expected_id == 5
            header_id = expected_id
            if self.ext_corrupt_page == page_index:
                header_id = expected_id + 9
            start = page_index * 47
            data = self.ext_record[start:start + 47]
            self.queue.append(mux_response(
                op, data, page_index=page_index,
                page_count=scan_rate_diag.MUX_PHASE_EXT_AGG_PAGE_COUNT,
                snapshot_id=header_id, reset_id=2,
                data_bytes=len(data)))
        elif op == 12:
            if self.retry != "ok":
                self.queue.append(bytes([255]) + bytes(63))
            else:
                data = struct.pack(
                    "<IIIIII", 1,
                    scan_rate_diag.MUX_PHASE_RETRY_AGG_BYTES,
                    scan_rate_diag.MUX_PHASE_RETRY_AGG_PAGE_COUNT,
                    5, 1, 1,
                )
                self.queue.append(mux_response(
                    op, data, page_index=0,
                    page_count=
                    scan_rate_diag.MUX_PHASE_RETRY_AGG_PAGE_COUNT,
                    snapshot_id=5, reset_id=2))
        elif op == 13:
            page_index, expected_id = struct.unpack_from(
                "<HI", payload, 1)
            assert expected_id == 5
            header_id = expected_id
            if self.retry_corrupt_page == page_index:
                header_id = expected_id + 9
            start = page_index * 47
            data = self.retry_record[start:start + 47]
            self.queue.append(mux_response(
                op, data, page_index=page_index,
                page_count=scan_rate_diag.MUX_PHASE_RETRY_AGG_PAGE_COUNT,
                snapshot_id=header_id, reset_id=2,
                data_bytes=len(data)))
        elif op == 14:
            if self.b13 != "ok":
                self.queue.append(bytes([255]) + bytes(63))
            else:
                data = struct.pack(
                    "<IIIIII", 1,
                    scan_rate_diag.MUX_PHASE_B13_AGG_BYTES,
                    scan_rate_diag.MUX_PHASE_B13_AGG_PAGE_COUNT,
                    5, self.b13_profile, 1,
                )
                self.queue.append(mux_response(
                    op, data, page_index=0,
                    page_count=
                    scan_rate_diag.MUX_PHASE_B13_AGG_PAGE_COUNT,
                    snapshot_id=5, reset_id=2))
        elif op == 15:
            page_index, expected_id = struct.unpack_from(
                "<HI", payload, 1)
            assert expected_id == 5
            header_id = expected_id
            if self.b13_corrupt_page == page_index:
                header_id = expected_id + 9
            start = page_index * 47
            data = self.b13_record[start:start + 47]
            self.queue.append(mux_response(
                op, data, page_index=page_index,
                page_count=scan_rate_diag.MUX_PHASE_B13_AGG_PAGE_COUNT,
                snapshot_id=header_id, reset_id=2,
                data_bytes=len(data)))
        elif op == 16:
            if self.diag1 != "ok":
                self.queue.append(bytes([255]) + bytes(63))
            else:
                layout = scan_rate_diag.MUX_PHASE_DIAG1_LAYOUTS.get(
                    self.diag1_version, (None, 3580, 77))
                data = struct.pack(
                    "<IIIIII", self.diag1_version, layout[1],
                    layout[2], 5, 1, 1,
                )
                self.queue.append(mux_response(
                    op, data, page_index=0, page_count=layout[2],
                    snapshot_id=5, reset_id=2))
        elif op == 17:
            page_index, expected_id = struct.unpack_from(
                "<HI", payload, 1)
            assert expected_id == 5
            header_id = expected_id
            if self.diag1_corrupt_page == page_index:
                header_id = expected_id + 9
            start = page_index * 47
            data = self.diag1_record[start:start + 47]
            layout = scan_rate_diag.MUX_PHASE_DIAG1_LAYOUTS.get(
                    self.diag1_version, (None, 3580, 77))
            self.queue.append(mux_response(
                op, data, page_index=page_index,
                page_count=layout[2],
                snapshot_id=header_id, reset_id=2,
                data_bytes=len(data)))
        else:
            raise AssertionError(f"unexpected op {op}")
        return len(report)

    def read(self, size, timeout_ms):
        return self.queue.pop(0)


class ScanMuxPhaseTest(unittest.TestCase):
    def phase_args(self, **overrides):
        args = SimpleNamespace(mux_phase=True)
        for name, value in overrides.items():
            setattr(args, name, value)
        return args

    def test_phase_fetch_and_print_b1(self):
        device = FakeMuxPhaseDevice()
        result = scan_rate_diag.fetch_mux_phase(device)
        self.assertEqual(
            device.ops,
            [8] + [9] * scan_rate_diag.MUX_PHASE_AGG_PAGE_COUNT
            + [10, 0])
        # Old firmware: op-10 255 resolved by one QUERY (same
        # reset_id, no phase-ext bit) as unsupported, never zero
        # counters.
        self.assertEqual(result["ext"]["status"], "unsupported")
        self.assertEqual(result["ext"]["reason"],
                         "mux_phase_ext_unsupported")
        self.assertNotIn("record", result["ext"])
        # The same QUERY decides retry support: unsupported, and
        # op 12 is never sent to old firmware.
        self.assertEqual(result["retry"]["status"], "unsupported")
        self.assertNotIn("record", result["retry"])
        self.assertNotIn(12, device.ops)
        record = result["record"]
        self.assertEqual(record["total_comparisons"], 479079)
        self.assertEqual(record["one_step_phase_candidates"], 1)
        self.assertEqual(record["continuity_unknown"], 1)
        self.assertEqual(record["one_step_adopted"], 0)
        # Unmeasured values are null, never zero.
        self.assertIsNone(record["irq_disable_max_cycles"])
        self.assertEqual(record["first_mismatch_selected_attempt"], 0)
        self.assertEqual(record["first_mismatch_curr_position"], 1)
        stdout = io.StringIO()
        with redirect_stdout(stdout):
            exit_code = scan_rate_diag.run_mux_phase_mode(
                FakeMuxPhaseDevice(), self.phase_args())
        self.assertEqual(exit_code, 0)
        output = stdout.getvalue()
        self.assertIn("B1 comparison", output)
        self.assertIn("one_step_phase_candidates=1", output)
        self.assertIn("continuity_unknown=1", output)
        self.assertIn("irq_disable_max_cycles=not measured", output)
        self.assertIn("first_mismatch:", output)
        self.assertIn("CONTINUITY_UNKNOWN", output)

    def test_phase_b2_adopted_and_cross_not_measured(self):
        record = mux_phase_record_bytes(
            allow_one_step=1,
            legacy_comparison_active=0,
            both_accept=0,
            both_reject=0,
            one_step_selected=1,
            one_step_adopted=1,
            continuity_confirmed=1,
            continuity_unknown=0,
            reject_count_continuity_unknown=0,
        )
        device = FakeMuxPhaseDevice(record=record, allow=1)
        stdout = io.StringIO()
        with redirect_stdout(stdout):
            exit_code = scan_rate_diag.run_mux_phase_mode(
                device, self.phase_args())
        self.assertEqual(exit_code, 0)
        output = stdout.getvalue()
        self.assertIn("B2 experiment", output)
        self.assertIn("one_step_adopted=1", output)
        self.assertIn("cross counts: not measured", output)

    def test_phase_json_written(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "phase.json")
            stdout = io.StringIO()
            with redirect_stdout(stdout):
                exit_code = scan_rate_diag.run_mux_phase_mode(
                    FakeMuxPhaseDevice(),
                    self.phase_args(phase_json=path))
            self.assertEqual(exit_code, 0)
            with open(path, encoding="utf-8") as f:
                import json
                obj = json.load(f)
        self.assertEqual(obj["record"]["total_comparisons"], 479079)
        self.assertIsNone(obj["record"]["irq_disable_max_cycles"])

    def test_phase_unsupported_is_nonzero_not_zero(self):
        stdout, stderr = io.StringIO(), io.StringIO()
        with redirect_stdout(stdout), redirect_stderr(stderr):
            exit_code = scan_rate_diag.run_mux_phase_mode(
                FakeMuxPhaseDevice(unsupported=True), self.phase_args())
        self.assertEqual(exit_code, 1)
        self.assertIn("mux_phase_unsupported", stderr.getvalue())
        self.assertNotIn("total_comparisons=0", stdout.getvalue())

    def test_phase_corrupt_is_nonzero(self):
        for device, reason in (
            (FakeMuxPhaseDevice(corrupt_page=2),
             "phase_snapshot_id_mismatch"),
            (FakeMuxPhaseDevice(
                record=mux_phase_record_bytes(both_accept=1)),
             "corrupt_phase_record"),
            (FakeMuxPhaseDevice(
                record=mux_phase_record_bytes(version=2)),
             "unsupported_phase_version"),
            (FakeMuxPhaseDevice(
                record=mux_phase_record_bytes(one_step_adopted=9)),
             "corrupt_phase_record"),
        ):
            with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
                scan_rate_diag.fetch_mux_phase(device)
            self.assertEqual(ctx.exception.reason, reason)

    def test_phase_field_table_matches_firmware_header(self):
        import re
        header = os.path.join(
            os.path.dirname(os.path.abspath(__file__)), "..", "include",
            "mux_dma.h")
        with open(header, encoding="utf-8") as f:
            lines = f.read().splitlines()
        names = []
        previous = ""
        for line in lines:
            match = re.match(r"\s+MUX_DMA_FP_([A-Z0-9_]+)", line)
            # Skip assignment right-hand sides on continuation lines.
            if match and not previous.rstrip().endswith("="):
                names.append(match.group(1).lower())
            previous = line
        self.assertEqual(names[-1], "fields")
        expanded = []
        for name in names[:-1]:
            if name.endswith("_block"):
                prefix = name[:-len("_block")]
                expanded.extend(
                    f"{prefix}_{field}"
                    for field in scan_rate_diag.MUX_PHASE_BLOCK_FIELDS)
            elif name == "retry_counts":
                expanded.extend(
                    f"retry_count_{category}"
                    for category in
                    scan_rate_diag.MUX_PHASE_RETRY_CATEGORY_NAMES)
            elif name == "reject_reason_counts":
                expanded.extend(
                    "reject_count_"
                    + scan_rate_diag.MUX_PHASE_REJECT_REASON_NAMES[i]
                    .lower()
                    for i in range(
                        len(scan_rate_diag.MUX_PHASE_REJECT_REASON_NAMES)))
            else:
                expanded.append(name)
        self.assertEqual(expanded, list(scan_rate_diag.MUX_PHASE_FIELDS))

    def test_phase_ext_fetch_print_and_json(self):
        device = FakeMuxPhaseDevice(ext="ok")
        result = scan_rate_diag.fetch_mux_phase(device)
        self.assertEqual(
            device.ops,
            [8] + [9] * scan_rate_diag.MUX_PHASE_AGG_PAGE_COUNT
            + [10] + [11] * scan_rate_diag.MUX_PHASE_EXT_AGG_PAGE_COUNT
            + [0])  # retry support QUERY; old fw -> unsupported
        self.assertEqual(result["retry"]["status"], "unsupported")
        self.assertNotIn("record", result["retry"])
        ext = result["ext"]
        self.assertEqual(ext["status"], "ok")
        record = ext["record"]
        self.assertEqual(record["step0_candidates"], 1)
        self.assertEqual(record["step0_adopted"], 0)
        self.assertEqual(record["allow_step0_complete"], 0)
        self.assertEqual(record["comparison_retry_enabled"], 1)
        self.assertEqual(
            record["entry_gpio_median_bucket_upper_cycles"], 400)
        self.assertEqual(
            record["entry_gpio_p99_bucket_upper_cycles"], 1200)
        self.assertIsNone(record["first_step0_selected_attempt"])
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "phase.json")
            stdout = io.StringIO()
            with redirect_stdout(stdout):
                exit_code = scan_rate_diag.run_mux_phase_mode(
                    FakeMuxPhaseDevice(ext="ok"),
                    self.phase_args(phase_json=path))
            self.assertEqual(exit_code, 0)
            self.assertIn("step0_candidates=1", stdout.getvalue())
            self.assertIn("STEP0_COMPLETE", stdout.getvalue())
            with open(path, encoding="utf-8") as f:
                import json
                obj = json.load(f)
        self.assertEqual(obj["ext"]["record"]["step0_candidates"], 1)

    def test_phase_ext_corrupt_saves_partial_and_nonzero(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "phase.json")
            stdout, stderr = io.StringIO(), io.StringIO()
            with redirect_stdout(stdout), redirect_stderr(stderr):
                exit_code = scan_rate_diag.run_mux_phase_mode(
                    FakeMuxPhaseDevice(ext="ok", ext_corrupt_page=1),
                    self.phase_args(phase_json=path))
            self.assertEqual(exit_code, 1)
            self.assertIn("phase_ext_snapshot_id_mismatch",
                          stderr.getvalue())
            with open(path, encoding="utf-8") as f:
                import json
                obj = json.load(f)
        # Obtained phase data saved; corruption explicit.
        self.assertEqual(obj["record"]["total_comparisons"], 479079)
        self.assertEqual(obj["ext"]["status"], "corrupt")

    def test_phase_ext_field_table_matches_firmware_header(self):
        import re
        header = os.path.join(
            os.path.dirname(os.path.abspath(__file__)), "..", "include",
            "mux_dma.h")
        with open(header, encoding="utf-8") as f:
            text = f.read()
        enum_text = text[text.index("MUX_DMA_PX_VERSION = 0"):]
        names = ["VERSION"]
        previous = ""
        for line in enum_text.splitlines()[1:]:
            match = re.match(r"\s+MUX_DMA_PX_([A-Z0-9_]+)", line)
            if match and not previous.rstrip().endswith(("=", "+")):
                names.append(match.group(1))
                if match.group(1) == "FIELDS":
                    break
            previous = line
        self.assertEqual(names[-1], "FIELDS")
        # Expand the counted ranges the header declares by offset.
        expanded = []
        for name in names[:-1]:
            lower = name.lower()
            if lower == "entry_gpio_buckets":
                expanded.extend(f"entry_gpio_bucket{i}" for i in range(6))
            elif lower == "path_counts":
                expanded.extend(
                    f"path_{n}_count"
                    for n in scan_rate_diag.MUX_PHASE_PATH_NAMES)
            elif lower == "path_max_cycles":
                expanded.extend(
                    f"path_{n}_max_cycles"
                    for n in scan_rate_diag.MUX_PHASE_PATH_NAMES)
            elif lower == "path_over_period":
                expanded.extend(
                    f"path_{n}_over_period"
                    for n in scan_rate_diag.MUX_PHASE_PATH_NAMES)
            elif lower == "first_step0_block":
                expanded.extend(
                    f"first_step0_{field}"
                    for field in scan_rate_diag.MUX_PHASE_BLOCK_FIELDS)
            else:
                expanded.append(lower)
        self.assertEqual(expanded,
                         list(scan_rate_diag.MUX_PHASE_EXT_FIELDS))

    def test_phase_ext_same_id_counter_mismatch_is_corrupt(self):
        # Same snapshot_id, normal 0 candidates vs extension 1:
        # different generations (old firmware re-aggregating at
        # op 10) must be detected, JSON kept, exit nonzero.
        device = FakeMuxPhaseDevice(
            ext="ok",
            record=mux_phase_record_bytes(
                one_step_phase_candidates=0,
                continuity_unknown=0,
                reject_count_continuity_unknown=0,
            ),
        )
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.fetch_mux_phase(device)
        self.assertEqual(ctx.exception.reason, "phase_ext_inconsistent")
        partial = ctx.exception.partial
        self.assertEqual(
            partial["record"]["one_step_phase_candidates"], 0)
        self.assertEqual(
            partial["ext"]["record"]["one_step_candidates"], 1)
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "phase.json")
            stdout, stderr = io.StringIO(), io.StringIO()
            with redirect_stdout(stdout), redirect_stderr(stderr):
                exit_code = scan_rate_diag.run_mux_phase_mode(
                    FakeMuxPhaseDevice(
                        ext="ok",
                        record=mux_phase_record_bytes(
                            one_step_phase_candidates=0,
                            continuity_unknown=0,
                            reject_count_continuity_unknown=0,
                        ),
                    ),
                    self.phase_args(phase_json=path))
            self.assertEqual(exit_code, 1)
            self.assertIn("phase_ext_inconsistent", stderr.getvalue())
            with open(path, encoding="utf-8") as f:
                import json
                obj = json.load(f)
        self.assertEqual(obj["ext"]["record"]["one_step_candidates"], 1)

    def test_phase_ext_actual_c_responses_decode_consistent(self):
        # Decode real C op 8/9/10/11 responses: op 8 commits both
        # records at 0 candidates, a live candidate is added, then
        # op 10/11 must still serve the committed 0.
        import shutil
        import subprocess
        gcc = shutil.which("gcc") or shutil.which("cc")
        if gcc is None:
            self.skipTest("no C compiler for the firmware harness")
        root = os.path.join(
            os.path.dirname(os.path.abspath(__file__)), "..")
        harness = r"""
#include <stdio.h>
#include <string.h>
#include "mux_dma.h"
static uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
static void emit(void) { fwrite(payload, 1, sizeof(payload), stdout); }
int main(void) {
  mux_dma_init();
  if (!mux_dma_command_phase_snapshot(2u, 3u, payload)) return 1;
  emit();
  uint32_t id = payload[8] | (payload[9] << 8) |
                ((uint32_t)payload[10] << 16) |
                ((uint32_t)payload[11] << 24);
  for (uint16_t page = 0; page < MUX_DMA_PHASE_AGG_PAGES; page++) {
    if (!mux_dma_command_phase_page(page, id, payload)) return 2;
    emit();
  }
  mux_dma_state.phase_one_step_candidates++;
  mux_dma_state.phase_agg_seq += 2u;
  if (!mux_dma_command_phase_ext_snapshot(payload)) return 3;
  emit();
  for (uint16_t page = 0; page < MUX_DMA_PHASE_EXT_AGG_PAGES;
       page++) {
    if (!mux_dma_command_phase_ext_page(page, id, payload)) return 4;
    emit();
  }
  if (!mux_dma_command_query(payload)) return 5;
  emit();
  if (!mux_dma_command_phase_retry_snapshot(payload)) return 6;
  emit();
  for (uint16_t page = 0; page < MUX_DMA_PHASE_RETRY_AGG_PAGES;
       page++) {
    if (!mux_dma_command_phase_retry_page(page, id, payload)) return 7;
    emit();
  }
  if (!mux_dma_command_phase_b13_snapshot(payload)) return 8;
  emit();
  for (uint16_t page = 0; page < MUX_DMA_PHASE_B13_AGG_PAGES;
       page++) {
    if (!mux_dma_command_phase_b13_page(page, id, payload)) return 9;
    emit();
  }
  return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            src = os.path.join(tmp, "harness.c")
            exe = os.path.join(tmp, "harness")
            with open(src, "w", encoding="utf-8") as f:
                f.write(harness)
            subprocess.run(
                [gcc, "-I", os.path.join(root, "include"),
                 "-DHMK_ADC_MUX_TIMER_DMA=1",
                 "-DHMK_16K_EXPERIMENT_BOARD=1",
                 src, os.path.join(root, "src", "mux_dma.c"),
                 "-o", exe],
                check=True, capture_output=True)
            frames = subprocess.run(
                [exe], check=True, capture_output=True).stdout
        payload_bytes = 63
        self.assertEqual(len(frames) % payload_bytes, 0)
        queue = [
            bytes([172]) + frames[i:i + payload_bytes]
            for i in range(0, len(frames), payload_bytes)
        ]

        class ReplayDevice:
            def __init__(self, queue):
                self.queue = list(queue)
                self.ops = []

            def write(self, report):
                self.ops.append(report[2])
                return len(report)

            def read(self, size, timeout_ms):
                return self.queue.pop(0)

        device = ReplayDevice(queue)
        result = scan_rate_diag.fetch_mux_phase(device)
        self.assertEqual(result["ext"]["status"], "ok")
        self.assertEqual(
            result["record"]["one_step_phase_candidates"], 0)
        self.assertEqual(
            result["ext"]["record"]["one_step_candidates"], 0)
        self.assertEqual(result["info"]["snapshot_id"],
                         result["ext"]["info"]["snapshot_id"])
        self.assertEqual(result["info"]["reset_id"],
                         result["ext"]["info"]["reset_id"])
        # B1.2: the same committed generation serves the retry
        # record after the support QUERY.
        self.assertEqual(result["retry"]["status"], "ok")
        self.assertEqual(result["info"]["snapshot_id"],
                         result["retry"]["info"]["snapshot_id"])
        self.assertEqual(result["retry"]["record"]["identities_ok"], 1)
        # B1.3: same generation serves the profile/retry-follow
        # record; normal build segments are null.
        self.assertEqual(result["b13"]["status"], "ok")
        self.assertEqual(result["info"]["snapshot_id"],
                         result["b13"]["info"]["snapshot_id"])
        self.assertEqual(result["b13"]["record"]["profile_enabled"], 0)
        self.assertIsNone(
            result["b13"]["record"]["segment_t0_entry_to_first_obs_count"])

    def test_phase_ext_op10_255_branches(self):
        # Fix2 P1 table: only same-reset + no feature bit is the
        # old-firmware unsupported case (exit zero); every other
        # op-10 255 keeps the normal record and exits nonzero.
        cases = (
            # (device kwargs, reason, exit code)
            (dict(query_reset_id=3),
             "phase_snapshot_invalidated_by_reset", 1),
            (dict(query_features=0x1F | scan_rate_diag.MUX_FEATURE_PHASE_EXT),
             "phase_ext_snapshot_unavailable", 1),
            (dict(query_response=bytes([255]) + bytes(63)),
             "phase_ext_query_failed", 1),
            (dict(query_response=mux_control_response(
                0, reset_id=2, features=0x1F, snapshot_bytes=64)),
             "phase_ext_query_failed", 1),
            (dict(), "mux_phase_ext_unsupported", 0),
        )
        for kwargs, reason, expected_exit in cases:
            device = FakeMuxPhaseDevice(**kwargs)
            with tempfile.TemporaryDirectory() as tmp:
                path = os.path.join(tmp, "phase.json")
                stdout, stderr = io.StringIO(), io.StringIO()
                with redirect_stdout(stdout), redirect_stderr(stderr):
                    exit_code = scan_rate_diag.run_mux_phase_mode(
                        device, self.phase_args(phase_json=path))
                with open(path, encoding="utf-8") as f:
                    import json
                    obj = json.load(f)
            self.assertEqual(exit_code, expected_exit, reason)
            # Exactly one follow-up QUERY, no op-8 reissue/RESET.
            self.assertEqual(device.ops.count(0), 1, reason)
            self.assertEqual(device.ops.count(8), 1, reason)
            self.assertNotIn(1, device.ops, reason)
            self.assertEqual(obj["record"]["total_comparisons"], 479079)
            self.assertEqual(obj["ext"]["reason"], reason)
            self.assertNotIn("record", obj["ext"])
            if reason == "phase_snapshot_invalidated_by_reset":
                self.assertEqual(obj["ext"]["snapshot_reset_id"], 2)
                self.assertEqual(obj["ext"]["current_reset_id"], 3)
                self.assertIn(reason, stderr.getvalue())

    def test_phase_continuity_above_candidates_still_corrupt(self):
        # Fix2 P0 guard stays: normal continuity exceeding the
        # one-step candidate count is rejected, not truncated.
        device = FakeMuxPhaseDevice(
            record=mux_phase_record_bytes(
                one_step_phase_candidates=0,
                continuity_confirmed=1,
                continuity_unknown=0,
                reject_count_continuity_unknown=0,
            ),
            ext="ok",
        )
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.fetch_mux_phase(device)
        self.assertEqual(ctx.exception.reason, "corrupt_phase_record")

    def test_phase_retry_fetch_print_and_json(self):
        features = (0x1F | scan_rate_diag.MUX_FEATURE_PHASE_EXT
                    | scan_rate_diag.MUX_FEATURE_PHASE_RETRY)
        device = FakeMuxPhaseDevice(ext="ok", retry="ok",
                                    query_features=features)
        result = scan_rate_diag.fetch_mux_phase(device)
        self.assertEqual(
            device.ops,
            [8] + [9] * scan_rate_diag.MUX_PHASE_AGG_PAGE_COUNT
            + [10] + [11] * scan_rate_diag.MUX_PHASE_EXT_AGG_PAGE_COUNT
            + [0, 12]
            + [13] * scan_rate_diag.MUX_PHASE_RETRY_AGG_PAGE_COUNT)
        retry = result["retry"]
        self.assertEqual(retry["status"], "ok")
        self.assertEqual(retry["info"]["snapshot_id"], 5)
        record = retry["record"]
        self.assertEqual(record["requested"], 3)
        self.assertEqual(record["executed"], 2)
        self.assertEqual(record["recovered"], 1)
        self.assertEqual(record["skipped_cap"], 1)
        self.assertEqual(record["identities_ok"], 1)
        self.assertAlmostEqual(record["execution_rate"], 2 / 3)
        self.assertAlmostEqual(record["recovery_rate"], 0.5)
        self.assertEqual(record["post_old_only_ppm"], 0.0)
        self.assertIsNone(record["skipped_other_detail"])
        self.assertEqual(record["first_recovered_valid"], 1)
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "phase.json")
            stdout = io.StringIO()
            with redirect_stdout(stdout):
                exit_code = scan_rate_diag.run_mux_phase_mode(
                    FakeMuxPhaseDevice(ext="ok", retry="ok",
                                       query_features=features),
                    self.phase_args(phase_json=path))
            self.assertEqual(exit_code, 0)
            self.assertIn("phase_retry", stdout.getvalue())
            self.assertIn("requested=3", stdout.getvalue())
            with open(path, encoding="utf-8") as f:
                import json
                obj = json.load(f)
        self.assertEqual(obj["retry"]["record"]["requested"], 3)

    def test_phase_retry_field_table_matches_firmware_header(self):
        import re
        header = os.path.join(
            os.path.dirname(os.path.abspath(__file__)), "..", "include",
            "mux_dma.h")
        with open(header, encoding="utf-8") as f:
            text = f.read()
        enum_text = text[text.index("MUX_DMA_PR_VERSION = 0"):]
        names = ["VERSION"]
        previous = ""
        for line in enum_text.splitlines()[1:]:
            match = re.match(r"\s+MUX_DMA_PR_([A-Z0-9_]+)", line)
            if match and not previous.rstrip().endswith(("=", "+")):
                names.append(match.group(1))
                if match.group(1) == "FIELDS":
                    break
            previous = line
        self.assertEqual(names[-1], "FIELDS")
        expanded = []
        for name in names[:-1]:
            lower = name.lower()
            if lower == "pre_old_only_reject_counts":
                expanded.extend(
                    "pre_old_only_reject_"
                    + scan_rate_diag.MUX_PHASE_REJECT_REASON_NAMES[i]
                    .lower()
                    for i in range(
                        len(scan_rate_diag
                            .MUX_PHASE_REJECT_REASON_NAMES)))
            elif lower == "post_old_only_reject_counts":
                expanded.extend(
                    "post_old_only_reject_"
                    + scan_rate_diag.MUX_PHASE_REJECT_REASON_NAMES[i]
                    .lower()
                    for i in range(
                        len(scan_rate_diag
                            .MUX_PHASE_REJECT_REASON_NAMES)))
            elif lower == "entry_gpio_over1200_route":
                expanded.extend(
                    f"entry_gpio_over1200_{n}"
                    for n in scan_rate_diag.MUX_PHASE_PATH_NAMES[:4])
            elif lower in ("first_skipped_block",
                           "first_unresolved_block",
                           "first_recovered_block"):
                prefix = lower[:-len("_block")]
                expanded.extend(
                    f"{prefix}_{field}"
                    for field in
                    scan_rate_diag.MUX_PHASE_RETRY_EVIDENCE_FIELDS)
            else:
                expanded.append(lower)
        self.assertEqual(expanded,
                         list(scan_rate_diag.MUX_PHASE_RETRY_FIELDS))

    def test_phase_retry_failures_partial_and_nonzero(self):
        features = (0x1F | scan_rate_diag.MUX_FEATURE_PHASE_EXT
                    | scan_rate_diag.MUX_FEATURE_PHASE_RETRY)
        cases = (
            # RESET between op 11 and the retry QUERY.
            (dict(ext="ok", retry="ok", query_features=features,
                  query_reset_id=3),
             "phase_snapshot_invalidated_by_reset"),
            # Supporting firmware but op 12 unavailable.
            (dict(ext="ok", retry="unavailable",
                  query_features=features),
             "phase_retry_snapshot_unavailable"),
            # Identity violation in the retry record.
            (dict(ext="ok", retry="ok", query_features=features,
                  retry_record=mux_phase_retry_record_bytes(
                      requested=9)),
             "corrupt_phase_retry_record"),
            # Page ID mismatch mid-op-13.
            (dict(ext="ok", retry="ok", query_features=features,
                  retry_corrupt_page=1),
             "phase_retry_snapshot_id_mismatch"),
        )
        for kwargs, reason in cases:
            with tempfile.TemporaryDirectory() as tmp:
                path = os.path.join(tmp, "phase.json")
                stdout, stderr = io.StringIO(), io.StringIO()
                with redirect_stdout(stdout), redirect_stderr(stderr):
                    exit_code = scan_rate_diag.run_mux_phase_mode(
                        FakeMuxPhaseDevice(**kwargs),
                        self.phase_args(phase_json=path))
                with open(path, encoding="utf-8") as f:
                    import json
                    obj = json.load(f)
            self.assertEqual(exit_code, 1, reason)
            self.assertIn(reason, stderr.getvalue())
            # Obtained normal/ext data kept; retry explicit.
            self.assertEqual(obj["record"]["total_comparisons"],
                             479079)
            self.assertEqual(obj["ext"]["status"], "ok")
            self.assertEqual(obj["retry"]["reason"], reason)
            self.assertNotIn("record", obj["retry"])


    def test_phase_b13_fetch_print_and_json(self):
        features = (0x1F | scan_rate_diag.MUX_FEATURE_PHASE_EXT
                    | scan_rate_diag.MUX_FEATURE_PHASE_RETRY
                    | scan_rate_diag.MUX_FEATURE_PHASE_B13)
        device = FakeMuxPhaseDevice(ext="ok", retry="ok", b13="ok",
                                    query_features=features)
        result = scan_rate_diag.fetch_mux_phase(device)
        self.assertEqual(
            device.ops[-1 - scan_rate_diag.MUX_PHASE_B13_AGG_PAGE_COUNT:],
            [14] + [15] * scan_rate_diag.MUX_PHASE_B13_AGG_PAGE_COUNT)
        b13 = result["b13"]
        self.assertEqual(b13["status"], "ok")
        record = b13["record"]
        self.assertEqual(record["profile_enabled"], 1)
        self.assertEqual(record["retry_follow_count"], 2)
        self.assertEqual(record["retry_follow_gpio_range"], 1)
        self.assertAlmostEqual(record["retry_follow_fault_rate"], 0.5)
        self.assertEqual(
            record["segment_t3_decision_to_extra_count"], 1)
        self.assertAlmostEqual(
            record["segment_t0_entry_to_first_obs_average_cycles"],
            75.0)
        self.assertEqual(record["first_follow_fault_valid"], 1)
        self.assertEqual(
            record["first_follow_fault_prev_isr_cycles"], 18579)
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "phase.json")
            stdout = io.StringIO()
            with redirect_stdout(stdout):
                exit_code = scan_rate_diag.run_mux_phase_mode(
                    FakeMuxPhaseDevice(ext="ok", retry="ok", b13="ok",
                                       query_features=features),
                    self.phase_args(phase_json=path))
            self.assertEqual(exit_code, 0)
            self.assertIn("phase_b13", stdout.getvalue())
            self.assertIn("segment t3_decision_to_extra",
                          stdout.getvalue())
            self.assertIn("first_follow_fault", stdout.getvalue())
            with open(path, encoding="utf-8") as f:
                import json
                obj = json.load(f)
        self.assertEqual(
            obj["b13"]["record"]["retry_follow_count"], 2)

    def test_phase_b13_normal_build_segments_null(self):
        features = (0x1F | scan_rate_diag.MUX_FEATURE_PHASE_EXT
                    | scan_rate_diag.MUX_FEATURE_PHASE_RETRY
                    | scan_rate_diag.MUX_FEATURE_PHASE_B13)
        device = FakeMuxPhaseDevice(
            ext="ok", retry="ok", b13="ok", query_features=features,
            b13_record=mux_phase_b13_record_bytes(profile=False),
            b13_profile=0)
        result = scan_rate_diag.fetch_mux_phase(device)
        record = result["b13"]["record"]
        self.assertEqual(record["profile_enabled"], 0)
        self.assertIsNone(record["segment_t0_entry_to_first_obs_count"])
        self.assertIsNone(record["profile_isr_count"])
        self.assertEqual(record["retry_follow_count"], 2)

    def test_phase_b13fix1_follow_bound_and_anomaly(self):
        # F4 table: follow <= executed + unexpected_extra.
        cases = (
            (0, 0, 0, True), (1, 0, 0, True), (1, 0, 1, True),
            (0, 1, 1, True), (1, 1, 2, True), (10, 2, 11, True),
            (0, 0, 1, False), (0, 1, 2, False), (1, 1, 3, False),
            (10, 2, 13, False),
        )
        for executed, unexpected, follow, ok in cases:
            result = {
                "info": {"snapshot_id": 5, "reset_id": 2,
                         "allow_one_step": 0},
                "b13": {"info": {"snapshot_id": 5, "reset_id": 2},
                        "record": {"allow_one_step": 0,
                                   "retry_follow_count": follow}},
                "retry": {"status": "ok",
                          "record": {"executed": executed,
                                     "unexpected_extra": unexpected}},
            }
            if ok:
                scan_rate_diag._mux_phase_b13_cross_check(result)
            else:
                with self.assertRaises(
                        scan_rate_diag.ProfileError) as ctx:
                    scan_rate_diag._mux_phase_b13_cross_check(result)
                self.assertEqual(ctx.exception.reason,
                                 "phase_b13_inconsistent")
                self.assertIn("snapshot_id 5", str(ctx.exception))
        # Unmeasured values are never zero: check is unobservable.
        result["retry"]["record"] = {"executed": None,
                                     "unexpected_extra": 1}
        result["b13"]["record"]["retry_follow_count"] = 99
        scan_rate_diag._mux_phase_b13_cross_check(result)
        result["retry"]["record"] = {"executed": 0,
                                     "unexpected_extra": None}
        scan_rate_diag._mux_phase_b13_cross_check(result)

        # F1 anomaly count decoding; old encoding absent -> None.
        info = {"snapshot_id": 5, "profile_enabled": 1}
        record = scan_rate_diag.parse_mux_phase_b13_record(
            mux_phase_b13_record_bytes(profile_anomaly_count=3), info)
        self.assertEqual(record["profile_anomaly_count"], 3)
        record = scan_rate_diag.parse_mux_phase_b13_record(
            mux_phase_b13_record_bytes(profile_anomaly_count=None),
            info)
        self.assertIsNone(record["profile_anomaly_count"])
        # At-max segments must sum exactly to the profile total:
        # overlap (sum above) and missing segment (sum below)
        # are both corruption, not silently accepted.
        for total in (7000, 9000):
            with self.assertRaises(
                    scan_rate_diag.ProfileError) as ctx:
                scan_rate_diag.parse_mux_phase_b13_record(
                    mux_phase_b13_record_bytes(
                        profile_max_isr_total_cycles=total), info)
            self.assertEqual(ctx.exception.reason,
                             "corrupt_phase_b13_record")

    def test_phase_b13_field_table_matches_firmware_header(self):
        import re
        header = os.path.join(
            os.path.dirname(os.path.abspath(__file__)), "..", "include",
            "mux_dma.h")
        with open(header, encoding="utf-8") as f:
            text = f.read()
        enum_text = text[text.index("MUX_DMA_PB_VERSION = 0"):]
        names = ["VERSION"]
        previous = ""
        for line in enum_text.splitlines()[1:]:
            match = re.match(r"\s+MUX_DMA_PB_([A-Z0-9_]+)", line)
            if match and not previous.rstrip().endswith(("=", "+")):
                names.append(match.group(1))
                if match.group(1) == "FIELDS":
                    break
            previous = line
        self.assertEqual(names[-1], "FIELDS")
        expanded = []
        for name in names[:-1]:
            lower = name.lower()
            if lower == "segments":
                expanded.extend(
                    f"segment_{segment}_{field}"
                    for segment in
                    scan_rate_diag.MUX_PROFILE_SEGMENT_NAMES
                    for field in ("count", "max_cycles",
                                  "cumulative_lo", "cumulative_hi",
                                  "at_max_isr_cycles"))
            elif lower == "first_follow_fault_block":
                expanded.extend(
                    f"first_follow_fault_{field}"
                    for field in
                    scan_rate_diag.MUX_PHASE_B13_FOLLOW_BLOCK_FIELDS)
            else:
                expanded.append(lower)
        self.assertEqual(expanded,
                         list(scan_rate_diag.MUX_PHASE_B13_FIELDS))

    def test_phase_b13_failures_partial_and_nonzero(self):
        features = (0x1F | scan_rate_diag.MUX_FEATURE_PHASE_EXT
                    | scan_rate_diag.MUX_FEATURE_PHASE_RETRY
                    | scan_rate_diag.MUX_FEATURE_PHASE_B13)
        cases = (
            # Supporting firmware but op 14 unavailable.
            (dict(ext="ok", retry="ok", b13="unavailable",
                  query_features=features),
             "phase_b13_snapshot_unavailable"),
            # Consistency violation in the B1.3 record.
            (dict(ext="ok", retry="ok", b13="ok",
                  query_features=features,
                  b13_record=mux_phase_b13_record_bytes(
                      retry_follow_fault_count=9)),
             "corrupt_phase_b13_record"),
            # Page ID mismatch mid-op-15.
            (dict(ext="ok", retry="ok", b13="ok",
                  query_features=features, b13_corrupt_page=1),
             "phase_b13_snapshot_id_mismatch"),
        )
        for kwargs, reason in cases:
            with tempfile.TemporaryDirectory() as tmp:
                path = os.path.join(tmp, "phase.json")
                stdout, stderr = io.StringIO(), io.StringIO()
                with redirect_stdout(stdout), redirect_stderr(stderr):
                    exit_code = scan_rate_diag.run_mux_phase_mode(
                        FakeMuxPhaseDevice(**kwargs),
                        self.phase_args(phase_json=path))
                with open(path, encoding="utf-8") as f:
                    import json
                    obj = json.load(f)
            self.assertEqual(exit_code, 1, reason)
            self.assertIn(reason, stderr.getvalue())
            self.assertEqual(obj["ext"]["status"], "ok")
            self.assertEqual(obj["retry"]["status"], "ok")
            self.assertEqual(obj["b13"]["reason"], reason)
            self.assertNotIn("record", obj["b13"])

    def test_phase_diag1_fetch_print_and_json(self):
        features = (0x1F | scan_rate_diag.MUX_FEATURE_PHASE_EXT
                    | scan_rate_diag.MUX_FEATURE_PHASE_RETRY
                    | scan_rate_diag.MUX_FEATURE_PHASE_B13
                    | scan_rate_diag.MUX_FEATURE_PHASE_DIAG1)
        device = FakeMuxPhaseDevice(
            ext="ok", retry="ok", b13="ok", diag1="ok",
            b13_record=mux_phase_b13_record_bytes(profile=False),
            b13_profile=0, query_features=features)
        result = scan_rate_diag.fetch_mux_phase(device)
        self.assertEqual(
            device.ops[-1
                       - scan_rate_diag.MUX_PHASE_DIAG1_V1_PAGE_COUNT:],
            [16] + [17] * scan_rate_diag.MUX_PHASE_DIAG1_V1_PAGE_COUNT)
        diag1 = result["diag1"]
        self.assertEqual(diag1["status"], "ok")
        record = diag1["record"]
        self.assertEqual(record["diag_enabled"], 1)
        self.assertEqual(record["profile_enabled"], 0)
        self.assertEqual(record["adc_isr_count"], 479079)
        self.assertEqual(record["t0_usb_count"], 1)
        self.assertEqual(record["segment_t0_overlap_cycles"], 1698)
        self.assertIsNone(record["c1_end_reason"])
        self.assertIsNone(record["max_t0_prev_good_entry_cycle"])
        self.assertIsNone(record["max_t0_decision_delta_cycles"])
        ev = record["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["t0_residual_cycles"], 339)
        self.assertEqual(ev["t0_residual_status"], "ok")
        self.assertIsNone(record["diag1_evidence"]["first_fault"])
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "phase.json")
            stdout = io.StringIO()
            with redirect_stdout(stdout):
                exit_code = scan_rate_diag.run_mux_phase_mode(
                    FakeMuxPhaseDevice(
                        ext="ok", retry="ok", b13="ok", diag1="ok",
                        b13_record=mux_phase_b13_record_bytes(
                            profile=False),
                        b13_profile=0, query_features=features),
                    self.phase_args(phase_json=path))
            self.assertEqual(exit_code, 0)
            self.assertIn("phase_diag1", stdout.getvalue())
            self.assertIn("evidence max_t0", stdout.getvalue())
            with open(path, encoding="utf-8") as f:
                import json
                obj = json.load(f)
        self.assertEqual(obj["diag1"]["status"], "ok")
        self.assertEqual(
            obj["diag1"]["record"]["diag1_evidence"]["max_t0"]
            ["t0_residual_cycles"], 339)

    def test_phase_diag1_unsupported_never_sends_op16(self):
        device = FakeMuxPhaseDevice()
        result = scan_rate_diag.fetch_mux_phase(device)
        self.assertEqual(result["diag1"]["status"], "unsupported")
        self.assertEqual(result["diag1"]["reason"],
                         "mux_phase_diag1_unsupported")
        self.assertNotIn("record", result["diag1"])
        self.assertNotIn(16, device.ops)
        self.assertNotIn(17, device.ops)

    def test_phase_diag1_residual_invalid_not_clamped(self):
        info = {"snapshot_id": 5, "reset_id": 2}
        # Overlap exceeding T0: residual null, never clamped.
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_record_bytes(
                evidence=True, max_t0_usb_overlap_t0_cycles=3000,
                first_t0_over_usb_overlap_t0_cycles=3000), info)
        ev = record["diag1_evidence"]["max_t0"]
        self.assertIsNone(ev["t0_residual_cycles"])
        self.assertEqual(ev["t0_residual_status"],
                         "overlap_exceeds_t0")
        # Unknown class with missing evidence: residual null.
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_record_bytes(
                evidence=True, max_t0_usb_class=0,
                max_t0_missing_count=2), info)
        ev = record["diag1_evidence"]["max_t0"]
        self.assertIsNone(ev["t0_residual_cycles"])
        self.assertEqual(ev["t0_residual_status"], "unknown")
        # Identity corruption is rejected, not zero-filled.
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.parse_mux_phase_diag1_record(
                mux_phase_diag1_record_bytes(t0_no_usb_count=1),
                info)
        self.assertEqual(ctx.exception.reason,
                         "corrupt_phase_diag1_record")

    def test_phase_diag1_failures_partial_and_nonzero(self):
        features = (0x1F | scan_rate_diag.MUX_FEATURE_PHASE_EXT
                    | scan_rate_diag.MUX_FEATURE_PHASE_RETRY
                    | scan_rate_diag.MUX_FEATURE_PHASE_B13
                    | scan_rate_diag.MUX_FEATURE_PHASE_DIAG1)
        base = dict(ext="ok", retry="ok", b13="ok",
                    b13_record=mux_phase_b13_record_bytes(
                        profile=False),
                    b13_profile=0, query_features=features)
        cases = (
            (dict(diag1="unavailable"),
             "phase_diag1_snapshot_unavailable"),
            (dict(diag1="ok",
                  diag1_record=mux_phase_diag1_record_bytes(
                      adc_isr_count=1)),
             "corrupt_phase_diag1_record"),
            (dict(diag1="ok", diag1_corrupt_page=3),
             "phase_diag1_snapshot_id_mismatch"),
        )
        for extra, reason in cases:
            with tempfile.TemporaryDirectory() as tmp:
                path = os.path.join(tmp, "phase.json")
                stdout, stderr = io.StringIO(), io.StringIO()
                with redirect_stdout(stdout), redirect_stderr(stderr):
                    exit_code = scan_rate_diag.run_mux_phase_mode(
                        FakeMuxPhaseDevice(**base, **extra),
                        self.phase_args(phase_json=path))
                with open(path, encoding="utf-8") as f:
                    import json
                    obj = json.load(f)
            self.assertEqual(exit_code, 1, reason)
            self.assertIn(reason, stderr.getvalue())
            self.assertEqual(obj["b13"]["status"], "ok")
            self.assertEqual(obj["diag1"]["reason"], reason)
            self.assertNotIn("record", obj["diag1"])

    def test_phase_diag1_field_table_anchors(self):
        self.assertEqual(
            len(scan_rate_diag.MUX_PHASE_DIAG1_V1_FIELDS), 895)
        self.assertEqual(scan_rate_diag.MUX_PHASE_DIAG1_V1_BYTES, 3580)
        self.assertEqual(
            scan_rate_diag.MUX_PHASE_DIAG1_V1_PAGE_COUNT, 77)
        fields = scan_rate_diag.MUX_PHASE_DIAG1_V1_FIELDS
        self.assertEqual(fields[31], "diag_enabled")
        self.assertEqual(fields[35], "reset_id")
        self.assertEqual(fields[56], "nvic_prigroup")
        self.assertEqual(fields[115], "usb_hs_count")
        self.assertEqual(fields[171], "adc_isr_count")
        self.assertEqual(fields[225], "first_t0_over_valid")
        self.assertEqual(fields[761],
                         "first_retry_deadline_fail_valid")
        self.assertEqual(
            len(scan_rate_diag.MUX_PHASE_DIAG1_V2_FIELDS), 1196)
        self.assertEqual(
            scan_rate_diag.MUX_PHASE_DIAG1_V2_BYTES, 4784)
        self.assertEqual(
            scan_rate_diag.MUX_PHASE_DIAG1_V2_PAGE_COUNT, 102)
        fields = scan_rate_diag.MUX_PHASE_DIAG1_V2_FIELDS
        self.assertEqual(fields[41], "diag_enabled")
        self.assertEqual(fields[45], "reset_id")
        self.assertEqual(fields[92], "nvic_prigroup")
        self.assertEqual(fields[151], "usb_hs_count")
        self.assertEqual(fields[219], "adc_isr_count")
        self.assertEqual(fields[311], "first_t0_over_valid")
        self.assertEqual(fields[1019],
                         "first_retry_deadline_fail_valid")
        # Fix2 v3 anchors (prefix preserved in v4).
        self.assertEqual(
            len(scan_rate_diag.MUX_PHASE_DIAG1_V3_FIELDS), 1222)
        self.assertEqual(
            scan_rate_diag.MUX_PHASE_DIAG1_V3_BYTES, 4888)
        self.assertEqual(
            scan_rate_diag.MUX_PHASE_DIAG1_V3_PAGE_COUNT, 104)
        fields = scan_rate_diag.MUX_PHASE_DIAG1_V3_FIELDS
        self.assertEqual(fields[42], "diag_enabled")
        self.assertEqual(fields[46], "reset_id")
        self.assertEqual(fields[93], "nvic_prigroup")
        self.assertEqual(fields[152], "usb_hs_count")
        self.assertEqual(fields[220], "adc_isr_count")
        self.assertEqual(fields[312], "first_t0_over_valid")
        self.assertEqual(fields[1040],
                         "first_retry_deadline_fail_valid")
        # Fix4 v4 anchors: 71-field tail after the v3 prefix.
        self.assertEqual(
            len(scan_rate_diag.MUX_PHASE_DIAG1_V4_FIELDS), 1293)
        self.assertEqual(
            scan_rate_diag.MUX_PHASE_DIAG1_V4_BYTES, 5172)
        self.assertEqual(
            scan_rate_diag.MUX_PHASE_DIAG1_V4_PAGE_COUNT, 111)
        # Fix6 v5 anchors: 100-field tail after the v4 prefix.
        self.assertEqual(
            len(scan_rate_diag.MUX_PHASE_DIAG1_V5_FIELDS), 1393)
        self.assertEqual(
            scan_rate_diag.MUX_PHASE_DIAG1_V5_BYTES, 5572)
        self.assertEqual(
            scan_rate_diag.MUX_PHASE_DIAG1_V5_PAGE_COUNT, 119)
        # Fix7 v6 anchors: 267-field tail after the v5 prefix;
        # max page index 141 fits the u16LE comm spec.
        self.assertEqual(
            len(scan_rate_diag.MUX_PHASE_DIAG1_FIELDS), 1660)
        self.assertEqual(scan_rate_diag.MUX_PHASE_DIAG1_BYTES, 6640)
        self.assertEqual(
            scan_rate_diag.MUX_PHASE_DIAG1_PAGE_COUNT, 142)
        self.assertLess(
            scan_rate_diag.MUX_PHASE_DIAG1_PAGE_COUNT - 1, 65536)
        self.assertEqual(
            len(scan_rate_diag.MUX_PHASE_DIAG1_V6_TAIL_FIELDS),
            267)
        self.assertEqual(
            len(scan_rate_diag.MUX_PHASE_DIAG1_V5_TAIL_FIELDS),
            100)
        self.assertEqual(
            len(scan_rate_diag.MUX_PHASE_DIAG1_V4_TAIL_FIELDS), 71)
        fields = scan_rate_diag.MUX_PHASE_DIAG1_FIELDS
        self.assertEqual(fields[1222], "deferred_tail_mask_0")
        self.assertEqual(fields[1251], "first_ht_valid")
        self.assertEqual(fields[1292],
                         "first_retry_deadline_fail_usb_captured_count")
        self.assertEqual(fields[1293], "path_tail_mask_0")
        self.assertEqual(fields[1297], "path_startup_ht_count")
        self.assertEqual(fields[1392],
                         "event_primary_fault_entry_cycle")
        self.assertEqual(fields[1393], "fix7_tail_mask_0")
        self.assertEqual(
            fields[1659],
            "post_a2_secondary_fault_max_entry_to_a3_"
            "next_entry_interval")
        self.assertEqual(
            len(scan_rate_diag.MUX_DIAG1_EVIDENCE_HEADER_FIELDS), 75)
        header = os.path.join(
            os.path.dirname(os.path.abspath(__file__)), "..",
            "include", "mux_diag1.h")
        with open(header, encoding="utf-8") as f:
            text = f.read()
        self.assertIn("MUX_DIAG1_FIELDS = 1222", text)
        self.assertIn("MUX_DIAG1_VALID_MASKS 39", text)
        self.assertIn("MUX_DIAG1_VERSION 6", text)
        self.assertIn("MUX_DIAG1_V6_TAIL_FIELDS 267", text)
        self.assertIn("MUX_DIAG1_V5_TAIL_FIELDS 100", text)
        self.assertIn("MUX_DIAG1_V4_TAIL_FIELDS 71", text)
        mux_header = os.path.join(
            os.path.dirname(os.path.abspath(__file__)), "..",
            "include", "mux_dma.h")
        with open(mux_header, encoding="utf-8") as f:
            self.assertIn("MUX_DMA_OP_PHASE_DIAG1_SNAPSHOT 16",
                          f.read())

    def test_phase_diag1_v2_residuals_config_inclusive(self):
        info = {"snapshot_id": 5, "reset_id": 2, "version": 2}
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v2_record_bytes(evidence=True), info)
        self.assertEqual(record["diag1_version"], 2)
        self.assertEqual(record["current_config"]["start_serial"], 3)
        self.assertEqual(record["current_config"]["period_n"], 432)
        self.assertEqual(record["c1_config"]["start_serial"], 2)
        self.assertEqual(record["c1_config"]["period_n"], 1944)
        self.assertEqual(record["c1_config"]["compare_k"], 540)
        self.assertEqual(record["adc_inclusive_max_cycles"], 6500)
        self.assertEqual(record["adc_core_max_cycles"], 6000)
        ev = record["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["t0_handler_residual_cycles"], 839)
        self.assertEqual(ev["t0_occupied_residual_cycles"], 339)
        self.assertEqual(ev["t0_residual_cycles"], 839)
        self.assertEqual(ev["core_cycles"], 6000)
        self.assertEqual(ev["post_core_cycles"], 500)
        self.assertEqual(ev["inclusive_cycles"], 6500)
        self.assertEqual(ev["c1_config"]["period_n"], 1944)
        usb = ev["usb_events"][0]
        self.assertEqual(usb["handler_cycles"], 1700)
        self.assertEqual(usb["log_cycles"], 500)
        self.assertEqual(usb["occupied_cycles"], 2200)
        self.assertTrue(usb["dma1_active"])
        self.assertFalse(usb["retto_base"])

    def test_phase_diag1_v2_contradiction_and_wkup_nulls(self):
        info = {"snapshot_id": 5, "reset_id": 2, "version": 2}
        # Contradiction: UNKNOWN, residuals null, raw kept.
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v2_record_bytes(
                evidence=True,
                contradiction_event_count=1,
                contradiction_adc_isr_count=1,
                t0_usb_count=0, t0_usb_total_lo=0,
                t0_usb_over1200_count=0, t0_unknown_count=1,
                t0_unknown_total_lo=2539,
                t0_unknown_max_cycles=2539,
                t0_unknown_over1200_count=1,
                adc_isr_unknown=1,
                _unobserved={"t0_usb_max_cycles"},
                _observed={"t0_unknown_max_cycles"},
                max_t0_usb_class=0,
                max_t0_usb_unknown_reason=3,
                max_t0_contradiction_event_count=1,
                max_t0_t0_handler_residual_valid=0,
                max_t0_t0_occupied_residual_valid=0,
                max_t0_t0_residual_reason=2,
                first_t0_over_usb_class=0,
                first_t0_over_usb_unknown_reason=3,
                first_t0_over_contradiction_event_count=1,
                first_t0_over_t0_handler_residual_valid=0,
                first_t0_over_t0_occupied_residual_valid=0,
                first_t0_over_t0_residual_reason=2,
            ), info)
        ev = record["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["usb_class"], "unknown")
        self.assertEqual(ev["usb_unknown_reason"], "dma1_inactive")
        self.assertIsNone(ev["t0_handler_residual_cycles"])
        self.assertIsNone(ev["t0_occupied_residual_cycles"])
        self.assertEqual(ev["t0_occupied_overlap_cycles"], 2200)
        # WKUP: GINT unacquired reads as null.
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v2_record_bytes(
                evidence=True, max_t0_usb0_irq_id=1,
                max_t0_usb0_flags=0xFA,
                first_t0_over_usb0_irq_id=1,
                first_t0_over_usb0_flags=0xFA), info)
        usb = record["diag1_evidence"]["max_t0"]["usb_events"][0]
        self.assertIsNone(usb["gintsts"])
        self.assertIsNone(usb["pending"])
        self.assertFalse(usb["gint_valid"])

    def test_phase_diag1_v1_occupied_residual_null(self):
        info = {"snapshot_id": 5, "reset_id": 2, "version": 1}
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_record_bytes(evidence=True), info)
        ev = record["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["t0_handler_residual_cycles"], 339)
        self.assertIsNone(ev["t0_occupied_residual_cycles"])
        self.assertEqual(ev["t0_occupied_residual_status"],
                         "v1_no_log_end")
        self.assertIsNone(record["c1_config"])
        self.assertEqual(record["current_config"]["period_n"], 1944)

    def test_phase_diag1_v5_paths_events_and_corruption(self):
        info = {"snapshot_id": 5, "reset_id": 2, "version": 5}
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v5_record_bytes(evidence=True), info)
        self.assertEqual(record["diag1_version"], 5)
        self.assertEqual(
            record["diag1_paths"]["normal_fast_no"]["count"], 0)
        self.assertIsNone(record["diag1_paths"]["normal_fast_no"]
                          ["max_inclusive_cycles"])
        self.assertIsNone(
            record["diag1_events"]["primary_fault"])
        # Same-event normal max with measured zero capture.
        overrides = {}
        for name, value in (
                ("valid", 1), ("start_serial", 2),
                ("reset_id", 2), ("adc_seq", 0), ("path", 3),
                ("reason_mask", 0x20), ("disposition", 4),
                ("t0_cycles", 274), ("core_cycles", 10949),
                ("capture_cycles", 0),
                ("post_core_cycles", 5803),
                ("inclusive_cycles", 16752),
                ("next_entry_interval", 17512),
                ("next_state", 1), ("entry_cycle", 100000)):
            overrides[f"event_normal_max_{name}"] = value
        overrides["_observed"] = set(overrides)
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v5_record_bytes(
                evidence=True, **overrides), info)
        ev = record["diag1_events"]["normal_max"]
        self.assertEqual(ev["adc_seq"], 0)
        self.assertEqual(ev["capture_cycles"], 0)
        self.assertEqual(ev["path"], "normal_detailed")
        self.assertEqual(ev["next_entry_interval"], 17512)
        # Partial event is corruption.
        bad = dict(overrides)
        bad["_unobserved"] = {"event_normal_max_core_cycles"}
        bad["_observed"] = set(overrides["_observed"]) - {"event_normal_max_core_cycles"}
        with self.assertRaises(scan_rate_diag.ProfileError):
            scan_rate_diag.parse_mux_phase_diag1_record(
                mux_phase_diag1_v5_record_bytes(
                    evidence=True, **bad), info)

    def test_phase_diag1_fix7_event_semantics(self):
        # F7-4: one-side corruptions name event+field.
        base = {}
        for name, value in (
                ("valid", 1), ("start_serial", 2),
                ("reset_id", 2), ("adc_seq", 10), ("path", 3),
                ("reason_mask", 0x20), ("disposition", 4),
                ("t0_cycles", 274), ("core_cycles", 6000),
                ("capture_cycles", 100),
                ("post_core_cycles", 900),
                ("inclusive_cycles", 6900),
                ("next_entry_interval", 15552),
                ("next_state", 1), ("entry_cycle", 100000)):
            base[f"event_normal_max_{name}"] = value
        base["_observed"] = set(base)
        for version, builder in (
                (5, mux_phase_diag1_v5_record_bytes),
                (6, mux_phase_diag1_v6_record_bytes)):
            info = {"snapshot_id": 5, "reset_id": 2,
                    "version": version}
            record = scan_rate_diag.parse_mux_phase_diag1_record(
                builder(evidence=True, **base), info)
            self.assertEqual(
                record["diag1_events"]["normal_max"]["path"],
                "normal_detailed")
            for field, value in (("reset_id", 99), ("path", 4)):
                bad = dict(base)
                bad[f"event_normal_max_{field}"] = value
                with self.assertRaises(
                        scan_rate_diag.ProfileError) as ctx:
                    scan_rate_diag.parse_mux_phase_diag1_record(
                        builder(evidence=True, **bad), info)
                self.assertIn("normal_max", str(ctx.exception))
                self.assertIn(field, str(ctx.exception))
        # Dedicated HT kind checks in v6.
        occ = {}
        for name, value in (
                ("valid", 1), ("timing_valid", 1),
                ("capture_valid", 1), ("start_serial", 2),
                ("reset_id", 2), ("adc_seq", 1), ("path", 0),
                ("reason_mask", 0x10), ("disposition", 5),
                ("t0_cycles", 260), ("core_cycles", 6000),
                ("capture_cycles", 100),
                ("post_core_cycles", 900),
                ("inclusive_cycles", 6900),
                ("next_state", 0), ("entry_cycle", 100000)):
            occ[f"occ_startup_ht_{name}"] = value
        occ["_observed"] = set(occ)
        info = {"snapshot_id": 5, "reset_id": 2, "version": 6}
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v6_record_bytes(
                evidence=True, **occ), info)
        self.assertEqual(
            record["diag1_events"]["startup_ht"]["path"],
            "startup_ht")
        for field, value in (("reset_id", 99), ("path", 1)):
            bad = dict(occ)
            bad[f"occ_startup_ht_{field}"] = value
            with self.assertRaises(
                    scan_rate_diag.ProfileError) as ctx:
                scan_rate_diag.parse_mux_phase_diag1_record(
                    mux_phase_diag1_v6_record_bytes(
                        evidence=True, **bad), info)
            self.assertIn("startup_ht", str(ctx.exception))
            self.assertIn(field, str(ctx.exception))

    def test_phase_diag1_fix7_path_validity(self):
        info = {"snapshot_id": 5, "reset_id": 2, "version": 6}
        # All-invalid startup HT: max inclusive null, capture
        # 100 kept, overrun evidence unmeasured.
        overrides = {
            "path_startup_ht_count": 1,
            "path_startup_ht_inclusive_invalid_count": 1,
            "path_startup_ht_capture_valid_count": 1,
            "path_startup_ht_max_capture_cycles": 100,
            "path_startup_ht_max_capture_seq": 1,
            "_observed": {
                "path_startup_ht_max_capture_cycles",
                "path_startup_ht_max_capture_seq"},
        }
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v6_record_bytes(
                evidence=True, **overrides), info)
        path = record["diag1_paths"]["startup_ht"]
        self.assertIsNone(path["max_inclusive_cycles"])
        self.assertIsNone(path["max_inclusive_seq"])
        self.assertEqual(path["max_capture_cycles"], 100)
        self.assertEqual(path["overrun_evidence"], "unmeasured")
        # Invalid -> valid 0 at seq 0.
        overrides.update(
            path_startup_ht_count=2,
            path_startup_ht_inclusive_valid_count=1,
            path_startup_ht_capture_valid_count=2,
            path_startup_ht_max_inclusive_cycles=0,
            path_startup_ht_max_inclusive_seq=0)
        overrides["_observed"] |= {
            "path_startup_ht_max_inclusive_cycles",
            "path_startup_ht_max_inclusive_seq"}
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v6_record_bytes(
                evidence=True, **overrides), info)
        path = record["diag1_paths"]["startup_ht"]
        self.assertEqual(path["max_inclusive_cycles"], 0)
        self.assertEqual(path["max_inclusive_seq"], 0)
        # One-side masked max pair is corruption.
        bad = dict(overrides)
        bad["_unobserved"] = {
            "path_startup_ht_max_inclusive_seq"}
        bad["_observed"] = set(overrides["_observed"]) - {
            "path_startup_ht_max_inclusive_seq"}
        with self.assertRaises(
                scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.parse_mux_phase_diag1_record(
                mux_phase_diag1_v6_record_bytes(
                    evidence=True, **bad), info)
        self.assertIn("max_inclusive", str(ctx.exception))
        # Count mismatch in validity sums is corruption.
        bad = dict(overrides)
        bad["path_startup_ht_inclusive_invalid_count"] = 2
        with self.assertRaises(scan_rate_diag.ProfileError):
            scan_rate_diag.parse_mux_phase_diag1_record(
                mux_phase_diag1_v6_record_bytes(
                    evidence=True, **bad), info)
        # Old v5 0/0 is not inferred invalid.
        info5 = {"snapshot_id": 5, "reset_id": 2, "version": 5}
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v5_record_bytes(
                evidence=True,
                path_startup_ht_count=1,
                path_startup_ht_max_inclusive_cycles=0,
                path_startup_ht_max_inclusive_seq=0,
                path_startup_ht_max_capture_cycles=100,
                path_startup_ht_max_capture_seq=1,
                _observed={
                    "path_startup_ht_max_inclusive_cycles",
                    "path_startup_ht_max_inclusive_seq",
                    "path_startup_ht_max_capture_cycles",
                    "path_startup_ht_max_capture_seq"}),
            info5)
        path = record["diag1_paths"]["startup_ht"]
        self.assertEqual(path["max_inclusive_cycles"], 0)
        self.assertEqual(
            path["max_validity_status"],
            "unknown_old_v5_no_validity_counts")

    def test_phase_diag1_fix7_long_retained_first_ht(self):
        ht = {
            "first_ht_valid": 1, "first_ht_adc_seq": 1,
            "first_ht_reset_id": 2, "first_ht_start_serial": 2,
            "first_ht_entry_cycle": 1000,
            "first_ht_first_t0_cycle": 1253,
            "first_ht_exit_cycle": 10936,
            "first_ht_t0_cycles": 253,
            "first_ht_core_cycles": 9936,
            "first_ht_post_core_cycles": 900,
            "first_ht_inclusive_cycles": 10836,
            "first_ht_outcome": 2, "first_ht_route": 2,
            "first_ht_capture_cycles": 700,
            "first_ht_reason_mask": 0x1A,
            "first_ht_processed": 0,
            "first_ht_period_n": 1944,
            "first_ht_compare_k": 540,
            "first_ht_requested_delay_us": 2,
            "_observed": {
                "first_ht_valid", "first_ht_adc_seq",
                "first_ht_reset_id", "first_ht_start_serial",
                "first_ht_entry_cycle", "first_ht_first_t0_cycle",
                "first_ht_exit_cycle", "first_ht_t0_cycles",
                "first_ht_core_cycles", "first_ht_post_core_cycles",
                "first_ht_inclusive_cycles", "first_ht_outcome",
                "first_ht_route", "first_ht_capture_cycles",
                "first_ht_reason_mask", "first_ht_processed",
                "first_ht_period_n", "first_ht_compare_k",
                "first_ht_requested_delay_us"},
        }

        def total_overrides(total):
            return {
                "adc_isr_count": total,
                "t0_no_usb_count": (total - 1) & 0xFFFFFFFF,
                "t0_no_usb_total_lo":
                    ((total - 1) * 300) & 0xFFFFFFFF,
                "t0_no_usb_total_hi":
                    ((total - 1) * 300) >> 32 & 0xFFFFFFFF,
                "adc_inclusive_max_adc_seq": total,
                "adc_route_normal_count": total,
                "deferred_final_adc_seq": total,
                "deferred_fast_no_count":
                    (total - 1) & 0xFFFFFFFF,
                "deferred_processed_through_seq": total,
                "first_t0_over_adc_seq": total,
                "max_t0_adc_seq": total,
            }

        for version, builder in (
                (4, mux_phase_diag1_v4_record_bytes),
                (5, mux_phase_diag1_v5_record_bytes),
                (6, mux_phase_diag1_v6_record_bytes)):
            info = {"snapshot_id": 5, "reset_id": 2,
                    "version": version}
            for total in (0x7FFFFFFF, 0x80000000,
                          0x80000001, 0xFFFFFFFF):
                record = \
                    scan_rate_diag.parse_mux_phase_diag1_record(
                        builder(evidence=True, **ht,
                                **total_overrides(total)),
                        info)
                self.assertEqual(
                    record["diag1_first_ht"]["adc_seq"], 1)
                self.assertEqual(
                    record["diag1_first_ht"]
                    ["seq_distance_mod_2_32"], total - 1)
            # Count mismatch still rejected.
            bad = dict(ht)
            bad.update(total_overrides(0x80000001))
            bad["deferred_fast_no_count"] = 12345
            with self.assertRaises(
                    scan_rate_diag.ProfileError):
                scan_rate_diag.parse_mux_phase_diag1_record(
                    builder(evidence=True, **bad), info)
        # v4 forbidden seq 0 / seq after final; v5 seq 0 real
        # and M->0->1 / full-turn retained simulation.
        info4 = {"snapshot_id": 5, "reset_id": 2, "version": 4}
        for seq, total in ((0, 10), (11, 10)):
            bad = dict(ht)
            bad["first_ht_adc_seq"] = seq
            bad.update(total_overrides(total))
            with self.assertRaises(
                    scan_rate_diag.ProfileError):
                scan_rate_diag.parse_mux_phase_diag1_record(
                    mux_phase_diag1_v4_record_bytes(
                        evidence=True, **bad), info4)
        info5 = {"snapshot_id": 5, "reset_id": 2, "version": 5}
        for seq, total in ((0, 1), (0xFFFFFFFF, 1), (1, 1)):
            good = dict(ht)
            good["first_ht_adc_seq"] = seq
            good.update(total_overrides(total))
            record = scan_rate_diag.parse_mux_phase_diag1_record(
                mux_phase_diag1_v5_record_bytes(
                    evidence=True, **good), info5)
            self.assertEqual(
                record["diag1_first_ht"]["seq_order_status"],
                "modulo_unknown_full_turn")

    def test_phase_diag1_fix7_post_a2_synthetic(self):
        info = {"snapshot_id": 5, "reset_id": 2, "version": 6}
        overrides = {"post_a2_enabled": 1}
        observed = set()
        for path in scan_rate_diag.MUX_DIAG1_PATH_NAMES:
            for name in ("count", "invalid_count",
                         "missing_count", "over_period_count"):
                overrides[f"post_a2_{path}_{name}"] = 0
                observed.add(f"post_a2_{path}_{name}")
        overrides.update(
            post_a2_normal_fast_no_count=1,
            post_a2_normal_fast_no_max_post_a2_cycles=321,
            post_a2_normal_fast_no_max_post_a2_seq=7,
            post_a2_normal_fast_no_max_entry_to_a3_cycles=7221,
            post_a2_normal_fast_no_max_entry_to_a3_seq=7,
            path_normal_fast_no_count=1,
            path_normal_fast_no_inclusive_valid_count=1,
            path_normal_fast_no_capture_invalid_count=1,
            path_normal_fast_no_max_inclusive_cycles=6900,
            path_normal_fast_no_max_inclusive_seq=7)
        observed |= {
            "post_a2_normal_fast_no_max_post_a2_cycles",
            "post_a2_normal_fast_no_max_post_a2_seq",
            "post_a2_normal_fast_no_max_entry_to_a3_cycles",
            "post_a2_normal_fast_no_max_entry_to_a3_seq",
            "path_normal_fast_no_inclusive_valid_count",
            "path_normal_fast_no_inclusive_invalid_count",
            "path_normal_fast_no_capture_valid_count",
            "path_normal_fast_no_capture_invalid_count",
            "path_normal_fast_no_max_inclusive_cycles",
            "path_normal_fast_no_max_inclusive_seq"}
        for record_name in ("max_inclusive", "max_entry_to_a3"):
            prefix = f"post_a2_normal_fast_no_{record_name}_"
            for name, value in (
                    ("valid", 1), ("reset_id", 2),
                    ("start_serial", 2), ("adc_seq", 7),
                    ("inclusive_cycles", 6900),
                    ("post_a2_cycles", 321),
                    ("entry_to_a3_cycles", 7221),
                    ("remaining_cycles", 8331),
                    ("next_entry_interval", 15552)):
                overrides[prefix + name] = value
                observed.add(prefix + name)
        overrides["_observed"] = observed
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v6_record_bytes(
                evidence=True, **overrides), info)
        post = record["diag1_post_a2"]
        self.assertTrue(post["enabled"])
        entry = post["paths"]["normal_fast_no"]
        self.assertEqual(entry["max_post_a2_cycles"], 321)
        self.assertEqual(
            entry["max_entry_to_a3"]["remaining_cycles"], 8331)
        self.assertEqual(
            entry["return_margin_status"],
            "pending_unmeasured_post_a3")
        # One-side corrupt remaining_cycles names the field.
        bad = dict(overrides)
        bad["post_a2_normal_fast_no_max_entry_to_a3_"
            "remaining_cycles"] = 1
        with self.assertRaises(
                scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.parse_mux_phase_diag1_record(
                mux_phase_diag1_v6_record_bytes(
                    evidence=True, **bad), info)
        self.assertIn("remaining_cycles", str(ctx.exception))

    def _diag1_fix8_relation_overrides(
            self, relation=3, intervening=0, generation=1,
            normal_seq=0, normal_serial=1, normal_path=2,
            normal_timing=1, primary_seq=1, primary_serial=2,
            previous="normal", restart_occ=None,
            startup_occ=None, replacements=0):
        # Synthetic v6 relation record (reset_id 2).  The
        # previous event defaults to the preceding normal;
        # pass a dict for an explicit previous event, or
        # None for no previous record.  normal_seq=None /
        # primary_seq=None omit that occurrence slot.
        overrides = {"primary_relation_state": relation,
                     "restart_ht_replacement_count":
                     replacements}
        observed = set()

        def add_occ(event, seq, serial, path, timing):
            values = {
                "valid": 1, "timing_valid": timing,
                "capture_valid": 1, "start_serial": serial,
                "reset_id": 2, "adc_seq": seq, "path": path,
                "reason_mask": 0x10, "disposition": 4,
                "t0_cycles": 260, "capture_cycles": 100,
                "next_state": 0, "entry_cycle": 100000,
            }
            if timing:
                values.update(core_cycles=6000,
                              post_core_cycles=900,
                              inclusive_cycles=6900)
            for name, value in values.items():
                overrides[f"occ_{event}_{name}"] = value
                observed.add(f"occ_{event}_{name}")

        if normal_seq is not None:
            add_occ("normal_before_primary_occurrence",
                    normal_seq, normal_serial, normal_path,
                    normal_timing)
        if primary_seq is not None:
            add_occ("primary_fault_occurrence", primary_seq,
                    primary_serial, 4, 1)
        if restart_occ is not None:
            add_occ("restart_ht", restart_occ["adc_seq"],
                    restart_occ["start_serial"], 1,
                    restart_occ.get("timing_valid", 1))
        if startup_occ is not None:
            add_occ("startup_ht", startup_occ["adc_seq"],
                    startup_occ["start_serial"], 0,
                    startup_occ.get("timing_valid", 1))
        if intervening is not None:
            overrides["primary_relation_intervening_count"] = \
                intervening
            observed.add("primary_relation_intervening_count")
        if generation is not None:
            overrides[
                "primary_relation_generation_change"] = \
                generation
            observed.add("primary_relation_generation_change")
        if previous == "normal":
            previous = {
                "path": normal_path, "adc_seq": normal_seq,
                "start_serial": normal_serial, "reset_id": 2,
                "timing_valid": normal_timing,
            }
        if previous is not None:
            for name, value in previous.items():
                overrides[f"primary_relation_previous_{name}"] \
                    = value
                observed.add(
                    f"primary_relation_previous_{name}")
        overrides["_observed"] = observed
        return overrides

    def _parse_diag1_fix8(self, overrides):
        info = {"snapshot_id": 5, "reset_id": 2, "version": 6}
        return scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v6_record_bytes(
                evidence=True, **overrides), info)

    def _assert_diag1_fix8_corrupt(self, overrides, *names):
        with self.assertRaises(
                scan_rate_diag.ProfileError) as ctx:
            self._parse_diag1_fix8(overrides)
        self.assertEqual(ctx.exception.reason,
                         "corrupt_phase_diag1_record")
        for name in names:
            self.assertIn(name, str(ctx.exception))

    def test_phase_diag1_fix8_restart_no_intervening(self):
        # Same serial normal -> fault M -> 0: immediate.
        record = self._parse_diag1_fix8(
            self._diag1_fix8_relation_overrides(
                relation=2, intervening=0, generation=0,
                normal_seq=0xFFFFFFFF, normal_serial=2,
                primary_seq=0, primary_serial=2))
        relation = record["diag1_primary_relation"]
        self.assertEqual(relation["state"], "immediate")
        self.assertEqual(relation["intervening_count"], 0)
        self.assertFalse(relation["generation_change"])
        # Serial change normal -> fault, 0 -> 1 and
        # M -> 0: intervening 0 with generation change.
        for normal_seq, primary_seq in (
                (0, 1), (0xFFFFFFFF, 0)):
            record = self._parse_diag1_fix8(
                self._diag1_fix8_relation_overrides(
                    normal_seq=normal_seq,
                    primary_seq=primary_seq))
            relation = record["diag1_primary_relation"]
            self.assertEqual(relation["state"],
                             "intervening")
            self.assertEqual(relation["intervening_count"],
                             0)
            self.assertTrue(relation["generation_change"])
            self.assertEqual(relation["previous_adc_seq"],
                             normal_seq)
        # Serial change normal -> restart HT -> fault:
        # intervening 1, previous is the restart HT.
        record = self._parse_diag1_fix8(
            self._diag1_fix8_relation_overrides(
                intervening=1, normal_seq=0, primary_seq=2,
                previous={"path": 1, "adc_seq": 1,
                          "start_serial": 2, "reset_id": 2,
                          "timing_valid": 1},
                restart_occ={"adc_seq": 1,
                             "start_serial": 2}))
        relation = record["diag1_primary_relation"]
        self.assertEqual(relation["intervening_count"], 1)
        self.assertEqual(relation["previous_path"],
                         "restart_ht")
        # Corrupt variants, one change from the valid
        # intervening-0 base each.
        base = self._diag1_fix8_relation_overrides()
        # Same serial with intervening 0.
        bad = self._diag1_fix8_relation_overrides(
            normal_serial=2, primary_serial=2, generation=0)
        self._assert_diag1_fix8_corrupt(
            bad, "intervening_count")
        # Different serial with immediate.
        bad = dict(base)
        bad["primary_relation_state"] = 2
        self._assert_diag1_fix8_corrupt(bad, "immediate")
        # Intervening 0 but ADC seq difference 2.
        bad = self._diag1_fix8_relation_overrides(
            primary_seq=2)
        self._assert_diag1_fix8_corrupt(
            bad, "intervening_count")
        # Generation-change flag contradicts the serials.
        bad = dict(base)
        bad["primary_relation_generation_change"] = 0
        self._assert_diag1_fix8_corrupt(
            bad, "generation_change")
        # Previous record missing.
        bad = self._diag1_fix8_relation_overrides(
            previous=None)
        self._assert_diag1_fix8_corrupt(bad, "previous")
        # Normal occurrence reset_id off the snapshot.
        bad = dict(base)
        bad["occ_normal_before_primary_occurrence_"
            "reset_id"] = 99
        self._assert_diag1_fix8_corrupt(
            bad, "normal_before_primary_occurrence",
            "reset_id")
        # Unknown-distance intervening keeps null count:
        # seq difference in the ambiguous half-turn range.
        record = self._parse_diag1_fix8(
            self._diag1_fix8_relation_overrides(
                intervening=None, generation=0,
                normal_seq=0, normal_serial=2,
                primary_seq=0x80000001, primary_serial=2,
                previous={"path": 1,
                          "adc_seq": 0x80000000,
                          "start_serial": 2, "reset_id": 2,
                          "timing_valid": 1}))
        self.assertIsNone(record["diag1_primary_relation"]
                          ["intervening_count"])
        # No preceding normal and unknown relation keep
        # their meanings (null intervening / generation).
        record = self._parse_diag1_fix8(
            self._diag1_fix8_relation_overrides(
                relation=4, intervening=None, generation=None,
                normal_seq=None, primary_seq=4,
                primary_serial=2,
                previous={"path": 0, "adc_seq": 3,
                          "start_serial": 2, "reset_id": 2,
                          "timing_valid": 1}))
        relation = record["diag1_primary_relation"]
        self.assertEqual(relation["state"],
                         "no_preceding_normal")
        self.assertIsNone(relation["intervening_count"])
        self.assertIsNone(relation["generation_change"])

    def test_phase_diag1_fix8_previous_event_checks(self):
        # Valid immediate: previous is the preceding
        # normal (seq 3, serial 2, path 2, timing valid).
        base = self._diag1_fix8_relation_overrides(
            relation=2, intervening=0, generation=0,
            normal_seq=3, normal_serial=2, primary_seq=4,
            primary_serial=2)
        self._parse_diag1_fix8(base)
        # One previous field mutated at a time.
        for field, value in (
                ("previous_reset_id", 99),
                ("previous_start_serial", 99),
                ("previous_path", 4),
                ("previous_path", 3),
                ("previous_timing_valid", 0),
                ("previous_adc_seq", 2)):
            bad = dict(base)
            bad[f"primary_relation_{field}"] = value
            self._assert_diag1_fix8_corrupt(bad, field)
        # Timing-invalid preceding normal: the occurrence
        # record is still the identity to match.
        invalid = self._diag1_fix8_relation_overrides(
            relation=2, intervening=0, generation=0,
            normal_seq=3, normal_serial=2, normal_timing=0,
            primary_seq=4, primary_serial=2)
        self._parse_diag1_fix8(invalid)
        bad = dict(invalid)
        bad["primary_relation_previous_timing_valid"] = 1
        self._assert_diag1_fix8_corrupt(
            bad, "previous_timing_valid")
        # Intervening with a restart HT previous event:
        # the matching restart slot is cross-checked.
        restart = self._diag1_fix8_relation_overrides(
            intervening=1, normal_seq=0, primary_seq=2,
            previous={"path": 1, "adc_seq": 1,
                      "start_serial": 2, "reset_id": 2,
                      "timing_valid": 1},
            restart_occ={"adc_seq": 1, "start_serial": 2})
        self._parse_diag1_fix8(restart)
        for field, value in (
                ("previous_reset_id", 99),
                ("previous_start_serial", 99),
                ("previous_path", 0),
                ("previous_timing_valid", 0),
                ("previous_adc_seq", 0)):
            bad = dict(restart)
            bad[f"primary_relation_{field}"] = value
            self._assert_diag1_fix8_corrupt(bad, field)
        # Only the latest restart slot remains (replaced
        # after the primary fault): no match with the
        # non-corresponding record is required.
        replaced = self._diag1_fix8_relation_overrides(
            intervening=1, normal_seq=0, primary_seq=2,
            previous={"path": 1, "adc_seq": 1,
                      "start_serial": 2, "reset_id": 2,
                      "timing_valid": 1},
            restart_occ={"adc_seq": 10, "start_serial": 3},
            replacements=1)
        self._parse_diag1_fix8(replaced)
        # Repeat startup HT previous event: not the
        # retained first record (seq 1), but its serial
        # must still be the startup serial.
        repeat_startup = self._diag1_fix8_relation_overrides(
            intervening=1, generation=0, normal_seq=2,
            normal_serial=2, primary_seq=4,
            primary_serial=2,
            previous={"path": 0, "adc_seq": 3,
                      "start_serial": 2, "reset_id": 2,
                      "timing_valid": 1},
            startup_occ={"adc_seq": 1, "start_serial": 2})
        self._parse_diag1_fix8(repeat_startup)
        bad = dict(repeat_startup)
        bad["primary_relation_previous_start_serial"] = 99
        self._assert_diag1_fix8_corrupt(
            bad, "previous_start_serial")
        # Replaced restart slot: a restart HT previous
        # event still must not carry the startup serial.
        replaced_serial = \
            self._diag1_fix8_relation_overrides(
                intervening=1, normal_seq=10,
                primary_seq=12,
                previous={"path": 1, "adc_seq": 11,
                          "start_serial": 2, "reset_id": 2,
                          "timing_valid": 1},
                restart_occ={"adc_seq": 20,
                             "start_serial": 3},
                startup_occ={"adc_seq": 9,
                             "start_serial": 1},
                replacements=1)
        self._parse_diag1_fix8(replaced_serial)
        bad = dict(replaced_serial)
        bad["primary_relation_previous_start_serial"] = 1
        self._assert_diag1_fix8_corrupt(
            bad, "previous_start_serial")
        # Unknown relation: sparse history is not inferred
        # adjacent, but the previous record itself is
        # still checked for reset/path/timing validity.
        unknown = self._diag1_fix8_relation_overrides(
            relation=1, intervening=None, generation=0,
            normal_seq=0, normal_serial=2, primary_seq=10,
            primary_serial=2,
            previous={"path": 0, "adc_seq": 5,
                      "start_serial": 2, "reset_id": 2,
                      "timing_valid": 1})
        self._parse_diag1_fix8(unknown)
        for field, value in (
                ("previous_reset_id", 99),
                ("previous_path", 6),
                ("previous_timing_valid", 2)):
            bad = dict(unknown)
            bad[f"primary_relation_{field}"] = value
            self._assert_diag1_fix8_corrupt(bad, field)
        # Previous record without a primary fault.
        bad = self._diag1_fix8_relation_overrides(
            relation=0, intervening=None, generation=None,
            normal_seq=None, primary_seq=None,
            previous={"path": 2, "adc_seq": 3,
                      "start_serial": 2, "reset_id": 2,
                      "timing_valid": 1})
        self._assert_diag1_fix8_corrupt(bad, "previous")

    def _diag1_fix8_post_overrides(self):
        # ON startup_ht: detail seq 1, inclusive 6900,
        # post_a2 321, entry_to_a3 7221, remaining 8331.
        overrides = {"post_a2_enabled": 1}
        observed = set()
        for path in scan_rate_diag.MUX_DIAG1_PATH_NAMES:
            for name in ("count", "invalid_count",
                         "missing_count",
                         "over_period_count"):
                overrides[f"post_a2_{path}_{name}"] = 0
                observed.add(f"post_a2_{path}_{name}")
        overrides.update(
            post_a2_startup_ht_count=1,
            post_a2_startup_ht_max_post_a2_cycles=321,
            post_a2_startup_ht_max_post_a2_seq=1,
            post_a2_startup_ht_max_entry_to_a3_cycles=7221,
            post_a2_startup_ht_max_entry_to_a3_seq=1,
            path_startup_ht_count=1,
            path_startup_ht_inclusive_valid_count=1,
            path_startup_ht_inclusive_invalid_count=0,
            path_startup_ht_capture_valid_count=0,
            path_startup_ht_capture_invalid_count=1,
            path_startup_ht_max_inclusive_cycles=6900,
            path_startup_ht_max_inclusive_seq=1)
        observed |= {
            "post_a2_startup_ht_max_post_a2_cycles",
            "post_a2_startup_ht_max_post_a2_seq",
            "post_a2_startup_ht_max_entry_to_a3_cycles",
            "post_a2_startup_ht_max_entry_to_a3_seq",
            "path_startup_ht_inclusive_valid_count",
            "path_startup_ht_inclusive_invalid_count",
            "path_startup_ht_capture_valid_count",
            "path_startup_ht_capture_invalid_count",
            "path_startup_ht_max_inclusive_cycles",
            "path_startup_ht_max_inclusive_seq",
        }
        for record_name in ("max_inclusive",
                            "max_entry_to_a3"):
            prefix = f"post_a2_startup_ht_{record_name}_"
            for name, value in (
                    ("valid", 1), ("reset_id", 2),
                    ("start_serial", 2), ("adc_seq", 1),
                    ("inclusive_cycles", 6900),
                    ("post_a2_cycles", 321),
                    ("entry_to_a3_cycles", 7221),
                    ("remaining_cycles", 8331),
                    ("next_entry_interval", 15552)):
                overrides[prefix + name] = value
                observed.add(prefix + name)
        overrides["_observed"] = observed
        return overrides

    def test_phase_diag1_fix8_post_a2_aggregate_detail(self):
        base = self._diag1_fix8_post_overrides()
        record = self._parse_diag1_fix8(base)
        entry = record["diag1_post_a2"]["paths"][
            "startup_ht"]
        self.assertEqual(entry["max_entry_to_a3_cycles"],
                         7221)
        self.assertEqual(entry["max_entry_to_a3"]
                         ["remaining_cycles"], 8331)
        # Aggregate seq / time mutated one at a time.
        # 15551 is below the period, so the over-period
        # count check alone cannot catch it.
        for field, value in (
                ("post_a2_startup_ht_max_entry_to_a3_seq",
                 88),
                ("post_a2_startup_ht_max_entry_to_a3_cycles",
                 15551)):
            bad = dict(base)
            bad[field] = value
            self._assert_diag1_fix8_corrupt(
                bad, "startup_ht",
                field.rsplit("_", 1)[-1]
                if field.endswith("_seq")
                else "max_entry_to_a3_cycles")
        # One side missing: aggregate pair without the
        # detail, and detail without the aggregate pair
        # (count wrapped to 0 must not mask it).
        bad = dict(base)
        bad["_observed"] = set(base["_observed"])
        bad["_unobserved"] = {
            f"post_a2_startup_ht_max_entry_to_a3_{name}"
            for name in ("valid", "reset_id", "start_serial",
                         "adc_seq", "inclusive_cycles",
                         "post_a2_cycles",
                         "entry_to_a3_cycles",
                         "remaining_cycles",
                         "next_entry_interval")}
        bad["_observed"] -= bad["_unobserved"]
        self._assert_diag1_fix8_corrupt(
            bad, "startup_ht", "max_entry_to_a3")
        bad = dict(base)
        bad["_observed"] = set(base["_observed"]) - {
            "post_a2_startup_ht_max_entry_to_a3_cycles",
            "post_a2_startup_ht_max_entry_to_a3_seq"}
        bad["_unobserved"] = {
            "post_a2_startup_ht_max_entry_to_a3_cycles",
            "post_a2_startup_ht_max_entry_to_a3_seq"}
        bad["post_a2_startup_ht_count"] = 0
        self._assert_diag1_fix8_corrupt(
            bad, "startup_ht", "max_entry_to_a3")
        # Valid-count rollover: count 0 with aggregate
        # and detail present is measured, not unmeasured.
        rolled = dict(base)
        rolled["post_a2_startup_ht_count"] = 0
        self._parse_diag1_fix8(rolled)
        # Measured zero is valid on both sides.
        zero = dict(base)
        zero.update(
            post_a2_startup_ht_max_post_a2_cycles=0,
            post_a2_startup_ht_max_post_a2_seq=0,
            post_a2_startup_ht_max_entry_to_a3_cycles=0,
            post_a2_startup_ht_max_entry_to_a3_seq=0,
            path_startup_ht_max_inclusive_cycles=0,
            path_startup_ht_max_inclusive_seq=0)
        for record_name in ("max_inclusive",
                            "max_entry_to_a3"):
            prefix = f"post_a2_startup_ht_{record_name}_"
            zero.update({
                prefix + "adc_seq": 0,
                prefix + "inclusive_cycles": 0,
                prefix + "post_a2_cycles": 0,
                prefix + "entry_to_a3_cycles": 0,
                prefix + "remaining_cycles": 15552,
            })
        self._parse_diag1_fix8(zero)
        # Detail values exceeding the route maxima.
        bad = dict(base)
        bad.update(
            post_a2_startup_ht_max_inclusive_inclusive_cycles=7000,
            post_a2_startup_ht_max_inclusive_entry_to_a3_cycles=7321,
            post_a2_startup_ht_max_inclusive_remaining_cycles=8231,
            path_startup_ht_max_inclusive_cycles=7000)
        self._assert_diag1_fix8_corrupt(
            bad, "startup_ht", "entry_to_a3_cycles")
        bad = dict(base)
        bad.update(
            post_a2_startup_ht_max_inclusive_inclusive_cycles=6800,
            post_a2_startup_ht_max_inclusive_post_a2_cycles=400,
            post_a2_startup_ht_max_inclusive_entry_to_a3_cycles=7200,
            post_a2_startup_ht_max_inclusive_remaining_cycles=8352)
        self._assert_diag1_fix8_corrupt(
            bad, "startup_ht", "post_a2_cycles")
        bad = dict(base)
        bad.update(
            post_a2_startup_ht_max_inclusive_inclusive_cycles=7000,
            post_a2_startup_ht_max_inclusive_post_a2_cycles=100,
            post_a2_startup_ht_max_inclusive_entry_to_a3_cycles=7100,
            post_a2_startup_ht_max_inclusive_remaining_cycles=8452)
        self._assert_diag1_fix8_corrupt(
            bad, "startup_ht", "inclusive_cycles")
        # Max inclusive ISR != max entry_to_a3 ISR is a
        # valid record; maxima are never added together.
        different = dict(base)
        different.update(
            post_a2_startup_ht_count=2,
            post_a2_startup_ht_max_post_a2_cycles=5000,
            post_a2_startup_ht_max_post_a2_seq=2,
            post_a2_startup_ht_max_entry_to_a3_cycles=11900,
            post_a2_startup_ht_max_entry_to_a3_seq=2,
            path_startup_ht_count=2,
            path_startup_ht_inclusive_valid_count=2,
            path_startup_ht_capture_invalid_count=2,
            path_startup_ht_max_inclusive_cycles=10000,
            path_startup_ht_max_inclusive_seq=1,
            post_a2_startup_ht_max_inclusive_adc_seq=1,
            post_a2_startup_ht_max_inclusive_inclusive_cycles=10000,
            post_a2_startup_ht_max_inclusive_post_a2_cycles=100,
            post_a2_startup_ht_max_inclusive_entry_to_a3_cycles=10100,
            post_a2_startup_ht_max_inclusive_remaining_cycles=5452,
            post_a2_startup_ht_max_entry_to_a3_adc_seq=2,
            post_a2_startup_ht_max_entry_to_a3_inclusive_cycles=6900,
            post_a2_startup_ht_max_entry_to_a3_post_a2_cycles=5000,
            post_a2_startup_ht_max_entry_to_a3_entry_to_a3_cycles=11900,
            post_a2_startup_ht_max_entry_to_a3_remaining_cycles=3652)
        record = self._parse_diag1_fix8(different)
        entry = record["diag1_post_a2"]["paths"][
            "startup_ht"]
        self.assertEqual(entry["max_inclusive"]["adc_seq"],
                         1)
        self.assertEqual(entry["max_entry_to_a3"]
                         ["adc_seq"], 2)
        # ON all-invalid: no maxima, no details.
        invalid = dict(base)
        invalid["_observed"] = set(base["_observed"])
        invalid["_unobserved"] = {
            name for name in base["_observed"]
            if name.startswith("post_a2_startup_ht_max_")}
        invalid["_observed"] -= invalid["_unobserved"]
        invalid.update(post_a2_startup_ht_count=2,
                       post_a2_startup_ht_invalid_count=2)
        self._parse_diag1_fix8(invalid)
        # Pre-RESET detail records keep their reset_id;
        # it is not compared with the snapshot.
        old = dict(base)
        for record_name in ("max_inclusive",
                            "max_entry_to_a3"):
            old[f"post_a2_startup_ht_{record_name}_"
                "reset_id"] = 1
        self._parse_diag1_fix8(old)
        # Negative remaining is a valid signed value.
        negative = dict(base)
        negative.update(
            post_a2_startup_ht_over_period_count=1,
            post_a2_startup_ht_max_post_a2_cycles=9000,
            post_a2_startup_ht_max_entry_to_a3_cycles=15900)
        for record_name in ("max_inclusive",
                            "max_entry_to_a3"):
            prefix = f"post_a2_startup_ht_{record_name}_"
            negative.update({
                prefix + "post_a2_cycles": 9000,
                prefix + "entry_to_a3_cycles": 15900,
                prefix + "remaining_cycles":
                (-348) & 0xFFFFFFFF,
            })
        record = self._parse_diag1_fix8(negative)
        self.assertEqual(
            record["diag1_post_a2"]["paths"]["startup_ht"]
            ["max_entry_to_a3"]["remaining_cycles"], -348)

    def test_phase_diag1_unknown_version_unsupported(self):
        features = (0x1F | scan_rate_diag.MUX_FEATURE_PHASE_EXT
                    | scan_rate_diag.MUX_FEATURE_PHASE_RETRY
                    | scan_rate_diag.MUX_FEATURE_PHASE_B13
                    | scan_rate_diag.MUX_FEATURE_PHASE_DIAG1)
        device = FakeMuxPhaseDevice(
            ext="ok", retry="ok", b13="ok", diag1="ok",
            b13_record=mux_phase_b13_record_bytes(profile=False),
            b13_profile=0, query_features=features,
            diag1_version=7)
        with self.assertRaises(scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.fetch_mux_phase(device)
        self.assertEqual(ctx.exception.reason,
                         "unsupported_phase_diag1_version")
        self.assertNotIn(17, device.ops)

    def test_phase_diag1_v2_fetch(self):
        features = (0x1F | scan_rate_diag.MUX_FEATURE_PHASE_EXT
                    | scan_rate_diag.MUX_FEATURE_PHASE_RETRY
                    | scan_rate_diag.MUX_FEATURE_PHASE_B13
                    | scan_rate_diag.MUX_FEATURE_PHASE_DIAG1)
        # Normal record start_serial must match current (3).
        device = FakeMuxPhaseDevice(
            ext="ok", retry="ok", b13="ok", diag1="ok",
            b13_record=mux_phase_b13_record_bytes(profile=False),
            b13_profile=0, query_features=features,
            diag1_version=2,
            diag1_record=mux_phase_diag1_v2_record_bytes(
                evidence=True, start_serial=2,
                current_config_start_serial=2))
        result = scan_rate_diag.fetch_mux_phase(device)
        self.assertEqual(result["diag1"]["status"], "ok")
        self.assertEqual(result["diag1"]["info"]["version"], 2)
        self.assertEqual(
            device.ops.count(17),
            scan_rate_diag.MUX_PHASE_DIAG1_V2_PAGE_COUNT)


    def _diag1_both_kinds(self, **values):
        overrides = {}
        for kind in ("first_t0_over", "max_t0"):
            for name, value in values.items():
                overrides[f"{kind}_{name}"] = value
        return overrides

    def test_phase_diag1_v3_missing_u2_and_counts(self):
        info = {"snapshot_id": 5, "reset_id": 2, "version": 3}
        # Normal v3: counts/raw/complete explicit.
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v3_record_bytes(evidence=True), info)
        self.assertEqual(record["diag1_version"], 3)
        ev = record["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["usb_evidence_candidate_count"], 1)
        self.assertEqual(ev["usb_stored_count"], 1)
        self.assertEqual(ev["usb_evidence_omitted_count"], 0)
        self.assertEqual(ev["t0_occupied_overlap_raw_cycles"], 2200)
        self.assertTrue(ev["t0_occupied_complete"])
        self.assertEqual(ev["t0_occupied_residual_cycles"], 339)
        # Missing u2: fetch succeeds, both residuals null,
        # confirmed occupied null, raw kept, LOG_INVALID kept.
        overrides = self._diag1_both_kinds(
            t0_occupied_overlap_raw_cycles=0,
            t0_occupied_complete=0,
            t0_handler_residual_valid=0,
            t0_occupied_residual_valid=0,
            t0_residual_reason=4,
            t0_occupied_event_count=0,
            usb0_flags=0xEB, usb0_log_end_cycle=0,
            usb0_overlap_t0_occupied_cycles=0)
        overrides["_unobserved"] = {
            f"{kind}_t0_occupied_overlap_cycles"
            for kind in ("first_t0_over", "max_t0")}
        overrides.update(t0_raw_overlap_isr_count=0,
                         t0_raw_overlap_event_count=0)
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v3_record_bytes(
                evidence=True, **overrides), info)
        ev = record["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["usb_class"], "usb")
        self.assertEqual(ev["t0_handler_overlap_cycles"], 1700)
        self.assertIsNone(ev["t0_occupied_overlap_cycles"])
        self.assertEqual(ev["t0_occupied_overlap_raw_cycles"], 0)
        self.assertFalse(ev["t0_occupied_complete"])
        self.assertIsNone(ev["t0_handler_residual_cycles"])
        self.assertIsNone(ev["t0_occupied_residual_cycles"])
        self.assertEqual(ev["t0_residual_status"], "log_invalid")
        usb = ev["usb_events"][0]
        self.assertIsNone(usb["log_end_cycle"])
        self.assertFalse(usb["log_end_valid"])
        self.assertEqual(usb["time_invalid_reason"],
                         "log_end_missing")
        self.assertEqual(usb["handler_cycles"], 1700)
        # Order-invalid u2: raw time kept, reason explicit.
        overrides = self._diag1_both_kinds(
            t0_occupied_overlap_raw_cycles=0,
            t0_occupied_complete=0,
            t0_handler_residual_valid=0,
            t0_occupied_residual_valid=0,
            t0_residual_reason=4,
            t0_occupied_event_count=0,
            usb0_log_end_cycle=101700,
            usb0_overlap_t0_occupied_cycles=0)
        overrides["_unobserved"] = {
            f"{kind}_t0_occupied_overlap_cycles"
            for kind in ("first_t0_over", "max_t0")}
        overrides.update(t0_raw_overlap_isr_count=0,
                         t0_raw_overlap_event_count=0)
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v3_record_bytes(
                evidence=True, **overrides), info)
        usb = record["diag1_evidence"]["max_t0"]["usb_events"][0]
        self.assertEqual(usb["log_end_cycle"], 101700)
        self.assertEqual(usb["time_invalid_reason"],
                         "log_order_invalid")
        self.assertIsNone(usb["log_cycles"])
        self.assertIsNone(usb["occupied_cycles"])

    def test_phase_diag1_v2_missing_u2_accepted_ambiguous_not(self):
        info = {"snapshot_id": 5, "reset_id": 2, "version": 2}
        overrides = self._diag1_both_kinds(
            t0_occupied_overlap_cycles=0,
            t0_handler_residual_valid=0,
            t0_occupied_residual_valid=0,
            t0_residual_reason=4,
            t0_occupied_event_count=0,
            usb0_flags=0xEB, usb0_log_end_cycle=0,
            usb0_overlap_t0_occupied_cycles=0)
        overrides.update(t0_raw_overlap_isr_count=0,
                         t0_raw_overlap_event_count=0)
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v2_record_bytes(
                evidence=True, **overrides), info)
        ev = record["diag1_evidence"]["max_t0"]
        self.assertIsNone(ev["t0_occupied_overlap_cycles"])
        self.assertEqual(ev["t0_occupied_overlap_raw_cycles"], 0)
        self.assertFalse(ev["t0_occupied_complete"])
        self.assertIsNone(ev["usb_evidence_candidate_count"])
        self.assertIsNone(ev["usb_stored_count"])
        self.assertIsNone(ev["usb_evidence_omitted_count"])
        self.assertEqual(ev["t0_residual_status"], "log_invalid")
        # Ambiguous reason with occupied below handler: corrupt.
        overrides = self._diag1_both_kinds(
            t0_occupied_overlap_cycles=0,
            t0_handler_residual_valid=0,
            t0_occupied_residual_valid=0,
            t0_residual_reason=1,
            t0_occupied_event_count=0)
        overrides.update(t0_raw_overlap_isr_count=0,
                         t0_raw_overlap_event_count=0)
        with self.assertRaises(scan_rate_diag.ProfileError):
            scan_rate_diag.parse_mux_phase_diag1_record(
                mux_phase_diag1_v2_record_bytes(
                    evidence=True, **overrides), info)

    def test_phase_diag1_v4_deferred_first_ht_and_corruption(self):
        info = {"snapshot_id": 5, "reset_id": 2, "version": 4}
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v4_record_bytes(evidence=True), info)
        self.assertEqual(record["diag1_version"], 4)
        ev = record["diag1_evidence"]["max_t0"]
        # Residuals unchanged; v3 finalize meaning is null in
        # v4, capture/deferred are separate explicit fields.
        self.assertEqual(ev["t0_handler_residual_cycles"], 839)
        self.assertEqual(ev["t0_occupied_residual_cycles"], 339)
        self.assertIsNone(ev["finalize_cycles"])
        self.assertEqual(ev["capture_cycles"], 350)
        self.assertEqual(ev["deferred_cycles"], 900)
        self.assertEqual(ev["usb_captured_count"], 1)
        d = record["diag1_deferred"]
        self.assertEqual(d["enqueued_count"], 1)
        self.assertEqual(d["processed_count"], 1)
        self.assertEqual(d["pending_count"], 0)
        self.assertTrue(d["complete"])
        self.assertEqual(d["final_adc_seq"],
                         record["adc_isr_count"])
        self.assertIsNone(record["diag1_first_ht"])
        # First-HT dedicated section, unprocessed: class and
        # deferred time null, core/post/inclusive explicit.
        ht = {
            "first_ht_valid": 1, "first_ht_adc_seq": 1,
            "first_ht_reset_id": 2, "first_ht_start_serial": 2,
            "first_ht_entry_cycle": 1000,
            "first_ht_first_t0_cycle": 1253,
            "first_ht_exit_cycle": 10936,
            "first_ht_t0_cycles": 253,
            "first_ht_core_cycles": 9936,
            "first_ht_post_core_cycles": 900,
            "first_ht_inclusive_cycles": 10836,
            "first_ht_outcome": 2, "first_ht_route": 2,
            "first_ht_capture_cycles": 700,
            "first_ht_reason_mask": 0x1A,
            "first_ht_processed": 0,
            "first_ht_period_n": 1944,
            "first_ht_compare_k": 540,
            "first_ht_requested_delay_us": 1,
            "_observed": {
                "first_ht_valid", "first_ht_adc_seq",
                "first_ht_reset_id", "first_ht_start_serial",
                "first_ht_entry_cycle", "first_ht_first_t0_cycle",
                "first_ht_exit_cycle", "first_ht_t0_cycles",
                "first_ht_core_cycles", "first_ht_post_core_cycles",
                "first_ht_inclusive_cycles", "first_ht_outcome",
                "first_ht_route", "first_ht_capture_cycles",
                "first_ht_reason_mask", "first_ht_processed",
                "first_ht_period_n", "first_ht_compare_k",
                "first_ht_requested_delay_us",
            },
        }
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v4_record_bytes(evidence=True, **ht),
            info)
        first_ht = record["diag1_first_ht"]
        self.assertEqual(first_ht["core_cycles"], 9936)
        self.assertEqual(first_ht["post_core_cycles"], 900)
        self.assertFalse(first_ht["period_overrun"])
        self.assertIsNone(first_ht["usb_class"])
        self.assertIsNone(first_ht["deferred_cycles"])
        self.assertFalse(first_ht["processed"])
        # Pending candidate: explicit incomplete, identities
        # still reconcile (one fewer classified NO).
        total = record["adc_isr_count"]
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v4_record_bytes(
                evidence=True,
                deferred_enqueued_count=2,
                deferred_pending_count=1,
                deferred_fast_no_count=total - 2,
                t0_no_usb_count=total - 2,
                t0_no_usb_total_lo=((total - 2) * 300)
                & 0xFFFFFFFF,
                t0_no_usb_total_hi=((total - 2) * 300) >> 32),
            info)
        self.assertEqual(
            record["diag1_deferred"]["unprocessed_count"], 1)
        self.assertFalse(record["diag1_deferred"]["complete"])
        # Corruption: each breaks exactly one v4 rule.
        cases = [
            {"deferred_enqueued_count": 2},
            {"deferred_processed_through_seq": total + 1},
            {"deferred_queue_max_depth": 9},
            {"deferred_capture_max_cycles": 299},
            {"first_fault_capture_cycles": 1,
             "_observed": {"first_fault_capture_cycles"}},
        ]
        ht_bad = dict(ht)
        ht_bad["first_ht_usb_class"] = 2
        ht_bad["_observed"] = set(ht["_observed"]) | {
            "first_ht_usb_class"}
        cases.append(ht_bad)
        # Timing-invalid first HT: trio all null is a normal
        # incomplete record; a partial trio is corruption.
        ht_ti = dict(ht)
        ht_ti["_observed"] = set(ht["_observed"]) - {
            "first_ht_core_cycles", "first_ht_post_core_cycles",
            "first_ht_inclusive_cycles"}
        record = scan_rate_diag.parse_mux_phase_diag1_record(
            mux_phase_diag1_v4_record_bytes(evidence=True, **ht_ti),
            info)
        self.assertIsNone(record["diag1_first_ht"]["core_cycles"])
        self.assertIsNone(
            record["diag1_first_ht"]["period_overrun"])
        ht_partial = dict(ht)
        ht_partial["_observed"] = set(ht["_observed"]) - {
            "first_ht_inclusive_cycles"}
        cases.append(ht_partial)
        for overrides in cases:
            with self.assertRaises(
                    scan_rate_diag.ProfileError, msg=str(overrides)):
                scan_rate_diag.parse_mux_phase_diag1_record(
                    mux_phase_diag1_v4_record_bytes(
                        evidence=True, **overrides), info)

    def test_phase_diag1_v3_corruption_still_rejected(self):
        # Corruption only, kept separate from the normal
        # incomplete records above: each case breaks exactly
        # one rule and must be rejected on its own.  In
        # particular reason 1 (unknown_class) is never
        # blanket-allowed for an incomplete record, so a
        # Fix2-style inconsistent record is not normalised.
        info = {"snapshot_id": 5, "reset_id": 2, "version": 3}
        kinds = ("first_t0_over", "max_t0")

        def incomplete(**values):
            # Normal incomplete shape (confirmed occupied
            # null, residuals invalid) with one field broken.
            merged = {
                "t0_occupied_complete": 0,
                "t0_handler_residual_valid": 0,
                "t0_occupied_residual_valid": 0,
                "t0_residual_reason": 4,
            }
            merged.update(values)
            overrides = self._diag1_both_kinds(**merged)
            overrides["_unobserved"] = {
                f"{kind}_t0_occupied_overlap_cycles"
                for kind in kinds}
            return overrides

        cases = []
        # Incomplete but residual reason 1 (unknown_class).
        cases.append(("incomplete_reason_unknown_class",
                      incomplete(t0_residual_reason=1)))
        # Incomplete but confirmed occupied present.
        cases.append(("incomplete_confirmed_occupied_present",
                      self._diag1_both_kinds(
                          t0_occupied_complete=0,
                          t0_handler_residual_valid=0,
                          t0_occupied_residual_valid=0,
                          t0_residual_reason=4)))
        # Residual valid while incomplete (confirmed occupied
        # correctly null, reason ok).
        cases.append(("incomplete_residual_valid",
                      incomplete(t0_handler_residual_valid=1,
                                 t0_occupied_residual_valid=1,
                                 t0_residual_reason=0)))
        # Stored-count inconsistency: omitted formula broken.
        cases.append(("stored_count_omitted_formula",
                      self._diag1_both_kinds(
                          usb_evidence_candidate_count=2)))
        # Stored-count inconsistency: stored !=
        # min(candidate, 4).
        cases.append(("stored_count_not_min_candidate_4",
                      self._diag1_both_kinds(
                          usb_evidence_candidate_count=5,
                          usb_evidence_omitted_count=4)))
        # Complete but occupied below handler.
        cases.append(("complete_occupied_below_handler",
                      self._diag1_both_kinds(
                          t0_occupied_overlap_cycles=100,
                          t0_occupied_overlap_raw_cycles=100)))
        # Unknown residual reason code.
        cases.append(("unknown_residual_reason_code",
                      self._diag1_both_kinds(
                          t0_residual_reason=99)))
        # Required slot missing.
        missing_slot = {}
        missing_slot["_unobserved"] = {
            f"{kind}_usb0_seq" for kind in kinds}
        cases.append(("required_slot_missing", missing_slot))
        # Unused slot present (stale).
        stale = self._diag1_both_kinds(usb1_seq=2)
        stale["_observed"] = {
            f"{kind}_usb1_seq" for kind in kinds}
        cases.append(("unused_slot_present", stale))
        for name, overrides in cases:
            with self.subTest(case=name):
                with self.assertRaises(
                        scan_rate_diag.ProfileError):
                    scan_rate_diag.parse_mux_phase_diag1_record(
                        mux_phase_diag1_v3_record_bytes(
                            evidence=True, **overrides), info)

    def test_phase_cause_bit_names_and_evidence_nulls(self):
        # Fix1: cause bits decode by name (incl. the new
        # DEADLINE_BEFORE_START bit, distinct from TIME_LIMIT),
        # and an unobtained extra_start_delta reads as null.
        self.assertEqual(
            scan_rate_diag.mux_phase_cause_bit_names(
                (1 << 3) | (1 << 11)),
            "ADC_INCREASE|DEADLINE_BEFORE_START")
        self.assertEqual(
            scan_rate_diag.mux_phase_cause_bit_names(1 << 10),
            "TIME_LIMIT")
        self.assertEqual(
            scan_rate_diag.mux_phase_cause_bit_names(0), "NONE")
        info = {"snapshot_id": 5, "reset_id": 2,
                "comparison_retry_enabled": 1}
        record = scan_rate_diag.parse_mux_phase_retry_record(
            mux_phase_retry_record_bytes(
                first_skipped_extra_start_delta_cycles=0xFFFFFFFF,
                first_skipped_valid_mask=0xDFFF & ~(1 << 11)),
            info)
        self.assertIsNone(
            record["first_skipped_extra_start_delta_cycles"])
        self.assertEqual(
            record["first_skipped_decision_delta_cycles"], 168)
        self.assertIsNone(record["first_skipped_attempt2_adc_before"])

    def test_phase_json_write_failure_reported_separately(self):
        # A JSON file failure is not an HID failure: exit 1 with
        # its own stderr message, on both success and partial paths.
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "missing-dir", "phase.json")
            stdout, stderr = io.StringIO(), io.StringIO()
            with redirect_stdout(stdout), redirect_stderr(stderr):
                exit_code = scan_rate_diag.run_mux_phase_mode(
                    FakeMuxPhaseDevice(),
                    self.phase_args(phase_json=path))
            self.assertEqual(exit_code, 1)
            self.assertIn("failed to write phase JSON",
                          stderr.getvalue())
            self.assertNotIn("hid_", stderr.getvalue())

    def test_phase_cli_combination_rejected(self):
        for argv in (
            ["scan_rate_diag.py", "--mux-phase", "--mux-fault"],
            ["scan_rate_diag.py", "--mux-phase", "--mux-dma"],
            ["scan_rate_diag.py", "--mux-phase", "--reset"],
            ["scan_rate_diag.py", "--mux-phase", "--duration", "10"],
        ):
            with patch.object(scan_rate_diag.sys, "argv", argv):
                with redirect_stderr(io.StringIO()):
                    with self.assertRaises(SystemExit) as ctx:
                        scan_rate_diag.main()
            self.assertNotEqual(ctx.exception.code, 0)

    def test_extension_corrupt_exits_nonzero_after_json(self):
        # v1 + extension.status=corrupt is saved to JSON, then the CLI
        # exits nonzero; unsupported extension and EMPTY exit zero.
        device = FakeMuxFaultDevice(state=2)
        device.ext_corrupt_page = 2
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "fault.json")
            stdout, stderr = io.StringIO(), io.StringIO()
            args = SimpleNamespace(mux_fault=True, fault_json=path)
            with redirect_stdout(stdout), redirect_stderr(stderr):
                exit_code = scan_rate_diag.run_mux_fault_mode(device, args)
            self.assertEqual(exit_code, 1)
            self.assertIn("extension is corrupt", stderr.getvalue())
            with open(path, encoding="utf-8") as f:
                import json
                obj = json.load(f)
        self.assertEqual(obj["extension"]["status"], "corrupt")
        self.assertEqual(obj["record"]["fields"]["fault_reason"], 6)
        self.assertEqual(obj["state"], "VALID")

        for device in (
            FakeMuxFaultDevice(state=2, ext_mode="unsupported"),
            FakeMuxFaultDevice(state=0),
        ):
            stdout = io.StringIO()
            args = SimpleNamespace(mux_fault=True, fault_json=None)
            with redirect_stdout(stdout):
                self.assertEqual(
                    scan_rate_diag.run_mux_fault_mode(device, args), 0)


if __name__ == "__main__":
    unittest.main()
