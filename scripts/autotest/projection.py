"""Typed projection of the diagnostic fields needed for offline review."""
from scripts import scan_rate_diag as diag
from .v6 import AGG, DETAIL, uint


def numbers(keys):
    return dict.fromkeys(keys, uint)


def boolean(value):
    return type(value) is bool


def enum(*names):
    return lambda value: isinstance(value, str) and value in names


def project(data, schema):
    if not isinstance(data, dict):
        return {}
    out = {}
    for key, rule in schema.items():
        if key not in data:
            continue
        value = data[key]
        if isinstance(rule, dict):
            out[key] = project(value, rule) if isinstance(value, dict) else None
        else:
            out[key] = value if rule(value) else None
    return out


PATHS = diag.MUX_DIAG1_PATH_NAMES
INFO = numbers(("version", "snapshot_id", "reset_id", "byte_length", "mode", "page_count",
                "diag_enabled", "comparison_retry_enabled", "profile_enabled",
                "allow_step0_complete", "allow_one_step"))
STATUS = enum("ok", "unsupported", "disabled", "error")
FAULT = {
    **numbers(("state_code", "record_id", "record_version", "secondary_fault_count",
               "current_reset_id", "current_adc_start_path")),
    "schema": enum("libhmk-mux-fault-v1"), "state": enum(*diag.MUX_FAULT_STATE_NAMES.values()),
    "fault_detected": boolean, "record": {"fields": numbers(diag.MUX_FAULT_FIELDS)},
    "extension": {"status": STATUS, "record": {"fields": numbers(diag.MUX_FAULT_EXT_FIELDS)}},
}
PATH = {
    **numbers(("count", "inclusive_valid_count", "inclusive_invalid_count", "capture_valid_count",
               "capture_invalid_count", "max_inclusive_cycles", "max_inclusive_seq",
               "max_capture_cycles", "max_capture_seq", "over_period_count")),
    "max_validity_status": enum("explicit"), "overrun_evidence": enum("measured", "unmeasured"),
}
EVENT = {
    **numbers(("reset_id", "start_serial", "adc_seq", "entry_cycle", "t0_cycles", "core_cycles",
               "capture_cycles", "post_core_cycles", "inclusive_cycles", "next_entry_interval",
               "next_state", "disposition", "reason_mask")),
    "path": enum(*PATHS), "capture_valid": boolean, "timing_valid": boolean,
}
POST_DETAIL = {
    **numbers(DETAIL), "path": enum(*PATHS),
    "remaining_cycles": lambda x: type(x) is int and -2**31 <= x < 2**31,
}
POST = {
    **numbers((*AGG, "valid_count_mod_2_32")),
    "max_inclusive": POST_DETAIL, "max_entry_to_a3": POST_DETAIL,
    "return_margin_status": enum("unmeasured", "not_achieved_at_a3", "pending_unmeasured_post_a3"),
}


def group(prefix):
    return numbers(k[len(prefix):] for k in diag.MUX_PHASE_DIAG1_FIELDS if k.startswith(prefix))


DIAG = {
    **numbers(diag.MUX_PHASE_DIAG1_FIELDS), "diag1_version": uint,
    "c1_config": group("c1_config_"), "current_config": group("current_config_"),
    "diag1_paths": dict.fromkeys(PATHS, PATH),
    "diag1_events": dict.fromkeys(diag.MUX_DIAG1_EVENT_NAMES + diag.MUX_DIAG1_OCC_EVENT_NAMES, EVENT),
    "diag1_deferred": {
        **group("deferred_"), "complete": boolean, "unprocessed_count": uint, "final_adc_seq": uint,
        "total_cycles": lambda x: type(x) is int and 0 <= x < 2**64,
        "cutoff_start_seq_distance_mod_2_32": uint, "processed_through_seq_distance_mod_2_32": uint,
        "seq_order_status": enum("modulo_unknown_full_turn"),
    },
    "diag1_primary_relation": {
        **group("primary_relation_"), "state": enum(*diag.MUX_DIAG1_PRIMARY_RELATION_NAMES.values()),
        "previous_path": enum(*PATHS), "previous_timing_valid": boolean, "generation_change": boolean,
        "restart_ht_replacement_count": uint, "restart_ht_retention": enum("startup_fixed_latest_restart_serial"),
    },
    "diag1_post_a2": {
        "enabled": boolean, "period_cycles": uint, "paths": dict.fromkeys(PATHS, POST),
        "elapsed_includes_interrupt_interruption": boolean,
        "unmeasured": enum("post_a3_save_epilogue_exception_return"),
    },
}
PHASE = {"info": INFO, "record": numbers(diag.MUX_PHASE_FIELDS)}
for name, schema in (("diag1", DIAG), ("retry", numbers(diag.MUX_PHASE_RETRY_FIELDS)),
                     ("ext", numbers(diag.MUX_PHASE_EXT_FIELDS)), ("b13", numbers(diag.MUX_PHASE_B13_FIELDS))):
    PHASE[name] = {"status": STATUS, "info": INFO, "record": schema}
