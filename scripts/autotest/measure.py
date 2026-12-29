"""Single-flight, read-only diagnostic acquisition."""
import json
import sys
import time
import uuid

from . import device
from .common import require, save


def probe(run, *args):
    return run(sys.executable, "-c",
               "from scripts.autotest.device import diagnostic; import sys; diagnostic('send', *sys.argv[1:])",
               *args)[1]


def acquire(folder, run, variant, startup, context=None):
    start = time.monotonic()
    if startup == "dfu_leave":
        time.sleep(30)
    elapsed = time.monotonic()-start
    meta = dict(context or {})
    meta.setdefault("measurement_id", uuid.uuid4().hex)
    meta.update(startup=startup, variant=variant, start_monotonic=start, wait_seconds=elapsed,
                conditions=dict(cable="unknown", rgb="unknown", idle="unknown", hmkconf="unknown"))
    if startup == "already_running":
        meta["delivery"] = "NOT_APPLICABLE"
    save(folder/"measurement.json", meta)
    require(startup != "dfu_leave" or elapsed >= 30, "WAIT_SHORT", 6)
    for name, cmd, output in (("before.json", "--mux-fault", "--fault-json"),
                              ("snapshot.txt", "--mux-dma", None),
                              ("after.json", "--mux-fault", "--fault-json"),
                              ("phase.json", "--mux-phase", "--phase-json")):
        path = folder/name
        require(not path.exists(), "MEASUREMENT_EXISTS")
        log = probe(run, cmd, *([output, path] if output else []))
        if not output:
            with path.open("x") as stream:
                stream.write(log)
            require(log.strip(), "NO_SNAPSHOT", 6)
        else:
            require(path.is_file() and json.loads(path.read_text()), "NO_DIAGNOSTIC", 6)
    diag = json.loads((folder/"phase.json").read_text())["diag1"]
    require(diag["info"]["version"] == 6 and
            diag["record"]["diag1_post_a2"]["enabled"] is (variant == "on"), "VERSION", 5)
    return meta
