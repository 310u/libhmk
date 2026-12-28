"""C -> Python integration test for the mux DMA phase aggregate.

Compiles the real src/mux_dma.c into scripts/mux_phase_harness.c, feeds
it synthetic phase scenarios, and drives the actual
scripts/scan_rate_diag.py parser/CLI through a 64-byte HID stub.
Only the transport (device.write/read) is stubbed; every response
byte comes from the firmware code (172 + payload, or 255).
"""

import io
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from types import SimpleNamespace

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import scan_rate_diag  # noqa: E402

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")


def build_harness(tmp, profile=False, diag=False, post_a2=False):
    gcc = shutil.which("gcc") or shutil.which("cc")
    if gcc is None:
        raise unittest.SkipTest("no C compiler for the firmware harness")
    exe = os.path.join(
        tmp, "mux_phase_harness_profile" if profile
        else "mux_phase_harness_diag_post_a2" if post_a2
        else "mux_phase_harness_diag" if diag
        else "mux_phase_harness")
    subprocess.run(
        [gcc, "-std=c11", "-Wall", "-Wextra", "-Werror",
         "-I", os.path.join(ROOT, "include"),
         "-include", os.path.join(ROOT, "test", "test_config.h"),
         "-DHMK_ADC_MUX_TIMER_DMA=1",
         "-DHMK_16K_EXPERIMENT_BOARD=1",
         *(["-DMUX_DMA_PHASE_PROFILE_ENABLED=1"] if profile else []),
         *([ "-DHMK_MUX_DMA_USB_DIAG=1",
             "-DMUX_DIAG1_TEST_HOOKS=1"] if diag else []),
         *(["-DHMK_MUX_DIAG1_POST_A2=1"] if post_a2 else []),
         os.path.join(ROOT, "scripts", "mux_phase_harness.c"),
         os.path.join(ROOT, "src", "mux_dma.c"),
         os.path.join(ROOT, "src", "mux_diag1.c"),
         "-o", exe],
        check=True, capture_output=True, text=True)
    return exe


