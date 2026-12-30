"""Microsoft OS 2.0 GUID format shared by setup, SCons and AutoTest."""
import json
from pathlib import Path
import re

MARKER = ".autotest-ms-os-20.json"
GUID = re.compile(r"[0-9a-fA-F]{8}-(?:[0-9a-fA-F]{4}-){3}[0-9a-fA-F]{12}")


def normalize(value):
    if isinstance(value, str):
        if value.startswith("{") and value.endswith("}"):
            value = value[1:-1]
        if GUID.fullmatch(value):
            return "{" + value.upper() + "}"
    raise ValueError("INVALID_MS_OS_20_GUID")


def workspace_guid(keyboard):
    root = Path(__file__).resolve().parents[1]
    if Path.cwd().resolve() != root or keyboard != "mochiko40he":
        return None
    try:
        data = json.loads((root / MARKER).read_text())
    except FileNotFoundError:
        return None
    if data["workspace"] != str(root) or data["keyboard"] != keyboard:
        raise ValueError("GUID_WORKSPACE_MISMATCH")
    return normalize(data["guid"])
