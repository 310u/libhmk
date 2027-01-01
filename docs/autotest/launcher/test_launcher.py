"""Offline Linux smoke tests. Only temporary Git repositories and fake CLIs."""
from pathlib import Path
import os
import shutil
import subprocess as sp
import sys
import tempfile
import time

if __name__ == "__main__":
    source = Path(__file__).with_name("hmkdev.py").read_text()
    with tempfile.TemporaryDirectory() as d:
        base = Path(d)
        root = base / "テスト repo"
        other = base / "other"
        root.mkdir()
        (root/"docs").mkdir()
        def git(*args):
            return sp.check_output(["git", *args], cwd=root, text=True).strip()
        git("init", "-q", "-b", "feature/mochiko40he-autotest")
        shutil.copy(Path(__file__).with_name("FIX9.md"), root / "FIX9.md")
        git("add", ".")
        git("-c", "user.name=Test", "-c", "user.email=test@example.invalid", "commit", "-qm", "mock")
        git("worktree", "add", "-q", "--detach", str(other))
        alias = base / "alias"
        alias.symlink_to(root)
        launcher = base / "launch.py"
        launcher.write_text(source)
        fake = base / "codex"
        fake.write_text("#!/bin/sh\necho called >> calls\nprintf %s \"$1\" > prompt\nif test -f exitnow; then exit 17; fi\nexec sleep 15\n")
        fake.chmod(0o700)
        env = dict(os.environ, PATH=str(base)+":"+os.environ["PATH"])
        def launch(*args, cwd=root):
            return sp.Popen([sys.executable, "-I", launcher, *args], cwd=cwd, env=env)
        def check(rc, *args, cwd=root):
            assert launch(*args, cwd=cwd).wait(timeout=4) == rc
        check(0, "status")
        check(2, "invalid")
        check(1, "auto", cwd=other)
        check(2, "broker")
        assert not (root / "calls").exists()
        children = [launch("fix9"), launch("review", cwd=alias)]
        try:
            for _ in range(100):
                if (root/"calls").exists() and any(p.poll() == 75 for p in children):
                    break
                time.sleep(.025)
            assert sorted(p.poll() if p.poll() is not None else -1 for p in children) == [-1,75]
            check(75, "status")
            check(75)
            check(75, "fix9", cwd=root/"docs")
            check(0, "status", cwd=other)
            assert (root/"calls").read_text().splitlines() == ["called"]
        finally:
            for p in children:
                if p.poll() is None:
                    p.terminate()
                    assert p.wait(timeout=4) == 143
        check(0, "status")
        (root / "exitnow").touch()
        check(17)
        check(0, "status")
        # Linux may truncate a 15-byte task name inside a UTF-8 character.
        noisy = sp.Popen([sys.executable, "-c",
            "import pathlib,time; pathlib.Path('/proc/self/comm').write_bytes("
            "b'x'*13 + bytes([0xe3,0x81])); print('ready',flush=True); time.sleep(30)"],
            cwd=root, stdout=sp.PIPE)
        try:
            assert noisy.stdout.readline() == b"ready\n"
            assert Path(f"/proc/{noisy.pid}/comm").read_bytes() == b"x"*13 + bytes([0xe3,0x81,10])
            check(0, "status")
            for mode in ([], ["auto"], ["fix9"]):
                check(17, *mode)
                prompt = (root/"prompt").read_text()
                assert (root/"FIX9.md").read_text().strip() in prompt
                assert "書込承認" in prompt and "--no-write" in prompt and "brokerは凍結" in prompt
                assert "F9i-14の最優先課題" in prompt and "F9i-12のISRは変更禁止" in prompt
                assert prompt.index("op8の世代照合区間の短縮") < prompt.index("Fault再発時の約1,944 cycles調査")
                assert "独立3/3" in prompt and "PHASE省略" in prompt
                assert "旧承認は失効" in prompt and "新しい本人承認後のみ" in prompt
                assert "F9i-13の最優先課題" not in prompt
                assert "可変元の再読禁止" in prompt and "16回全失敗" in prompt
                assert "復旧用は検証済みF9i-13" in prompt and "旧run再送" in prompt
                assert "C1中のop8成功数／試行数" in prompt
                assert "attempt0_t0_delta" in prompt and "D = I−P+T" in prompt
                assert "必ずターンを終了" in prompt and "承認は実行試行で失効" in prompt
                assert "F9i-11" in prompt and "mochiko40he_matrix_16k_hw_dma_mux" in prompt
                assert "mux_phase_diag1_unsupported" in prompt and "max-writes=1" in prompt
                assert "自動復旧禁止" in prompt and "先頭12桁" in prompt
            check(17, "review")
            assert "オフラインレビュー限定" in (root/"prompt").read_text()
            print("PASS: Fix9 defaults, approval instructions, frozen broker, offline review")
            fake.unlink()
            shutil.copy(shutil.which("sleep"), fake)
            legacy = sp.Popen([fake, "10"], cwd=root/"docs")
            try:
                check(75, "status")
                check(75, "review")
            finally:
                legacy.kill()
                legacy.wait()
            check(0, "status")
        finally:
            noisy.kill()
            noisy.wait()
            noisy.stdout.close()
        print("PASS: non-UTF-8 process name during status, launch and legacy CLI detection")
        print("PASS: concurrent launch, aliases, subdirectories, linked worktree, SIGTERM, exit code, legacy CLI")