class HarnessDevice:
    """64-byte HID stub talking hex lines to the C harness."""

    def __init__(self, exe, scenario):
        self.proc = subprocess.Popen(
            [exe, scenario], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, text=True)
        self.ops = []
        self.queue = []

    def write(self, report):
        assert report[0] == 0 and len(report) == 65
        self.ops.append(report[2])
        self.proc.stdin.write(report[1:].hex() + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        assert line, "harness closed stdout"
        self.queue.append(bytes.fromhex(line.strip()))
        return len(report)

    def read(self, size, timeout_ms):
        return self.queue.pop(0)

    def close(self):
        self.proc.stdin.close()
        self.proc.wait(timeout=10)
        self.proc.stdout.close()


class FaultyHarnessDevice(HarnessDevice):
    """HarnessDevice with one injected HID failure.

    kind: "read" (OSError on read), "write" (OSError on write),
    "short0" / "short64" (write returns that many bytes).  The
    failing command is recorded in ops exactly once; nothing is
    forwarded to the harness for a failed/short write.
    """

    def __init__(self, exe, scenario, fail_op, fail_page=None,
                 kind="read"):
        super().__init__(exe, scenario)
        self.fail_op = fail_op
        self.fail_page = fail_page
        self.kind = kind
        self.failed = False
        self.pending_read_fail = False

    def _matches(self, report):
        op = report[2]
        page = None
        if op in (scan_rate_diag.MUX_OP_PHASE_PAGE,
                  scan_rate_diag.MUX_OP_PHASE_EXT_PAGE,
                  scan_rate_diag.MUX_OP_PHASE_RETRY_PAGE,
                  scan_rate_diag.MUX_OP_PHASE_B13_PAGE,
                  scan_rate_diag.MUX_OP_PHASE_DIAG1_PAGE):
            page = report[3] | (report[4] << 8)
        return (not self.failed and op == self.fail_op
                and (self.fail_page is None or page == self.fail_page))

    def write(self, report):
        if self._matches(report):
            self.failed = True
            if self.kind == "write":
                self.ops.append(report[2])
                raise OSError("HID write failed")
            if self.kind in ("short0", "short64"):
                self.ops.append(report[2])
                return 0 if self.kind == "short0" else 64
            result = super().write(report)
            self.pending_read_fail = True
            return result
        return super().write(report)

    def read(self, size, timeout_ms):
        if self.pending_read_fail:
            self.pending_read_fail = False
            raise OSError("HID read failed")
        return super().read(size, timeout_ms)


class MuxPhaseIntegrationTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = build_harness(cls.tmp.name)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def fetch(self, scenario):
        device = HarnessDevice(self.exe, scenario)
        try:
            return device, scan_rate_diag.fetch_mux_phase(device)
        finally:
            device.close()

    def run_cli(self, scenario, exe=None):
        device = HarnessDevice(exe or self.exe, scenario)
        stdout, stderr = io.StringIO(), io.StringIO()
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "phase.json")
            args = SimpleNamespace(mux_phase=True, phase_json=path)
            try:
                with redirect_stdout(stdout), redirect_stderr(stderr):
                    exit_code = scan_rate_diag.run_mux_phase_mode(
                        device, args)
            finally:
                device.close()
            obj = None
            if os.path.exists(path):
                with open(path, encoding="utf-8") as f:
                    obj = json.load(f)
        return device, exit_code, stdout.getvalue(), stderr.getvalue(), obj

    def run_cli_fault(self, scenario, fail_op, fail_page=None,
                      kind="read", phase_json=True, exe=None):
        device = FaultyHarnessDevice(
            exe or self.exe, scenario, fail_op, fail_page, kind)
        stdout, stderr = io.StringIO(), io.StringIO()
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "phase.json")
            args = SimpleNamespace(
                mux_phase=True,
                phase_json=path if phase_json else None)
            try:
                with redirect_stdout(stdout), redirect_stderr(stderr):
                    exit_code = scan_rate_diag.run_mux_phase_mode(
                        device, args)
            finally:
                device.close()
            obj = None
            if phase_json and os.path.exists(path):
                with open(path, encoding="utf-8") as f:
                    obj = json.load(f)
        return device, exit_code, stdout.getvalue(), stderr.getvalue(), obj

    def assert_continuity_agrees(self, result):
        record, ext = result["record"], result["ext"]["record"]
        for name in ("confirmed", "unknown", "mismatch"):
            self.assertEqual(record[f"continuity_{name}"],
                             ext[f"one_step_continuity_{name}"])

    def test_step0_confirmed_only(self):
        # Fix2 P0: STEP0-only confirmed must not corrupt the normal
        # record; normal continuity is ONE_STEP-only.
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "step0_confirmed")
        self.assertEqual(exit_code, 0, stderr)
        record, ext = obj["record"], obj["ext"]["record"]
        self.assertEqual(obj["ext"]["status"], "ok")
        self.assertEqual(record["one_step_phase_candidates"], 0)
        self.assertEqual(record["continuity_confirmed"], 0)
        self.assertEqual(record["continuity_unknown"], 0)
        self.assertEqual(record["continuity_mismatch"], 0)
        self.assertEqual(record["one_step_selected"], 0)
        self.assertEqual(record["one_step_adopted"], 0)
        self.assertEqual(ext["step0_candidates"], 1)
        self.assertEqual(ext["step0_continuity_confirmed"], 1)
        self.assertEqual(ext["step0_selected"], 1)
        self.assertEqual(ext["step0_adopted"], 0)
        self.assertEqual(ext["one_step_continuity_confirmed"], 0)
        self.assertEqual(obj["info"]["snapshot_id"],
                         obj["ext"]["info"]["snapshot_id"])
        self.assertEqual(obj["info"]["reset_id"],
                         obj["ext"]["info"]["reset_id"])
        self.assert_continuity_agrees(obj)

    def test_step0_unknown_only(self):
        _, result = self.fetch("step0_unknown")
        record, ext = result["record"], result["ext"]["record"]
        self.assertEqual(record["continuity_unknown"], 0)
        self.assertEqual(ext["step0_continuity_unknown"], 1)
        self.assertEqual(ext["step0_selected"], 0)
        self.assertEqual(ext["step0_adopted"], 0)
        self.assert_continuity_agrees(result)

    def test_step0_mismatch_only(self):
        _, result = self.fetch("step0_mismatch")
        record, ext = result["record"], result["ext"]["record"]
        self.assertEqual(record["continuity_mismatch"], 0)
        self.assertEqual(ext["step0_candidates"], 1)
        self.assertEqual(ext["step0_continuity_mismatch"], 1)
        self.assertEqual(ext["step0_selected"], 0)
        self.assert_continuity_agrees(result)

    def test_one_step_confirmed_only(self):
        _, result = self.fetch("one_step_confirmed")
        record, ext = result["record"], result["ext"]["record"]
        self.assertEqual(record["one_step_phase_candidates"], 1)
        self.assertEqual(record["continuity_confirmed"], 1)
        self.assertEqual(ext["one_step_continuity_confirmed"], 1)
        self.assertEqual(ext["step0_candidates"], 0)
        self.assert_continuity_agrees(result)

    def test_mixed_candidates(self):
        _, result = self.fetch("mixed")
        record, ext = result["record"], result["ext"]["record"]
        self.assertEqual(record["one_step_phase_candidates"], 1)
        self.assertEqual(record["continuity_confirmed"], 1)
        self.assertEqual(ext["one_step_continuity_confirmed"], 1)
        self.assertEqual(ext["step0_candidates"], 1)
        self.assertEqual(ext["step0_continuity_confirmed"], 1)
        self.assert_continuity_agrees(result)

    def test_no_candidates(self):
        _, result = self.fetch("none")
        record, ext = result["record"], result["ext"]["record"]
        self.assertEqual(record["total_comparisons"], 0)
        self.assertEqual(record["continuity_confirmed"], 0)
        self.assertEqual(ext["step0_candidates"], 0)
        self.assert_continuity_agrees(result)

    def test_reset_between_op9_and_op10(self):
        # Fix2 P1: diagnostic RESET after OP9 must be identified via
        # one QUERY, keep the normal record, save partial JSON and
        # exit nonzero; extension counters are not zero-filled.
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "reset_after_op9")
        self.assertEqual(exit_code, 1)
        self.assertIn("phase_snapshot_invalidated_by_reset", stderr)
        self.assertEqual(device.ops.count(scan_rate_diag.MUX_OP_QUERY), 1)
        self.assertEqual(obj["record"]["total_comparisons"], 1)
        ext = obj["ext"]
        self.assertEqual(ext["reason"],
                         "phase_snapshot_invalidated_by_reset")
        self.assertEqual(ext["snapshot_reset_id"],
                         obj["info"]["reset_id"])
        self.assertEqual(ext["current_reset_id"],
                         obj["info"]["reset_id"] + 1)
        self.assertNotIn("record", ext)

    def test_reset_mid_op11(self):
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "reset_mid_op11")
        self.assertEqual(exit_code, 1)
        self.assertIn("phase_ext_page_read_failed", stderr)
        self.assertEqual(obj["record"]["total_comparisons"], 1)
        self.assertNotIn("record", obj["ext"])

    def test_op10_unavailable_same_reset_with_feature_bit(self):
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "op10_unavailable")
        self.assertEqual(exit_code, 1)
        self.assertIn("phase_ext_snapshot_unavailable", stderr)
        self.assertEqual(obj["ext"]["reason"],
                         "phase_ext_snapshot_unavailable")
        self.assertEqual(obj["record"]["total_comparisons"], 1)
        self.assertNotIn("record", obj["ext"])

    def test_old_firmware_unsupported_exits_zero(self):
        device, exit_code, stdout, stderr, obj = self.run_cli("old_fw")
        self.assertEqual(exit_code, 0, stderr)
        self.assertEqual(obj["ext"]["status"], "unsupported")
        self.assertEqual(obj["record"]["total_comparisons"], 1)
        self.assertNotIn("record", obj["ext"])

    def test_query_failure_after_op10_255(self):
        for scenario in ("query_fail", "query_invalid"):
            device, exit_code, stdout, stderr, obj = self.run_cli(scenario)
            self.assertEqual(exit_code, 1, scenario)
            self.assertIn("phase_ext_query_failed", stderr)
            self.assertEqual(obj["ext"]["reason"],
                             "phase_ext_query_failed")
            self.assertEqual(obj["record"]["total_comparisons"], 1)
            self.assertNotIn("record", obj["ext"])


    def test_retry_record_step0_recovery(self):
        # B1.2: the Fix2 synthetic is an ADC-unstable legacy
        # attempt recovered by the early extra attempt into a
        # confirmed STEP0; retry identities hold end to end.
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "step0_confirmed")
        self.assertEqual(exit_code, 0, stderr)
        retry = obj["retry"]
        self.assertEqual(retry["status"], "ok")
        self.assertEqual(retry["info"]["snapshot_id"],
                         obj["info"]["snapshot_id"])
        self.assertEqual(retry["info"]["reset_id"],
                         obj["info"]["reset_id"])
        r = retry["record"]
        self.assertEqual(r["requested"], 1)
        self.assertEqual(r["executed"], 1)
        self.assertEqual(r["attempts"], 1)
        self.assertEqual(r["recovered"], 1)
        self.assertEqual(r["recovered_step0"], 1)
        self.assertEqual(r["recovered_normal"], 0)
        self.assertEqual(r["unresolved"], 0)
        self.assertEqual(r["unexpected_extra"], 0)
        self.assertEqual(r["pre_old_only"], 1)
        self.assertEqual(r["post_old_only"], 0)
        self.assertEqual(r["post_old_only"],
                         obj["record"]["old_only_accept"])
        self.assertEqual(r["identities_ok"], 1)
        self.assertEqual(r["execution_rate"], 1.0)
        self.assertEqual(r["recovery_rate"], 1.0)
        self.assertEqual(r["first_recovered_valid"], 1)
        self.assertEqual(r["first_recovered_legacy_count"], 1)
        self.assertEqual(r["first_recovered_phase_count"], 2)
        self.assertIn("phase_retry", stdout)

    def test_retry_mixed_identities(self):
        _, result = self.fetch("retry_mixed")
        r = result["retry"]["record"]
        self.assertEqual(r["requested"], 3)
        self.assertEqual(r["executed"], 2)
        self.assertEqual(r["attempts"], 2)
        self.assertEqual(r["recovered"], 2)
        self.assertEqual(r["recovered_step0"], 1)
        self.assertEqual(r["recovered_normal"], 1)
        self.assertEqual(r["skipped_cap"], 1)
        self.assertEqual(r["unresolved"], 0)
        self.assertEqual(r["identities_ok"], 1)
        self.assertEqual(r["first_skipped_valid"], 1)
        self.assertEqual(
            result["ext"]["record"]
            ["additional_observation_executed"],
            r["executed"] + r["unexpected_extra"])

    def test_retry_old_firmware_unsupported(self):
        device, exit_code, stdout, stderr, obj = self.run_cli("old_fw")
        self.assertEqual(exit_code, 0, stderr)
        self.assertEqual(obj["retry"]["status"], "unsupported")
        self.assertNotIn("record", obj["retry"])
        # One QUERY total decides both ext and retry support.
        self.assertEqual(device.ops.count(scan_rate_diag.MUX_OP_QUERY), 1)
        self.assertNotIn(
            scan_rate_diag.MUX_OP_PHASE_RETRY_SNAPSHOT, device.ops)

    def test_reset_before_op12_keeps_ext_partial(self):
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "reset_before_op12")
        self.assertEqual(exit_code, 1)
        self.assertIn("phase_snapshot_invalidated_by_reset", stderr)
        self.assertEqual(obj["ext"]["status"], "ok")
        self.assertEqual(obj["retry"]["reason"],
                         "phase_snapshot_invalidated_by_reset")
        self.assertNotIn("record", obj["retry"])
        self.assertEqual(obj["record"]["total_comparisons"], 1)

    def test_reset_mid_op13_partial_nonzero(self):
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "reset_mid_op13")
        self.assertEqual(exit_code, 1)
        self.assertIn("phase_retry_page_read_failed", stderr)
        self.assertEqual(obj["ext"]["status"], "ok")
        self.assertIn("info", obj["retry"])
        self.assertNotIn("record", obj["retry"])
        self.assertEqual(obj["record"]["total_comparisons"], 1)


    def test_b13_retry_follow_record(self):
        # B1.3: retry ISR followed by a GPIO_RANGE fault ISR on the
        # same start_serial; follow counters + first pair evidence
        # come from the real C aggregation.
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "retry_follow")
        self.assertEqual(exit_code, 0, stderr)
        b13 = obj["b13"]
        self.assertEqual(b13["status"], "ok")
        self.assertEqual(b13["info"]["snapshot_id"],
                         obj["info"]["snapshot_id"])
        self.assertEqual(b13["info"]["reset_id"],
                         obj["info"]["reset_id"])
        r = b13["record"]
        self.assertEqual(r["profile_enabled"], 0)
        self.assertIsNone(r["segment_t0_entry_to_first_obs_count"])
        self.assertEqual(r["retry_follow_count"], 1)
        self.assertEqual(r["retry_follow_fault_count"], 1)
        self.assertEqual(r["retry_follow_gpio_range"], 1)
        self.assertEqual(r["retry_follow_adc_range"], 0)
        self.assertEqual(r["retry_follow_order"], 0)
        self.assertEqual(r["retry_follow_interval_max_cycles"], 19699)
        self.assertEqual(r["retry_follow_prev_isr_max_cycles"], 18579)
        self.assertEqual(
            r["retry_follow_entry_to_gpio_max_cycles"], 500)
        self.assertEqual(r["first_follow_fault_valid"], 1)
        self.assertEqual(r["first_follow_fault_prev_isr_cycles"], 18579)
        self.assertEqual(
            r["first_follow_fault_follow_interval_cycles"], 19699)
        self.assertEqual(
            r["first_follow_fault_follow_legacy_detail_reason"], 4)
        self.assertEqual(r["first_follow_fault_follow_adc_before"], 42)
        self.assertIn("phase_b13", stdout)
        self.assertIn("first_follow_fault", stdout)

    def test_b13_profile_harness_segments(self):
        # Detailed-profile harness build: segment fields measured.
        exe = build_harness(self.tmp.name, profile=True)
        device = HarnessDevice(exe, "retry_follow")
        try:
            result = scan_rate_diag.fetch_mux_phase(device)
        finally:
            device.close()
        r = result["b13"]["record"]
        self.assertEqual(r["profile_enabled"], 1)
        self.assertEqual(r["profile_isr_count"], 1)
        self.assertEqual(r["profile_max_isr_total_cycles"], 7800)
        self.assertEqual(r["segment_t0_entry_to_first_obs_count"], 1)
        self.assertEqual(r["segment_t0_entry_to_first_obs_max_cycles"],
                         100)
        self.assertEqual(
            r["segment_t11_other_at_max_isr_cycles"], 1200)
        self.assertEqual(r["extra_attempt_max_cycles"], 500)
        self.assertEqual(r["extra_attempt_total_count"], 1)

    def test_b13fix1_unexpected_extra_follow(self):
        # F4: executed=0, unexpected_extra=1, follow_count=1 is
        # consistent (generated by real C aggregation) and the
        # CLI exits 0; unexpected_extra stays visible.
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "unexpected_extra_follow")
        self.assertEqual(exit_code, 0, stderr)
        retry = obj["retry"]["record"]
        self.assertEqual(retry["requested"], 0)
        self.assertEqual(retry["executed"], 0)
        self.assertEqual(retry["unexpected_extra"], 1)
        self.assertEqual(retry["identities_ok"], 1)
        self.assertEqual(obj["b13"]["record"]["retry_follow_count"], 1)
        self.assertEqual(
            obj["ext"]["record"]["additional_observation_executed"],
            retry["executed"] + retry["unexpected_extra"])

    def test_b13fix1_profile_anomaly_excluded(self):
        # F1: over-accounted sample excluded from segment
        # aggregates, counted in profile_anomaly_count; the valid
        # sample still sums exactly to its profile total.
        exe = build_harness(self.tmp.name, profile=True)
        device = HarnessDevice(exe, "profile_anomaly")
        try:
            result = scan_rate_diag.fetch_mux_phase(device)
        finally:
            device.close()
        r = result["b13"]["record"]
        self.assertEqual(r["profile_enabled"], 1)
        self.assertEqual(r["profile_isr_count"], 1)
        self.assertEqual(r["profile_anomaly_count"], 1)
        self.assertEqual(r["profile_max_isr_total_cycles"], 7800)
        self.assertEqual(
            r["segment_t5_build_at_max_isr_cycles"], 600)
        at_max_sum = sum(
            r[f"segment_{segment}_at_max_isr_cycles"]
            for segment in scan_rate_diag.MUX_PROFILE_SEGMENT_NAMES)
        self.assertEqual(at_max_sum, 7800)

    def test_b13_old_firmware_unsupported(self):
        device, exit_code, stdout, stderr, obj = self.run_cli("old_fw")
        self.assertEqual(exit_code, 0, stderr)
        self.assertEqual(obj["b13"]["status"], "unsupported")
        self.assertNotIn("record", obj["b13"])
        self.assertNotIn(
            scan_rate_diag.MUX_OP_PHASE_B13_SNAPSHOT, device.ops)

    def test_reset_before_op14_keeps_retry_partial(self):
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "reset_before_op14")
        self.assertEqual(exit_code, 1)
        self.assertIn("phase_b13_snapshot_unavailable", stderr)
        self.assertEqual(obj["retry"]["status"], "ok")
        self.assertEqual(obj["b13"]["reason"],
                         "phase_b13_snapshot_unavailable")
        self.assertNotIn("record", obj["b13"])

    def test_reset_mid_op15_partial_nonzero(self):
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "reset_mid_op15")
        self.assertEqual(exit_code, 1)
        self.assertIn("phase_b13_page_read_failed", stderr)
        self.assertEqual(obj["retry"]["status"], "ok")
        self.assertIn("info", obj["b13"])
        self.assertNotIn("record", obj["b13"])

    def test_hid_failure_op15_partial_json(self):
        device, exit_code, stdout, stderr, obj = self.run_cli_fault(
            "retry_follow", scan_rate_diag.MUX_OP_PHASE_B13_PAGE,
            fail_page=1, kind="read")
        self.assertEqual(exit_code, 1)
        self.assertEqual(obj["retry"]["status"], "ok")
        self.assertEqual(obj["b13"]["status"], "error")
        self.assertIn("info", obj["b13"])
        self.assertNotIn("record", obj["b13"])
        # No further queries after the physical disconnect.
        self.assertEqual(
            device.ops.count(scan_rate_diag.MUX_OP_PHASE_B13_PAGE), 2)

    def test_diag1_usb_correlation_record(self):
        # D01 harness: one C1 ISR, USB [entry+100, entry+1798)
        # inside T0 [entry, entry+2037): overlap 1698, host
        # residual 339 (synthetic).  Same OP8 generation.
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        diag1 = obj["diag1"]
        self.assertEqual(diag1["status"], "ok")
        self.assertEqual(diag1["info"]["snapshot_id"],
                         obj["info"]["snapshot_id"])
        self.assertEqual(diag1["info"]["reset_id"],
                         obj["info"]["reset_id"])
        r = diag1["record"]
        self.assertEqual(r["diag_enabled"], 1)
        self.assertEqual(r["allow_one_step"], 0)
        self.assertEqual(r["allow_step0_complete"], 0)
        self.assertEqual(r["profile_enabled"], 0)
        self.assertEqual(r["adc_isr_count"],
                         obj["record"]["total_comparisons"])
        self.assertEqual(r["usb_total_count"], 1)
        self.assertEqual(r["usb_c1_total_count"], 1)
        self.assertEqual(r["usb_max_cycles"], 1698)
        self.assertEqual(r["usb_c1_cause_rxflvl_count"], 1)
        self.assertEqual(r["t0_usb_count"], 1)
        self.assertEqual(r["t0_no_usb_count"], 0)
        self.assertEqual(r["t0_unknown_count"], 0)
        self.assertEqual(r["segment_t0_overlap_cycles"], 1698)
        self.assertEqual(r["nvic_unexpected_mask"], 0)
        self.assertEqual(r["mount_count"], 1)
        self.assertEqual(diag1["info"]["version"], 6)
        self.assertEqual(r["c1_config"]["period_n"], 1944)
        self.assertEqual(r["c1_config"]["compare_k"], 540)
        self.assertEqual(r["current_config"]["start_serial"], 2)
        self.assertEqual(r["adc_inclusive_max_cycles"], 6123)
        self.assertEqual(r["adc_core_max_cycles"], 6000)
        self.assertEqual(r["adc_inclusive_over_period_count"], 0)
        ev = r["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["t0_cycles"], 2037)
        self.assertEqual(ev["usb_class"], "usb")
        self.assertEqual(ev["usb_overlap_t0_cycles"], 1698)
        self.assertEqual(ev["t0_handler_residual_cycles"], 339)
        self.assertEqual(ev["t0_occupied_overlap_cycles"], 1937)
        self.assertEqual(ev["t0_occupied_residual_cycles"], 100)
        self.assertEqual(ev["t0_residual_cycles"], 339)
        self.assertEqual(ev["t0_residual_status"], "ok")
        self.assertEqual(ev["core_cycles"], 6000)
        self.assertEqual(ev["post_core_cycles"], 123)
        self.assertEqual(ev["inclusive_cycles"], 6123)
        self.assertEqual(ev["c1_config"]["period_n"], 1944)
        usb = ev["usb_events"][0]
        self.assertEqual(usb["handler_cycles"], 1698)
        self.assertEqual(usb["log_cycles"], 500)
        self.assertEqual(usb["occupied_cycles"], 2198)
        self.assertEqual(
            device.ops.count(
                scan_rate_diag.MUX_OP_PHASE_DIAG1_PAGE),
            scan_rate_diag.MUX_PHASE_DIAG1_PAGE_COUNT)
        self.assertIn("phase_diag1", stdout)
        self.assertIn("evidence max_t0", stdout)
        self.assertIsNone(ev["finalize_cycles"])
        self.assertIsNotNone(ev["capture_cycles"])
        self.assertIsNotNone(ev["deferred_cycles"])
        d = r["diag1_deferred"]
        self.assertEqual(d["enqueued_count"], 1)
        self.assertEqual(d["processed_count"], 1)
        self.assertEqual(d["pending_count"], 0)
        self.assertTrue(d["complete"])
        self.assertIsNone(r["diag1_first_ht"])

    def test_diag1_contradiction_unknown(self):
        # 5th T0 event contradicts NVIC state: UNKNOWN,
        # residuals null, raw overlap and counts kept.
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_contradiction", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        r = obj["diag1"]["record"]
        self.assertEqual(r["t0_unknown_count"], 1)
        self.assertEqual(r["t0_usb_count"], 0)
        self.assertEqual(r["contradiction_event_count"], 1)
        self.assertEqual(r["contradiction_adc_isr_count"], 1)
        self.assertEqual(r["t0_raw_overlap_isr_count"], 1)
        self.assertEqual(r["t0_raw_overlap_event_count"], 5)
        ev = r["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["usb_class"], "unknown")
        self.assertEqual(ev["usb_unknown_reason"], "dma1_inactive")
        self.assertIsNone(ev["t0_handler_residual_cycles"])
        self.assertIsNone(ev["t0_occupied_residual_cycles"])
        self.assertEqual(ev["usb_event_count"], 5)
        self.assertEqual(ev["usb_omitted_count"], 1)
        self.assertEqual(ev["usb_evidence_candidate_count"], 5)
        self.assertEqual(ev["usb_stored_count"], 4)
        self.assertEqual(ev["usb_evidence_omitted_count"], 1)
        self.assertTrue(ev["t0_occupied_complete"])
        self.assertEqual(
            [u["seq"] for u in ev["usb_events"]], [1, 2, 3, 4])


    def test_diag1_missing_u2_record(self):
        # Fix2 E2E: missing u2 reaches JSON with residuals
        # null, confirmed occupied null, raw/complete explicit,
        # exit 0 (not a corrupt record).
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_missing_u2", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        self.assertEqual(obj["diag1"]["status"], "ok")
        self.assertEqual(obj["diag1"]["info"]["version"], 6)
        ev = obj["diag1"]["record"]["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["usb_class"], "usb")
        self.assertEqual(ev["t0_handler_overlap_cycles"], 1698)
        self.assertIsNone(ev["t0_occupied_overlap_cycles"])
        self.assertEqual(ev["t0_occupied_overlap_raw_cycles"], 0)
        self.assertFalse(ev["t0_occupied_complete"])
        self.assertIsNone(ev["t0_handler_residual_cycles"])
        self.assertIsNone(ev["t0_occupied_residual_cycles"])
        self.assertEqual(ev["t0_residual_status"], "log_invalid")
        self.assertEqual(ev["usb_evidence_candidate_count"], 1)
        self.assertEqual(ev["usb_stored_count"], 1)
        usb = ev["usb_events"][0]
        self.assertIsNone(usb["log_end_cycle"])
        self.assertEqual(usb["time_invalid_reason"],
                         "log_end_missing")

    def test_diag1_occupied_only_evidence(self):
        # Fix2 E2E: occupied-only candidate is stored and
        # transferred even though usb_event_count is 0.
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_occupied_only", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        ev = obj["diag1"]["record"]["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["usb_event_count"], 0)
        self.assertEqual(ev["usb_evidence_candidate_count"], 1)
        self.assertEqual(ev["usb_stored_count"], 1)
        self.assertEqual(ev["usb_evidence_omitted_count"], 0)
        self.assertEqual(ev["t0_occupied_overlap_cycles"], 40)
        self.assertEqual(len(ev["usb_events"]), 1)
        self.assertEqual(ev["usb_events"][0]["seq"], 1)
        self.assertEqual(
            ev["usb_events"][0]["overlap_t0_occupied_cycles"], 40)

    def test_diag1_fix3_prio_mismatch_no_usb(self):
        # Fix3 A E2E: real NVIC snapshot OTGHS=0/WKUP=1, no
        # USB events, T0 [0, 2539).  UNKNOWN/
        # priority_inconsistent, residual contradiction with
        # zero individual contradictions, raw 0/0, occupied
        # incomplete with confirmed null, counts 0/0/0/0,
        # both residuals (and the legacy key) null, exit 0.
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_fix3_prio_mismatch", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        self.assertEqual(obj["diag1"]["status"], "ok")
        self.assertEqual(obj["diag1"]["info"]["version"], 6)
        self.assertEqual(obj["diag1"]["info"]["snapshot_id"],
                         obj["info"]["snapshot_id"])
        r = obj["diag1"]["record"]
        self.assertEqual(r["nvic_prio_otghs"], 0)
        self.assertEqual(r["nvic_prio_wkup"], 1)
        self.assertEqual(r["nvic_prio_dma1_ch1"], 1)
        # WKUP-prio bit (1<<2) + OTGHS/WKUP mismatch (1<<11).
        self.assertEqual(r["nvic_unexpected_mask"], (1 << 2) | (1 << 11))
        self.assertEqual(r["usb_total_count"], 0)
        self.assertEqual(r["t0_usb_count"], 0)
        self.assertEqual(r["t0_no_usb_count"], 0)
        self.assertEqual(r["t0_unknown_count"], 1)
        self.assertEqual(r["contradiction_event_count"], 0)
        self.assertEqual(r["contradiction_adc_isr_count"], 0)
        ev = r["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["t0_cycles"], 2539)
        self.assertEqual(ev["usb_class"], "unknown")
        self.assertEqual(ev["usb_unknown_reason"],
                         "priority_inconsistent")
        self.assertEqual(ev["contradiction_event_count"], 0)
        self.assertEqual(ev["t0_handler_overlap_cycles"], 0)
        self.assertIsNone(ev["t0_occupied_overlap_cycles"])
        self.assertEqual(ev["t0_occupied_overlap_raw_cycles"], 0)
        self.assertFalse(ev["t0_occupied_complete"])
        self.assertIsNone(ev["t0_handler_residual_cycles"])
        self.assertIsNone(ev["t0_occupied_residual_cycles"])
        self.assertIsNone(ev["t0_residual_cycles"])
        self.assertEqual(ev["t0_residual_status"], "contradiction")
        self.assertEqual(ev["t0_handler_residual_status"],
                         "contradiction")
        self.assertEqual(ev["t0_occupied_residual_status"],
                         "contradiction")
        self.assertEqual(ev["usb_event_count"], 0)
        self.assertEqual(ev["usb_evidence_candidate_count"], 0)
        self.assertEqual(ev["usb_stored_count"], 0)
        self.assertEqual(ev["usb_evidence_omitted_count"], 0)
        self.assertEqual(ev["usb_events"], [])
        self.assertEqual(
            device.ops.count(
                scan_rate_diag.MUX_OP_PHASE_DIAG1_PAGE),
            scan_rate_diag.MUX_PHASE_DIAG1_PAGE_COUNT)

    def test_diag1_fix3_missing_u2_mixed_normal(self):
        # Fix3 B E2E: serial 1 u0/u1=-100/-20 rel a0=100000
        # with u2 unacquired, serial 2 100/1800/2300, T0
        # [0, 2539).  YES/none, residual log_invalid,
        # contradiction 0, handler 1700, occupied raw 2200
        # incomplete with confirmed null, counts 1/2/2/0,
        # both residuals null, serial 1 u2 null while serial
        # 2 raw times are kept, exit 0.
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_fix3_missing_u2_mixed", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        self.assertEqual(obj["diag1"]["status"], "ok")
        self.assertEqual(obj["diag1"]["info"]["version"], 6)
        self.assertEqual(obj["diag1"]["info"]["snapshot_id"],
                         obj["info"]["snapshot_id"])
        r = obj["diag1"]["record"]
        self.assertEqual(r["nvic_unexpected_mask"], 0)
        self.assertEqual(r["usb_total_count"], 2)
        self.assertEqual(r["t0_usb_count"], 1)
        self.assertEqual(r["t0_no_usb_count"], 0)
        self.assertEqual(r["t0_unknown_count"], 0)
        self.assertEqual(r["contradiction_event_count"], 0)
        self.assertEqual(r["segment_t0_overlap_cycles"], 1700)
        self.assertEqual(r["t0_raw_overlap_isr_count"], 1)
        self.assertEqual(r["t0_raw_overlap_event_count"], 1)
        ev = r["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["t0_cycles"], 2539)
        self.assertEqual(ev["usb_class"], "usb")
        self.assertEqual(ev["usb_unknown_reason"], "none")
        self.assertEqual(ev["contradiction_event_count"], 0)
        self.assertEqual(ev["t0_handler_overlap_cycles"], 1700)
        self.assertIsNone(ev["t0_occupied_overlap_cycles"])
        self.assertEqual(ev["t0_occupied_overlap_raw_cycles"], 2200)
        self.assertFalse(ev["t0_occupied_complete"])
        self.assertIsNone(ev["t0_handler_residual_cycles"])
        self.assertIsNone(ev["t0_occupied_residual_cycles"])
        self.assertIsNone(ev["t0_residual_cycles"])
        self.assertEqual(ev["t0_residual_status"], "log_invalid")
        self.assertEqual(ev["usb_event_count"], 1)
        self.assertEqual(ev["usb_evidence_candidate_count"], 2)
        self.assertEqual(ev["usb_stored_count"], 2)
        self.assertEqual(ev["usb_evidence_omitted_count"], 0)
        self.assertEqual(
            [u["seq"] for u in ev["usb_events"]], [1, 2])
        first, second = ev["usb_events"]
        self.assertEqual(first["entry_cycle"], 99900)
        self.assertEqual(first["exit_cycle"], 99980)
        self.assertIsNone(first["log_end_cycle"])
        self.assertFalse(first["log_end_valid"])
        self.assertEqual(first["time_invalid_reason"],
                         "log_end_missing")
        self.assertEqual(second["entry_cycle"], 100100)
        self.assertEqual(second["exit_cycle"], 101800)
        self.assertEqual(second["log_end_cycle"], 102300)
        self.assertTrue(second["log_end_valid"])
        self.assertEqual(second["handler_cycles"], 1700)
        self.assertEqual(second["log_cycles"], 500)
        self.assertEqual(second["occupied_cycles"], 2200)
        self.assertEqual(
            second["overlap_t0_handler_cycles"], 1700)
        self.assertEqual(
            second["overlap_t0_occupied_cycles"], 2200)
        self.assertEqual(
            device.ops.count(
                scan_rate_diag.MUX_OP_PHASE_DIAG1_PAGE),
            scan_rate_diag.MUX_PHASE_DIAG1_PAGE_COUNT)

    def test_diag1_pending_explicit_incomplete(self):
        # Fix4: deferred never runs before OP8; the frozen
        # record states pending/unprocessed explicitly, has
        # no evidence yet, and is not fake-complete.
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_pending", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        self.assertEqual(obj["diag1"]["info"]["version"], 6)
        r = obj["diag1"]["record"]
        self.assertEqual(r["adc_isr_count"], 1)
        d = r["diag1_deferred"]
        self.assertEqual(d["enqueued_count"], 1)
        self.assertEqual(d["processed_count"], 0)
        self.assertEqual(d["pending_count"], 1)
        self.assertEqual(d["unprocessed_count"], 1)
        self.assertFalse(d["complete"])
        self.assertEqual(d["final_adc_seq"], 1)
        self.assertIsNone(r["diag1_evidence"]["max_t0"])
        self.assertIn("pending/unprocessed=1", stdout)

    def test_diag1_first_ht_dedicated(self):
        # Fix4: first HT readable from its dedicated section
        # with core/post/inclusive, no USB class NO after
        # deferred processing.
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_first_ht", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        r = obj["diag1"]["record"]
        ht = r["diag1_first_ht"]
        self.assertIsNotNone(ht)
        self.assertEqual(ht["adc_seq"], 1)
        self.assertEqual(ht["t0_cycles"], 2539)
        self.assertEqual(ht["core_cycles"], 6000)
        self.assertEqual(ht["post_core_cycles"], 900)
        self.assertEqual(ht["inclusive_cycles"], 6900)
        self.assertFalse(ht["period_overrun"])
        self.assertEqual(ht["outcome"], "held")
        self.assertEqual(ht["route"], "ht_hold")
        self.assertEqual(ht["usb_class"], "no_usb")
        self.assertTrue(ht["processed"])
        self.assertIn("first_ht adc_seq=1", stdout)

    def test_diag1_timing_invalid_queued_then_normal(self):
        # Timing-invalid queued candidate terminates as
        # UNKNOWN/invalid_time (null residuals/trio); the
        # normal candidate behind it still processes.
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_timing_invalid", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        r = obj["diag1"]["record"]
        self.assertEqual(r["adc_timing_invalid_count"], 1)
        d = r["diag1_deferred"]
        self.assertEqual(d["enqueued_count"], 2)
        self.assertEqual(d["processed_count"], 2)
        self.assertEqual(d["pending_count"], 0)
        self.assertTrue(d["complete"])
        ev = r["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["adc_seq"], 1)
        self.assertEqual(ev["usb_class"], "unknown")
        self.assertEqual(ev["usb_unknown_reason"],
                         "invalid_time")
        self.assertEqual(ev["t0_residual_status"],
                         "invalid_time")
        self.assertIsNone(ev["t0_handler_residual_cycles"])
        self.assertIsNone(ev["core_cycles"])
        self.assertIsNone(ev["post_core_cycles"])
        self.assertIsNone(ev["inclusive_cycles"])

    def test_diag1_dropped_max_next_best(self):
        # Queue-full dropped T0 3000 does not consume the
        # max; next-best 2500 earns MAX_T0 evidence, dropped
        # count marks the loss.
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_dropped_max", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        r = obj["diag1"]["record"]
        d = r["diag1_deferred"]
        self.assertEqual(d["enqueued_count"], 9)
        self.assertEqual(d["processed_count"], 9)
        self.assertEqual(d["dropped_count"], 1)
        self.assertEqual(d["pending_count"], 0)
        ev = r["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["adc_seq"], 10)
        self.assertEqual(ev["t0_cycles"], 2500)
        self.assertTrue(ev["reason_mask"] & (1 << 4))

    def test_diag1_first_ht_timing_invalid(self):
        # Dedicated first HT timing-invalid: section filled
        # and processed UNKNOWN, trio/period_overrun null.
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_first_ht_timing_invalid", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        r = obj["diag1"]["record"]
        self.assertEqual(r["adc_timing_invalid_count"], 1)
        ht = r["diag1_first_ht"]
        self.assertIsNotNone(ht)
        self.assertEqual(ht["adc_seq"], 1)
        self.assertIsNone(ht["core_cycles"])
        self.assertIsNone(ht["post_core_cycles"])
        self.assertIsNone(ht["inclusive_cycles"])
        self.assertIsNone(ht["period_overrun"])
        self.assertTrue(ht["processed"])
        self.assertEqual(ht["usb_class"], "unknown")


    def test_diag1_fix5_fast_no_1000(self):
        # Fix5 F5-1: fixed T0 260 x1000, deferred every
        # 4th: first HT detailed, other 999 FAST_NO.
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_fix5_fast_no", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        r = obj["diag1"]["record"]
        self.assertEqual(r["adc_isr_count"], 1000)
        d = r["diag1_deferred"]
        self.assertEqual(d["fast_no_count"], 999)
        self.assertEqual(d["enqueued_count"], 1)
        self.assertEqual(d["processed_count"], 1)
        self.assertEqual(d["dropped_count"], 0)
        self.assertEqual(d["pending_count"], 0)
        self.assertTrue(d["complete"])
        self.assertEqual(r["t0_no_usb_count"], 1000)
        self.assertEqual(
            r["t0_no_usb_total_lo"] +
            (r["t0_no_usb_total_hi"] << 32), 260000)
        self.assertEqual(r["t0_no_usb_max_cycles"], 260)
        ev = r["diag1_evidence"]["max_t0_no_usb"]
        self.assertEqual(ev["adc_seq"], 1)

    def test_diag1_fix5_queue_reuse_injection(self):
        # Fix5 F5-2: 9th candidate injected after the first
        # tail publication is processed once, in order.
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_fix5_queue_reuse", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        r = obj["diag1"]["record"]
        d = r["diag1_deferred"]
        self.assertEqual(d["enqueued_count"], 9)
        self.assertEqual(d["processed_count"], 9)
        self.assertEqual(d["pending_count"], 0)
        self.assertEqual(d["dropped_count"], 0)
        self.assertTrue(d["complete"])
        ev = r["diag1_evidence"]["max_t0_no_usb"]
        self.assertEqual(ev["adc_seq"], 9)
        self.assertEqual(ev["t0_cycles"], 268)

    def test_diag1_fix5_usb_rollover_evidence(self):
        # Fix5 F5-3: M-1, M, 1, 2 chronological in evidence,
        # sequence 0 never published.
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_fix5_usb_rollover", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        r = obj["diag1"]["record"]
        self.assertEqual(r["ring_latest_seq"], 2)
        self.assertEqual(r["ring_consumed_seq"], 2)
        ev = r["diag1_evidence"]["max_t0"]
        self.assertEqual(ev["usb_event_count"], 4)
        seqs = [u["seq"] for u in ev["usb_events"]]
        self.assertEqual(
            seqs, [0xFFFFFFFE, 0xFFFFFFFF, 1, 2])

    def test_diag1_fix6_rollover_paths_events(self):
        # Fix6: ADC seq M-1/M/0/1 + USB pos0 carryover,
        # v5 paths/events through OP8/OP16/17 JSON.
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_fix6_rollover", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        self.assertEqual(obj["diag1"]["info"]["version"], 6)
        r = obj["diag1"]["record"]
        self.assertEqual(r["ring_consumed_seq"], 2)
        self.assertEqual(r["ring_latest_seq"], 2)
        d = r["diag1_deferred"]
        self.assertEqual(d["pending_count"], 0)
        self.assertTrue(d["complete"])
        paths = r["diag1_paths"]
        self.assertEqual(paths["startup_ht"]["count"], 1)
        self.assertEqual(paths["normal_detailed"]["count"], 2)
        self.assertEqual(paths["primary_fault"]["count"], 1)
        events = r["diag1_events"]
        self.assertEqual(
            events["serial_first_ht"]["adc_seq"], 0xFFFFFFFE)
        self.assertEqual(events["normal_max"]["adc_seq"], 0)
        self.assertEqual(
            events["normal_before_primary"]["adc_seq"], 0)
        self.assertEqual(events["primary_fault"]["adc_seq"], 1)
        self.assertEqual(
            events["normal_before_primary"]
            ["next_entry_interval"], 17512)

    def test_diag1_fix7_restart_intervening(self):
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_fix7_restart_intervening", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        self.assertEqual(obj["diag1"]["info"]["version"], 6)
        r = obj["diag1"]["record"]
        events = r["diag1_events"]
        self.assertEqual(events["startup_ht"]["adc_seq"],
                         0xFFFFFFFE)
        self.assertEqual(events["startup_ht"]["start_serial"], 1)
        self.assertEqual(events["restart_ht"]["adc_seq"], 0)
        self.assertEqual(events["restart_ht"]["start_serial"], 2)
        self.assertEqual(
            events["normal_before_primary"]["adc_seq"],
            0xFFFFFFFF)
        self.assertEqual(
            events["normal_before_primary"]
            ["next_entry_interval"], 15552)
        self.assertEqual(events["primary_fault"]["adc_seq"], 1)
        relation = r["diag1_primary_relation"]
        self.assertEqual(relation["state"], "intervening")
        self.assertEqual(relation["intervening_count"], 1)
        self.assertTrue(relation["generation_change"])
        self.assertEqual(relation["previous_path"], "restart_ht")
        self.assertEqual(relation["previous_adc_seq"], 0)

    def test_diag1_fix7_startup_timing_invalid(self):
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_fix7_startup_invalid", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        r = obj["diag1"]["record"]
        self.assertEqual(r["adc_timing_invalid_count"], 1)
        path = r["diag1_paths"]["startup_ht"]
        self.assertEqual(path["count"], 1)
        self.assertIsNone(path["max_inclusive_cycles"])
        self.assertIsNone(path["max_inclusive_seq"])
        self.assertEqual(path["max_capture_cycles"], 100)
        self.assertEqual(path["max_capture_seq"], 1)
        self.assertEqual(path["inclusive_valid_count"], 0)
        self.assertEqual(path["inclusive_invalid_count"], 1)
        self.assertIsNone(
            r["diag1_events"]["startup_ht"]["inclusive_cycles"])

    def test_diag1_fix7_post_a2_off_on(self):
        # OFF: post-a2 fields null (never measured zero).
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_fix7_post_a2", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        post = obj["diag1"]["record"]["diag1_post_a2"]
        self.assertFalse(post["enabled"])
        self.assertIsNone(post["paths"]["normal_fast_no"])
        # ON: same scenario, a3 = a2 + 321 per ISR.
        exe = build_harness(self.tmp.name, diag=True,
                            post_a2=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "diag1_fix7_post_a2", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        r = obj["diag1"]["record"]
        post = r["diag1_post_a2"]
        self.assertTrue(post["enabled"])
        self.assertEqual(post["period_cycles"], 15552)
        self.assertEqual(
            post["unmeasured"],
            "post_a3_save_epilogue_exception_return")
        self.assertTrue(
            post["elapsed_includes_interrupt_interruption"])
        for path in ("startup_ht", "primary_fault"):
            entry = post["paths"][path]
            self.assertEqual(entry["count"], 1, path)
            self.assertEqual(entry["max_post_a2_cycles"], 321)
            self.assertEqual(
                entry["max_entry_to_a3_cycles"], 7221)
            self.assertEqual(
                entry["max_entry_to_a3"]["remaining_cycles"],
                8331)
            self.assertEqual(
                entry["return_margin_status"],
                "pending_unmeasured_post_a3")
        normal = post["paths"]["normal_fast_no"]
        self.assertEqual(normal["count"], 2)
        self.assertEqual(normal["max_post_a2_cycles"], 321)
        self.assertEqual(
            normal["max_entry_to_a3"]["next_entry_interval"],
            15552)

    def capture_diag1_raw(self, scenario, exe):
        # Run the real CLI once, capturing the exact OP17
        # record bytes the FW produced so corruption tests
        # copy that valid input and mutate one field.
        captured = {}
        original = scan_rate_diag.parse_mux_phase_diag1_record

        def wrapper(raw, info):
            captured["raw"] = bytes(raw)
            captured["info"] = dict(info)
            return original(raw, info)

        scan_rate_diag.parse_mux_phase_diag1_record = wrapper
        try:
            result = self.run_cli(scenario, exe=exe)
        finally:
            scan_rate_diag.parse_mux_phase_diag1_record = original
        return captured, result

    def assert_diag1_raw_mutation_rejected(
            self, captured, field, value):
        raw = bytearray(captured["raw"])
        index = scan_rate_diag.MUX_PHASE_DIAG1_V6_FIELDS.index(
            field)
        struct.pack_into("<I", raw, index * 4, value & 0xFFFFFFFF)
        with self.assertRaises(
                scan_rate_diag.ProfileError) as ctx:
            scan_rate_diag.parse_mux_phase_diag1_record(
                bytes(raw), captured["info"])
        self.assertEqual(ctx.exception.reason,
                         "corrupt_phase_diag1_record")
        self.assertIn(field, str(ctx.exception))

    def test_diag1_fix8_restart_no_intervening(self):
        # F8-1: M-1/M/0 serial 1 HT/normal/normal, then
        # seq 1 serial 2 primary fault, no restart HT.
        # FW relation is intervening/0/generation_change;
        # CLI must accept it in OFF and ON, keep those
        # values in JSON, and show the restart in display.
        for post_a2 in (False, True):
            exe = build_harness(self.tmp.name, diag=True,
                                post_a2=post_a2)
            device, exit_code, stdout, stderr, obj = \
                self.run_cli(
                    "diag1_fix8_restart_no_intervening",
                    exe=exe)
            self.assertEqual(exit_code, 0, stderr)
            self.assertIn(scan_rate_diag.
                          MUX_OP_PHASE_DIAG1_SNAPSHOT,
                          device.ops)
            self.assertIn(scan_rate_diag.
                          MUX_OP_PHASE_DIAG1_PAGE, device.ops)
            r = obj["diag1"]["record"]
            events = r["diag1_events"]
            self.assertEqual(events["startup_ht"]["adc_seq"],
                             0xFFFFFFFE)
            self.assertEqual(
                events["startup_ht"]["start_serial"], 1)
            self.assertIsNone(events["restart_ht"])
            self.assertEqual(
                events["normal_before_primary_occurrence"]
                ["adc_seq"], 0)
            self.assertEqual(
                events["normal_before_primary_occurrence"]
                ["start_serial"], 1)
            self.assertEqual(
                events["primary_fault_occurrence"]["adc_seq"],
                1)
            self.assertEqual(
                events["primary_fault_occurrence"]
                ["start_serial"], 2)
            relation = r["diag1_primary_relation"]
            self.assertEqual(relation["state"], "intervening")
            self.assertEqual(relation["intervening_count"], 0)
            self.assertTrue(relation["generation_change"])
            self.assertEqual(relation["previous_path"],
                             "normal_fast_no")
            self.assertEqual(relation["previous_adc_seq"], 0)
            self.assertEqual(
                relation["previous_start_serial"], 1)
            self.assertIn("restart_intervened=True", stdout)
            post = r["diag1_post_a2"]
            self.assertEqual(post["enabled"], post_a2)
            if post_a2:
                self.assertEqual(
                    post["paths"]["startup_ht"]["count"], 1)
                self.assertEqual(
                    post["paths"]["restart_ht"]["count"], 0)
                self.assertIsNone(
                    post["paths"]["restart_ht"]
                    ["max_entry_to_a3_cycles"])

    def test_diag1_fix8_ht_same_serial_and_sequence(self):
        # F8-2: every ISR serial 2, HT/normal/HT/primary.
        # The repeat HT is startup side, never restart.
        for post_a2 in (False, True):
            exe = build_harness(self.tmp.name, diag=True,
                                post_a2=post_a2)
            device, exit_code, stdout, stderr, obj = \
                self.run_cli("diag1_fix8_ht_same_serial",
                             exe=exe)
            self.assertEqual(exit_code, 0, stderr)
            r = obj["diag1"]["record"]
            paths = r["diag1_paths"]
            self.assertEqual(paths["startup_ht"]["count"], 2)
            self.assertEqual(paths["restart_ht"]["count"], 0)
            events = r["diag1_events"]
            self.assertEqual(events["startup_ht"]["adc_seq"],
                             1)
            self.assertEqual(
                events["startup_ht"]["start_serial"], 2)
            self.assertIsNone(events["restart_ht"])
            relation = r["diag1_primary_relation"]
            self.assertEqual(relation["state"], "intervening")
            self.assertEqual(relation["intervening_count"], 1)
            self.assertFalse(relation["generation_change"])
            self.assertEqual(relation["previous_path"],
                             "startup_ht")
            self.assertEqual(relation["previous_adc_seq"], 3)
            self.assertEqual(
                relation["restart_ht_replacement_count"], 0)
            if post_a2:
                post = r["diag1_post_a2"]["paths"]
                self.assertEqual(post["startup_ht"]["count"],
                                 2)
                self.assertEqual(post["restart_ht"]["count"],
                                 0)
        # HT serials 2,2,3,3,4: startup 2, restart 3,
        # startup slot first serial 2, restart slot
        # serial 4, one replacement.
        for post_a2 in (False, True):
            exe = build_harness(self.tmp.name, diag=True,
                                post_a2=post_a2)
            device, exit_code, stdout, stderr, obj = \
                self.run_cli(
                    "diag1_fix8_ht_serial_sequence", exe=exe)
            self.assertEqual(exit_code, 0, stderr)
            r = obj["diag1"]["record"]
            paths = r["diag1_paths"]
            self.assertEqual(paths["startup_ht"]["count"], 2)
            self.assertEqual(paths["restart_ht"]["count"], 3)
            events = r["diag1_events"]
            self.assertEqual(events["startup_ht"]["adc_seq"],
                             1)
            self.assertEqual(
                events["startup_ht"]["start_serial"], 2)
            self.assertEqual(events["restart_ht"]["adc_seq"],
                             5)
            self.assertEqual(
                events["restart_ht"]["start_serial"], 4)
            self.assertEqual(
                r["diag1_primary_relation"]
                ["restart_ht_replacement_count"], 1)
            if post_a2:
                post = r["diag1_post_a2"]["paths"]
                self.assertEqual(post["startup_ht"]["count"],
                                 2)
                self.assertEqual(post["restart_ht"]["count"],
                                 3)

    def test_diag1_fix8_previous_mutations_from_post_a2(self):
        # F8-3: copy the valid immediate record from
        # diag1_fix7_post_a2 (previous reset 0, serial 2,
        # path 2) and mutate one previous field at a time.
        exe = build_harness(self.tmp.name, diag=True)
        captured, result = self.capture_diag1_raw(
            "diag1_fix7_post_a2", exe)
        device, exit_code, stdout, stderr, obj = result
        self.assertEqual(exit_code, 0, stderr)
        relation = obj["diag1"]["record"][
            "diag1_primary_relation"]
        self.assertEqual(relation["state"], "immediate")
        self.assertEqual(relation["previous_reset_id"], 0)
        self.assertEqual(relation["previous_start_serial"], 2)
        self.assertEqual(relation["previous_path"],
                         "normal_fast_no")
        # Original input is accepted again unchanged.
        scan_rate_diag.parse_mux_phase_diag1_record(
            captured["raw"], captured["info"])
        for field, value in (
                ("primary_relation_previous_reset_id", 99),
                ("primary_relation_previous_start_serial", 99),
                ("primary_relation_previous_path", 4),
                ("primary_relation_previous_timing_valid", 0),
                ("primary_relation_previous_adc_seq", 2)):
            self.assert_diag1_raw_mutation_rejected(
                captured, field, value)

    def test_diag1_fix8_post_a2_mutations_from_harness(self):
        # F8-4: ON startup_ht detail is seq 1, inclusive
        # 6900, post_a2 321, entry_to_a3 7221, remaining
        # 8331.  Mutating only the aggregate seq or only
        # the aggregate time (7221 -> 15551, still below
        # the period) must be rejected naming the field.
        exe = build_harness(self.tmp.name, diag=True,
                            post_a2=True)
        captured, result = self.capture_diag1_raw(
            "diag1_fix7_post_a2", exe)
        device, exit_code, stdout, stderr, obj = result
        self.assertEqual(exit_code, 0, stderr)
        entry = obj["diag1"]["record"]["diag1_post_a2"][
            "paths"]["startup_ht"]
        self.assertEqual(entry["max_entry_to_a3_seq"], 1)
        self.assertEqual(entry["max_entry_to_a3_cycles"],
                         7221)
        self.assertEqual(
            entry["max_entry_to_a3"]["adc_seq"], 1)
        self.assertEqual(
            entry["max_entry_to_a3"]["inclusive_cycles"],
            6900)
        self.assertEqual(
            entry["max_entry_to_a3"]["post_a2_cycles"], 321)
        self.assertEqual(
            entry["max_entry_to_a3"]["entry_to_a3_cycles"],
            7221)
        self.assertEqual(
            entry["max_entry_to_a3"]["remaining_cycles"],
            8331)
        scan_rate_diag.parse_mux_phase_diag1_record(
            captured["raw"], captured["info"])
        for field, value in (
                ("post_a2_startup_ht_max_entry_to_a3_seq", 88),
                ("post_a2_startup_ht_max_entry_to_a3_cycles",
                 15551)):
            self.assert_diag1_raw_mutation_rejected(
                captured, field, value)

    def test_diag1_old_firmware_unsupported(self):
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "old_fw", exe=exe)
        self.assertEqual(exit_code, 0, stderr)
        self.assertEqual(obj["diag1"]["status"], "unsupported")
        self.assertNotIn("record", obj["diag1"])
        self.assertNotIn(
            scan_rate_diag.MUX_OP_PHASE_DIAG1_SNAPSHOT, device.ops)

    def test_diag1_normal_build_unsupported(self):
        # Normal C1 harness: no Diag1 feature bit, op 16 never
        # sent, diag1 reported unsupported (never zero).
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "step0_confirmed")
        self.assertEqual(exit_code, 0, stderr)
        self.assertEqual(obj["diag1"]["status"], "unsupported")
        self.assertNotIn(
            scan_rate_diag.MUX_OP_PHASE_DIAG1_SNAPSHOT, device.ops)

    def test_reset_before_op16_keeps_b13_partial(self):
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "reset_before_op16", exe=exe)
        self.assertEqual(exit_code, 1)
        self.assertIn("phase_diag1_snapshot_unavailable", stderr)
        self.assertEqual(obj["b13"]["status"], "ok")
        self.assertEqual(obj["diag1"]["reason"],
                         "phase_diag1_snapshot_unavailable")
        self.assertNotIn("record", obj["diag1"])
        # No automatic OP8 refetch after the RESET.
        self.assertEqual(
            device.ops.count(scan_rate_diag.MUX_OP_PHASE_SNAPSHOT),
            1)

    def test_reset_mid_op17_partial_nonzero(self):
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "reset_mid_op17", exe=exe)
        self.assertEqual(exit_code, 1)
        self.assertIn("phase_diag1_page_read_failed", stderr)
        self.assertEqual(obj["b13"]["status"], "ok")
        self.assertIn("info", obj["diag1"])
        self.assertNotIn("record", obj["diag1"])

    def test_hid_failure_op17_partial_json(self):
        exe = build_harness(self.tmp.name, diag=True)
        device, exit_code, stdout, stderr, obj = self.run_cli_fault(
            "diag1", scan_rate_diag.MUX_OP_PHASE_DIAG1_PAGE,
            fail_page=10, kind="read", exe=exe)
        self.assertEqual(exit_code, 1)
        self.assertEqual(obj["b13"]["status"], "ok")
        self.assertEqual(obj["diag1"]["status"], "error")
        self.assertIn("info", obj["diag1"])
        self.assertNotIn("record", obj["diag1"])
        # Pages 0..10 attempted once; no resend / refetch.
        self.assertEqual(
            device.ops.count(
                scan_rate_diag.MUX_OP_PHASE_DIAG1_PAGE), 11)
        self.assertEqual(
            device.ops.count(scan_rate_diag.MUX_OP_PHASE_SNAPSHOT),
            1)

    def test_adc_sequence_regression_no_recovery(self):
        # Fix1 P0 case A generated through the common judgement
        # functions in the harness: recovery 0, unresolved_global,
        # ADC_INCREASE cause, same IDs across OP8-13.
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "adc_sequence_regression")
        self.assertEqual(exit_code, 0, stderr)
        self.assertEqual(obj["info"]["snapshot_id"],
                         obj["ext"]["info"]["snapshot_id"])
        self.assertEqual(obj["info"]["snapshot_id"],
                         obj["retry"]["info"]["snapshot_id"])
        self.assertEqual(obj["info"]["reset_id"],
                         obj["retry"]["info"]["reset_id"])
        r = obj["retry"]["record"]
        self.assertEqual(r["requested"], 1)
        self.assertEqual(r["executed"], 1)
        self.assertEqual(r["attempts"], 1)
        self.assertEqual(r["recovered"], 0)
        self.assertEqual(r["unresolved"], 1)
        self.assertEqual(r["unresolved_global"], 1)
        self.assertEqual(r["identities_ok"], 1)
        self.assertEqual(r["first_unresolved_valid"], 1)
        self.assertEqual(r["first_unresolved_main_cause"], 1)
        self.assertTrue(r["first_unresolved_cause_bits"] & (1 << 3))
        self.assertEqual(r["first_unresolved_legacy_count"], 1)
        self.assertEqual(r["first_unresolved_phase_count"], 2)
        self.assertEqual(
            obj["ext"]["record"]["additional_observation_executed"], 1)
        self.assertEqual(
            obj["ext"]["record"]["additional_observation_recovered"], 0)
        self.assertEqual(obj["record"]["one_step_adopted"], 0)
        self.assertEqual(obj["ext"]["record"]["step0_adopted"], 0)
        self.assertIn("ADC_INCREASE", stdout)

    def test_adc_half_mismatch_skipped_not_reobservable(self):
        # Fix1 P0 case B definition: ADC_UNSTABLE, requested 1,
        # executed 0, skipped_not_reobservable 1, never recovered.
        device, exit_code, stdout, stderr, obj = self.run_cli(
            "adc_half_mismatch")
        self.assertEqual(exit_code, 0, stderr)
        r = obj["retry"]["record"]
        self.assertEqual(r["requested"], 1)
        self.assertEqual(r["executed"], 0)
        self.assertEqual(r["attempts"], 0)
        self.assertEqual(r["recovered"], 0)
        self.assertEqual(r["skipped_not_reobservable"], 1)
        self.assertEqual(r["identities_ok"], 1)
        self.assertTrue(r["first_skipped_cause_bits"] & (1 << 6))
        self.assertIn("HALF_CROSSING", stdout)

    def test_hid_failures_op13_partial_json(self):
        # Fix1 P2: read/write OSError and short writes (0 and 64)
        # at the first and a middle OP13 page keep info/record/ext
        # and retry.info, mark retry.status=error with no fabricated
        # retry.record, exit 1, and send no further commands.
        reasons = {
            "read": "hid_read_failed",
            "write": "hid_write_failed",
            "short0": "hid_short_write",
            "short64": "hid_short_write",
        }
        for page in (0, 5):
            for kind, reason in reasons.items():
                with self.subTest(page=page, kind=kind):
                    device, exit_code, stdout, stderr, obj = \
                        self.run_cli_fault(
                            "step0_confirmed",
                            scan_rate_diag.MUX_OP_PHASE_RETRY_PAGE,
                            fail_page=page, kind=kind)
                    self.assertEqual(exit_code, 1)
                    self.assertIn(reason, stderr)
                    self.assertIn(f"op13", stderr)
                    self.assertIsNotNone(obj)
                    self.assertEqual(
                        obj["record"]["total_comparisons"], 1)
                    self.assertEqual(obj["ext"]["status"], "ok")
                    retry = obj["retry"]
                    self.assertEqual(retry["status"], "error")
                    self.assertEqual(retry["reason"], reason)
                    self.assertIn("info", retry)
                    self.assertNotIn("record", retry)
                    failure = retry["failure"]
                    self.assertEqual(failure["op"], 13)
                    self.assertEqual(failure["page"], page)
                    self.assertEqual(
                        failure["snapshot_id"],
                        obj["info"]["snapshot_id"])
                    self.assertEqual(
                        failure["reset_id"], obj["info"]["reset_id"])
                    if kind.startswith("short"):
                        self.assertEqual(
                            failure["expected_bytes"], 65)
                        self.assertEqual(
                            failure["actual_bytes"],
                            0 if kind == "short0" else 64)
                    # No extra query/resend/RESET after disconnect.
                    self.assertEqual(device.ops[-1], 13)
                    self.assertEqual(device.ops.count(13), page + 1)
                    self.assertEqual(
                        device.ops.count(
                            scan_rate_diag.MUX_OP_QUERY), 1)
                    self.assertNotIn(
                        scan_rate_diag.MUX_OP_RESET, device.ops)
                    self.assertEqual(device.ops.count(8), 1)

    def test_hid_failures_representative_ops(self):
        # OP0 QUERY, OP9 page, OP11 page and OP12 representatives.
        cases = (
            # (fail_op, fail_page, kind, check)
            (scan_rate_diag.MUX_OP_QUERY, None, "read", "query"),
            (scan_rate_diag.MUX_OP_PHASE_PAGE, 3, "read", "op9"),
            (scan_rate_diag.MUX_OP_PHASE_PAGE, 0, "short64", "op9"),
            (scan_rate_diag.MUX_OP_PHASE_EXT_PAGE, 2, "write", "op11"),
            (scan_rate_diag.MUX_OP_PHASE_RETRY_SNAPSHOT, None,
             "write", "op12"),
            (scan_rate_diag.MUX_OP_PHASE_SNAPSHOT, None, "read", "op8"),
        )
        for fail_op, fail_page, kind, check in cases:
            with self.subTest(check=check, kind=kind):
                device, exit_code, stdout, stderr, obj = \
                    self.run_cli_fault(
                        "step0_confirmed", fail_op,
                        fail_page=fail_page, kind=kind)
                self.assertEqual(exit_code, 1)
                self.assertIsNotNone(obj)
                self.assertEqual(device.ops[-1], fail_op)
                self.assertNotIn(scan_rate_diag.MUX_OP_RESET,
                                 device.ops)
                self.assertLessEqual(device.ops.count(8), 1)
                if check == "query":
                    # QUERY wrapping keeps the original HID error;
                    # normal/ext records are kept, no retry record.
                    self.assertIn("hid_read_failed", stderr)
                    self.assertEqual(
                        obj["record"]["total_comparisons"], 1)
                    self.assertEqual(obj["ext"]["status"], "ok")
                    self.assertEqual(obj["retry"]["status"], "error")
                    self.assertNotIn("record", obj["retry"])
                    failure = obj["retry"]["failure"]
                    self.assertEqual(
                        failure["original_reason"], "hid_read_failed")
                    self.assertEqual(failure["op"], 0)
                    self.assertEqual(
                        device.ops.count(
                            scan_rate_diag.MUX_OP_QUERY), 1)
                elif check == "op9":
                    # Info obtained before OP9 is kept with the
                    # failure reason; no record is fabricated.
                    self.assertIn("info", obj)
                    self.assertNotIn("record", obj)
                    self.assertEqual(obj["failure"]["op"], 9)
                    self.assertEqual(
                        obj["failure"]["page"], fail_page)
                    self.assertEqual(
                        obj["failure"]["snapshot_id"],
                        obj["info"]["snapshot_id"])
                elif check == "op11":
                    self.assertEqual(
                        obj["record"]["total_comparisons"], 1)
                    self.assertEqual(obj["ext"]["status"], "error")
                    self.assertIn("info", obj["ext"])
                    self.assertNotIn("record", obj["ext"])
                    # No retry QUERY after a physical disconnect.
                    self.assertNotIn(
                        scan_rate_diag.MUX_OP_QUERY, device.ops)
                elif check == "op12":
                    self.assertEqual(obj["ext"]["status"], "ok")
                    self.assertEqual(obj["retry"]["status"], "error")
                    self.assertNotIn("record", obj["retry"])
                    self.assertEqual(obj["retry"]["failure"]["op"], 12)
                elif check == "op8":
                    self.assertNotIn("record", obj)
                    self.assertEqual(obj["failure"]["op"], 8)
                    self.assertIsNone(obj["failure"]["snapshot_id"])

    def test_hid_failure_without_phase_json_is_explicit(self):
        device, exit_code, stdout, stderr, obj = self.run_cli_fault(
            "step0_confirmed",
            scan_rate_diag.MUX_OP_PHASE_RETRY_PAGE,
            fail_page=0, kind="read", phase_json=False)
        self.assertEqual(exit_code, 1)
        self.assertIn("hid_read_failed", stderr)
        self.assertIn("op13", stderr)


if __name__ == "__main__":
    unittest.main()
