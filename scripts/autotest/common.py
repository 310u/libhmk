import hashlib
import json
import os
from pathlib import Path
import subprocess
import time
import tempfile

ROOT = Path(__file__).resolve().parents[2]


class Stop(Exception):
    def __init__(self, reason, code=3):
        super().__init__(reason)
        self.code = code


def require(ok, reason, code=3):
    if not ok:
        raise Stop(reason, code)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def save(path, value):
    # Publish only complete files and never replace a previous intent or result.
    with tempfile.NamedTemporaryFile(mode="w", dir=path.parent) as f:
        json.dump(value, f, sort_keys=True, indent=2)
        f.flush()
        os.fsync(f.fileno())
        os.link(f.name, path)
        directory = os.open(path.parent, os.O_DIRECTORY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)


class Runner:
    def __init__(self, folder, code=5, cwd=None):
        self.cwd = cwd or ROOT
        self.folder = folder
        self.code = code

    def __call__(self, *args, timeout=30, check=True, env=None, binary=False):
        argv = list(map(str, args))
        start = time.time_ns()
        prefix = self.folder / str(start)
        log = prefix.with_suffix(".log")
        save(prefix.with_suffix(".argv"), argv)
        with log.open("xb") as out:
            try:
                rc = subprocess.run(argv, cwd=self.cwd, stdout=out, stderr=subprocess.STDOUT,
                                    timeout=timeout, env=env).returncode
            except (OSError, subprocess.TimeoutExpired) as exc:
                save(prefix.with_suffix(".json"), dict(error=str(exc), end=time.time_ns()))
                raise Stop("PROCESS_ERROR", self.code) from exc
        save(prefix.with_suffix(".json"), dict(rc=rc, end=time.time_ns()))
        require(not check or rc == 0, "PROCESS_FAILED", self.code)
        return rc, log.read_bytes() if binary else log.read_text(errors="replace")
