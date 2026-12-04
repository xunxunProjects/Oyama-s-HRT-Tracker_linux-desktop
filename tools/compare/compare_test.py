#!/usr/bin/env python3
"""Regression tests for compare.py's fail-closed behavior."""

import copy
import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
COMPARE = HERE / "compare.py"


def scenario(value=1.0):
    return {
        "timeH": [0.0, 1.0],
        "concPGmL": [value, value],
        "concPGmL_E2": [value, value],
        "concPGmL_CPA": [0.0, 0.0],
        "concNGdL_T": [0.0, 0.0],
        "interp": {"e2": [value], "cpa": [0.0], "t": [0.0]},
        "auc": value,
    }


def bica_scenario():
    value = scenario()
    value["concPGmL_BICA"] = [266.0, 100.0]
    return value


def main_doc():
    return {
        "scenarios": {
            "s1": scenario(),
            "bica_enabled": bica_scenario(),
        },
        "theta": [],
    }


def c_doc():
    return {
        "scenarios": {
            "s1": scenario(),
            "bica_enabled": scenario(),
        },
        "theta": [],
    }


def run(main_document, c_document):
    with tempfile.TemporaryDirectory() as tmp:
        main = Path(tmp) / "main.json"
        actual = Path(tmp) / "c.json"
        main.write_text(json.dumps(main_document), encoding="utf-8")
        actual.write_text(json.dumps(c_document), encoding="utf-8")
        return subprocess.run(
            [sys.executable, str(COMPARE), str(main), str(actual)],
            capture_output=True,
            text=True,
            check=False,
        )


failures = []


def expect(name, main_document, c_document, code):
    result = run(main_document, c_document)
    if result.returncode != code:
        failures.append(
            f"{name}: exited {result.returncode}, expected {code}\n"
            f"stdout: {result.stdout}\nstderr: {result.stderr}"
        )


expect("identical", main_doc(), c_doc(), 0)

changed = c_doc()
changed["scenarios"]["s2"] = scenario()
expect("scenario key mismatch", main_doc(), changed, 1)

null_main = main_doc()
null_main["scenarios"]["s1"] = None
expect("null mismatch", null_main, c_doc(), 1)

errored = c_doc()
errored["scenarios"]["s1"] = {"error": "internal failure"}
expect("c error", main_doc(), errored, 1)

stale_bica = main_doc()
stale_bica["scenarios"]["bica_enabled"] = scenario()
expect("stale BICA allowlist", stale_bica, c_doc(), 1)

missing_bica_main = main_doc()
missing_bica_c = c_doc()
del missing_bica_main["scenarios"]["bica_enabled"]
del missing_bica_c["scenarios"]["bica_enabled"]
expect("missing BICA scenario", missing_bica_main, missing_bica_c, 1)

only_bica_main = {"scenarios": {"bica_enabled": bica_scenario()}, "theta": []}
only_bica_c = {"scenarios": {"bica_enabled": scenario()}, "theta": []}
expect("only allowlisted scenarios", only_bica_main, only_bica_c, 1)

theta_main = main_doc()
theta_main["theta"] = [{"hold": 0.1, "theta": 0.5}]
theta_c = c_doc()
theta_c["theta"] = [{"hold": 0.2, "theta": 0.5}]
expect("theta hold mismatch", theta_main, theta_c, 1)

theta_presence_c = c_doc()
del theta_presence_c["theta"]
expect("theta presence mismatch", theta_main, theta_presence_c, 1)

theta_length_c = c_doc()
theta_length_c["theta"] = []
expect("theta length mismatch", theta_main, theta_length_c, 1)

over = c_doc()
over["scenarios"]["s1"]["concPGmL_E2"] = [2.0, 2.0]
expect("value over tolerance", main_doc(), over, 1)

missing_field = c_doc()
del missing_field["scenarios"]["s1"]["concPGmL_E2"]
expect("missing field", main_doc(), missing_field, 1)

expect("empty scenarios", {"scenarios": {}, "theta": []},
       {"scenarios": {}, "theta": []}, 1)

if failures:
    for failure in failures:
        print("FAIL:", failure)
    sys.exit(1)
print("compare_test: ok")
