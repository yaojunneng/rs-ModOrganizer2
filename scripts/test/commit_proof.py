#!/usr/bin/env python3
"""Validate a Commit-Readiness Proof against AGENTS.md.

A change is READY only when every gate required by its risk level has
exit_code == 0 with non-empty evidence, and (for L3/L4) every static audit
item has pass == true with non-empty evidence. The tool decides the verdict;
the proof file itself must not claim READY.

Usage: python scripts/test/commit_proof.py --proof docs/proofs/<id>.json
"""
import argparse
import json
import os
import sys

REQUIRED_TOP = ["change_id", "date", "risk_level", "scope", "files", "contract", "gates", "audit", "known_risks"]
LEVEL_ORDER = {"L0": 0, "L1": 1, "L2": 2, "L3": 3, "L4": 4}

GATES_BY_LEVEL = {
    "L0": ["syntax_check", "script_run"],
    "L1": ["cargo_test", "diff_baseline"],
    "L2": ["cargo_test", "diff_baseline", "compare", "release_gate"],
    "L3": ["cargo_test", "diff_baseline", "compare", "release_gate", "dirprobe_3x", "vfs_cli"],
    "L4": ["cargo_test", "diff_baseline", "compare", "release_gate", "dirprobe_3x", "vfs_cli", "skse_ab_5x"],
}

AUDIT_ITEMS = [
    "member_access_coverage",
    "encapsulation_bypass",
    "cross_process_safety",
    "lifetime",
    "recursion_edge_cases",
    "probe_blind_spots",
]


def validate(obj):
    errors = []
    for k in REQUIRED_TOP:
        if k not in obj:
            errors.append(f"missing top-level field: {k}")
    if errors:
        return errors

    level = obj["risk_level"]
    if level not in LEVEL_ORDER:
        return [f"invalid risk_level: {level}"]

    if obj.get("verdict", "PENDING") != "PENDING":
        errors.append("proof file must not self-declare verdict (use PENDING)")

    if not isinstance(obj["files"], list) or not obj["files"]:
        errors.append("files must be a non-empty list")
    if not isinstance(obj["known_risks"], list):
        errors.append("known_risks must be a list")
    for k in ("semantics", "rollback"):
        if not obj["contract"].get(k):
            errors.append(f"contract.{k} is required")
    if level in ("L2", "L3", "L4") and not obj["contract"].get("abi"):
        errors.append("contract.abi is required for L2+")

    gates = obj["gates"]
    for name in GATES_BY_LEVEL[level]:
        g = gates.get(name)
        if not isinstance(g, dict):
            errors.append(f"missing required gate: {name}")
            continue
        if g.get("exit_code") != 0:
            errors.append(f"gate {name}: exit_code != 0 ({g.get('exit_code')})")
        if not g.get("evidence"):
            errors.append(f"gate {name}: empty evidence")
        report = g.get("report")
        if report and not os.path.isfile(report):
            errors.append(f"gate {name}: report file not found: {report}")

    if LEVEL_ORDER[level] >= 3:
        audit = obj["audit"]
        for item in AUDIT_ITEMS:
            a = audit.get(item)
            if not isinstance(a, dict) or a.get("pass") is not True:
                errors.append(f"audit.{item}: must be pass=true")
            elif not a.get("evidence"):
                errors.append(f"audit.{item}: empty evidence")

    return errors


def main():
    ap = argparse.ArgumentParser(description="Validate a Commit-Readiness Proof")
    ap.add_argument("--proof", required=True)
    args = ap.parse_args()
    if not os.path.isfile(args.proof):
        print(f"PROOF_BLOCKED missing file: {args.proof}")
        sys.exit(1)
    try:
        obj = json.load(open(args.proof, encoding="utf-8"))
    except Exception as e:
        print(f"PROOF_BLOCKED invalid JSON: {e}")
        sys.exit(1)
    errors = validate(obj)
    if errors:
        print("PROOF_BLOCKED")
        for e in errors:
            print("  - " + e)
        sys.exit(1)
    print(f"PROOF_READY id={obj['change_id']} risk={obj['risk_level']} gates={len(GATES_BY_LEVEL[obj['risk_level']])}")
    sys.exit(0)


if __name__ == "__main__":
    main()
