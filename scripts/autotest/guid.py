"""Bind the generator request to the header and USB registry property."""
from contextlib import contextmanager
import re
import struct

from scripts import ms_os_20
from .common import Stop, require, save

NAME = "DeviceInterfaceGUIDs\0".encode("utf-16le")
PREFIX = struct.pack("<4H", 132, 4, 7, len(NAME)) + NAME + struct.pack("<H", 80)


@contextmanager
def generation(work, keyboard, requested):
    # Only a newly isolated workspace can contain this short-lived input.
    marker = work / ms_os_20.MARKER
    require(not marker.exists() and not marker.is_symlink(), "GUID_WORKSPACE", 4)
    if requested is None:
        yield
        return
    config = dict(workspace=str(work.resolve()), keyboard=keyboard, guid=ms_os_20.normalize(requested))
    save(marker, config)
    expected = marker.read_bytes()
    try:
        yield
        require(marker.is_file() and not marker.is_symlink() and marker.read_bytes() == expected, "GUID_INPUT_CHANGED", 4)
    finally:
        marker.unlink(missing_ok=True)


def canonical(value, reason):
    try:
        require(ms_os_20.normalize(value) == value, reason, 4)
    except ValueError as exc:
        raise Stop(reason, 4) from exc
    return value


def header(path):
    try:
        lines = re.findall(r"^#define MS_OS_20_GUID\b.*$", path.read_text(), re.M)
    except (OSError, UnicodeError) as exc:
        raise Stop("GUID_HEADER", 4) from exc
    require(len(lines) == 1, "GUID_HEADER", 4)
    value = "".join(re.findall(r"U16_TO_U8S_LE\('([A-F0-9{}-])'\)", lines[0]))
    canonical(value, "GUID_HEADER")
    tokens = [f"U16_TO_U8S_LE('{ch}')" for ch in value] + [r"U16_TO_U8S_LE('\0')"] * 2
    require(lines[0] == "#define MS_OS_20_GUID " + ", ".join(tokens), "GUID_HEADER", 4)
    return value


def descriptor(app):
    require(app.count(NAME) == 1 and app.count(PREFIX) == 1, "GUID_DESCRIPTOR", 4)
    offset = app.index(PREFIX) + len(PREFIX)
    data = app[offset:offset+80]
    require(len(data) == 80 and data[-4:] == bytes(4), "GUID_TERMINATOR", 4)
    try:
        value = data[:-4].decode("utf-16le")
    except UnicodeError as exc:
        raise Stop("GUID_ENCODING", 4) from exc
    return canonical(value, "GUID_VALUE"), offset


def provenance(app, path, request):
    value, offset = descriptor(app)
    require(header(path) == value, "GUID_HEADER_MISMATCH", 4)
    requested = request["requested"]
    setup = canonical(request["setup"], "GUID_SETUP")
    if requested is not None:
        require(requested == setup == value, "GUID_MISMATCH", 4)
    return dict(guid_mode="random" if requested is None else "explicit",
                ms_os_20_guid=value, guid_offset=offset)
