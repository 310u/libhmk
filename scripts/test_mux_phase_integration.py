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
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from types import SimpleNamespace

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import scan_rate_diag  # noqa: E402

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")


def build_harness(tmp):
    gcc = shutil.which("gcc") or shutil.which("cc")
    if gcc is None:
        raise unittest.SkipTest("no C compiler for the firmware harness")
    exe = os.path.join(tmp, "mux_phase_harness")
    subprocess.run(
        [gcc, "-std=c11", "-Wall", "-Wextra", "-Werror",
         "-I", os.path.join(ROOT, "include"),
         "-include", os.path.join(ROOT, "test", "test_config.h"),
         "-DHMK_ADC_MUX_TIMER_DMA=1",
         "-DHMK_16K_EXPERIMENT_BOARD=1",
         os.path.join(ROOT, "scripts", "mux_phase_harness.c"),
         os.path.join(ROOT, "src", "mux_dma.c"),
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

    def run_cli(self, scenario):
        device = HarnessDevice(self.exe, scenario)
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


if __name__ == "__main__":
    unittest.main()
