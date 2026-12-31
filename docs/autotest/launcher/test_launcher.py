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
        def git(*args):
            return sp.check_output(["git", *args], cwd=root, text=True).strip()
        git("init", "-q", "-b", "feature/mochiko40he-autotest")
        for name in ("AGENTS.md", "docs/autotest/BROKER.md", "docs/autotest/PROGRESS.md"):
            (root / name).parent.mkdir(parents=True, exist_ok=True)
            (root / name).touch()
        git("add", ".")
        git("-c", "user.name=Test", "-c", "user.email=test@example.invalid", "commit", "-qm", "mock")
        git("worktree", "add", "-q", "--detach", str(other))
        alias = base / "alias"
        alias.symlink_to(root)
        launcher = base / "launch.py"
        launcher.write_text(source.replace('DOCS = "1e82077e40d795198c8590cd0af86fabc7b9804f"', 'DOCS = "HEAD"'))
        fake = base / "codex"
        fake.write_text("#!/bin/sh\necho called >> calls\nif test -f exitnow; then exit 17; fi\nexec sleep 15\n")
        fake.chmod(0o700)
        env = dict(os.environ, PATH=str(base)+":"+os.environ["PATH"])
        def launch(*args, cwd=root):
            return sp.Popen([sys.executable, "-I", launcher, *args], cwd=cwd, env=env)
        def check(rc, *args, cwd=root):
            assert launch(*args, cwd=cwd).wait(timeout=4) == rc
        check(0, "status")
        check(2, "invalid")
        check(1, "auto", cwd=other)
        children = [launch("broker"), launch("review", cwd=alias)]
        try:
            for _ in range(100):
                if (root/"calls").exists() and any(p.poll() == 75 for p in children):
                    break
                time.sleep(.025)
            assert sorted(p.poll() if p.poll() is not None else -1 for p in children) == [-1,75]
            check(75, "status")
            check(75)
            check(75, "broker", cwd=root/"docs")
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
        print("PASS: concurrent launch, aliases, subdirectories, linked worktree, SIGTERM, exit code, legacy CLI")
