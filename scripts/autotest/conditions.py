"""Operator declarations, never device commands."""
import re

from .common import require

FIELDS = {"cable": None, "rgb": ("off", "static", "dynamic"),
          "idle": ("yes", "no"), "hmkconf": ("closed", "open")}


def normalize(values):
    require(isinstance(values, dict) and values.keys() <= FIELDS.keys(), "INVALID_CONDITIONS", 2)
    result = dict.fromkeys(FIELDS, "unknown")
    for name, value in values.items():
        choices = FIELDS[name]
        require(isinstance(value, str) and (value == "unknown" or
                (value in choices if choices else re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_-]{0,31}", value))),
                "INVALID_"+name.upper(), 2)
        result[name] = value
    return result
