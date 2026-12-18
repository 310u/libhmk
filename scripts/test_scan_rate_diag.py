#!/usr/bin/env python3

import struct
import unittest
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
                              interval=1, max_gap=None, csv="run.csv", histograms=False)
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


if __name__ == "__main__":
    unittest.main()
