#!/usr/bin/env python3
"""Differential harness for incremental Rust migration of MO2.

Contract: for every migrated module, the original C++ path and the new Rust
path must produce byte-identical (or line-identical) output on the same input.

Commands:
  manifest  Generate the UTF-8 TSV origin manifest from a MO2 test instance.
  snapshot  Produce a comparable snapshot: mo2core-text, mo2core-binary, tree, file.
  compare   Compare two snapshots or two raw files (text line-wise / binary byte-wise).
  baseline  Freeze a snapshot as a golden baseline JSON.
  check     Check a snapshot against a frozen baseline JSON.

Only Python standard library is used. No V3 instance is ever written to.
"""

import argparse
import ctypes
import hashlib
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest().upper()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest().upper()


def read_json(path: Path):
    return json.loads(path.read_text(encoding="utf-8"))


def write_json(path: Path, obj) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(obj, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def utc_now() -> str:
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())


def parse_game_data_from_ini(bin_dir: Path) -> Path:
    ini = bin_dir / "ModOrganizer.ini"
    text = ini.read_text(encoding="utf-8", errors="replace")
    m = re.search(r"^gamePath\s*=\s*(.+)$", text, re.MULTILINE)
    if not m:
        raise RuntimeError(f"gamePath not found in {ini}")
    val = m.group(1).strip()
    if val.startswith("@ByteArray(") and val.endswith(")"):
        val = val[len("@ByteArray("):-1]
    val = val.replace("\\\\", "\\").rstrip("\\")
    return Path(val) / "Data"


def generate_manifest(bin_dir: Path, profile: str, game_data: Path, out: Path) -> dict:
    """Mirror DirectoryRefresher::refreshLooseFilesWithRust origin ordering.

    data = priority 0; MO2 internal priority is the reverse of modlist.txt order
    (first enabled row = highest internal priority), and the C++ side passes
    e.priority + 1, so enabled mods get N+1 .. 1 in modlist.txt order.
    Junction / symlink mod paths are resolved to their real paths, matching
    resolveRealPath() in directoryrefresher.cpp.
    """
    modlist = bin_dir / "profiles" / profile / "modlist.txt"
    if not modlist.is_file():
        raise RuntimeError(f"missing modlist: {modlist}")

    enabled = []
    missing = []
    for raw in modlist.read_text(encoding="utf-8", errors="replace").splitlines():
        if not raw.startswith("+"):
            continue
        name = raw[1:].strip()
        mod_dir = bin_dir / "mods" / name
        if not mod_dir.is_dir():
            missing.append(name)
            continue
        enabled.append((name, Path(os.path.realpath(str(mod_dir)))))

    lines = [f"0\tdata\t{game_data}\n"]
    n = len(enabled)
    for i, (name, real) in enumerate(enabled):
        lines.append(f"{n + 1 - i}\t{name}\t{real}\n")

    out.parent.mkdir(parents=True, exist_ok=True)
    data = "".join(lines).encode("utf-8")
    out.write_bytes(data)
    return {
        "kind": "manifest",
        "origins": n + 1,
        "bytes": len(data),
        "sha256": sha256_bytes(data),
        "path": str(out),
        "game_data": str(game_data),
        "missing_enabled_mods": missing,
    }


def text_body_sha256(raw: bytes) -> tuple:
    """Strip timing lines (T\\t...) before hashing; keep exact line ordering."""
    kept = [ln for ln in raw.splitlines(keepends=True) if not ln.startswith(b"T\t")]
    body = b"".join(kept)
    return sha256_bytes(body), len(body), len(kept)


def snapshot_mo2core_text(manifest: Path, cli: Path, out: Path, threads: int, repeat: int) -> dict:
    if not cli.is_file():
        raise RuntimeError(f"missing CLI: {cli}")
    out.parent.mkdir(parents=True, exist_ok=True)
    t0 = time.perf_counter()
    cmd = [str(cli), "scan", "--manifest", str(manifest), "--out", str(out),
           "--threads", str(threads), "--repeat", str(repeat), "--quiet"]
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    elapsed_ms = (time.perf_counter() - t0) * 1000.0
    if proc.returncode != 0:
        raise RuntimeError(f"CLI failed ({proc.returncode}): {proc.stdout} {proc.stderr}")
    raw = out.read_bytes()
    digest, body_len, body_lines = text_body_sha256(raw)
    return {
        "kind": "mo2core-text",
        "label": "",
        "sha256": digest,
        "bytes": body_len,
        "lines": body_lines,
        "raw_bytes": len(raw),
        "elapsed_ms": round(elapsed_ms, 3),
        "tool": {"path": str(cli), "sha256": sha256_file(cli)},
        "input": {"manifest": str(manifest), "sha256": sha256_file(manifest)},
        "timestamp": utc_now(),
    }


def snapshot_mo2core_binary(manifest: Path, dll: Path, out: Path, threads: int) -> dict:
    if not dll.is_file():
        raise RuntimeError(f"missing DLL: {dll}")
    lib = ctypes.CDLL(str(dll))
    lib.mo2core_scan_manifest_binary.argtypes = [ctypes.c_char_p, ctypes.c_uint32, ctypes.POINTER(ctypes.c_size_t)]
    lib.mo2core_scan_manifest_binary.restype = ctypes.c_void_p
    lib.mo2core_free_buffer.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
    lib.mo2core_free_buffer.restype = None
    payload = manifest.read_bytes() + b"\0"
    size = ctypes.c_size_t(0)
    t0 = time.perf_counter()
    ptr = lib.mo2core_scan_manifest_binary(payload, threads, ctypes.byref(size))
    elapsed_ms = (time.perf_counter() - t0) * 1000.0
    if not ptr or size.value < 20:
        raise RuntimeError(f"mo2core_scan_manifest_binary failed (ptr={ptr}, len={size.value})")
    try:
        data = ctypes.string_at(ptr, size.value)
    finally:
        lib.mo2core_free_buffer(ptr, size.value)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(data)
    return {
        "kind": "mo2core-binary",
        "label": "",
        "sha256": sha256_bytes(data),
        "bytes": len(data),
        "elapsed_ms": round(elapsed_ms, 3),
        "tool": {"path": str(dll), "sha256": sha256_file(dll)},
        "input": {"manifest": str(manifest), "sha256": sha256_file(manifest)},
        "timestamp": utc_now(),
    }


def snapshot_tree(root: Path, with_content: bool = False) -> dict:
    """Deterministic directory tree snapshot: relative path, type, size [, sha256]."""
    if not root.is_dir():
        raise RuntimeError(f"missing directory: {root}")
    entries = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()
        filenames.sort()
        rel_dir = Path(dirpath).relative_to(root).as_posix()
        if rel_dir != ".":
            entries.append((rel_dir, "D", 0, ""))
        for name in filenames:
            p = Path(dirpath) / name
            rel = p.relative_to(root).as_posix()
            try:
                size = p.stat().st_size
            except OSError:
                size = -1
            digest = sha256_file(p) if with_content else ""
            entries.append((rel, "F", size, digest))
    entries.sort(key=lambda e: e[0])
    blob = ("\n".join(f"{e[0]}\t{e[1]}\t{e[2]}\t{e[3]}" for e in entries) + "\n").encode("utf-8")
    return {
        "kind": "tree",
        "label": "",
        "sha256": sha256_bytes(blob),
        "entries": len(entries),
        "bytes": len(blob),
        "with_content": with_content,
        "root": str(root),
        "timestamp": utc_now(),
    }


def snapshot_file(path: Path) -> dict:
    if not path.is_file():
        raise RuntimeError(f"missing file: {path}")
    raw = path.read_bytes()
    is_text = b"\x00" not in raw[:4096]
    if is_text:
        digest, body_len, body_lines = text_body_sha256(raw)
        return {"kind": "file-text", "label": "", "sha256": digest, "bytes": body_len,
                "lines": body_lines, "raw_bytes": len(raw), "path": str(path), "timestamp": utc_now()}
    return {"kind": "file-binary", "label": "", "sha256": sha256_bytes(raw),
            "bytes": len(raw), "path": str(path), "timestamp": utc_now()}


def compare_raw(a: Path, b: Path) -> dict:
    raw_a, raw_b = a.read_bytes(), b.read_bytes()
    is_text = b"\x00" not in (raw_a[:4096] + raw_b[:4096])
    result = {"mode": "text" if is_text else "binary", "a": str(a), "b": str(b),
              "sha256_a": sha256_bytes(raw_a), "sha256_b": sha256_bytes(raw_b),
              "bytes_a": len(raw_a), "bytes_b": len(raw_b)}
    if is_text:
        la, lb = raw_a.splitlines(keepends=True), raw_b.splitlines(keepends=True)
        first = next((i for i in range(min(len(la), len(lb))) if la[i] != lb[i]), None)
        diff_lines = sum(1 for i in range(max(len(la), len(lb)))
                         if (la[i] if i < len(la) else None) != (lb[i] if i < len(lb) else None))
        result.update({"lines_a": len(la), "lines_b": len(lb),
                       "first_diff_line": first, "diff_lines": diff_lines})
        result["pass"] = diff_lines == 0
    else:
        n = min(len(raw_a), len(raw_b))
        first = next((i for i in range(n) if raw_a[i] != raw_b[i]), None)
        diff_bytes = sum(1 for i in range(n) if raw_a[i] != raw_b[i]) + abs(len(raw_a) - len(raw_b))
        result.update({"first_diff_offset": first, "diff_bytes": diff_bytes})
        result["pass"] = diff_bytes == 0 and len(raw_a) == len(raw_b)
    return result


def compare_snapshots(a: dict, b: dict) -> dict:
    keys = ("kind", "sha256", "bytes")
    if a.get("kind") == "tree" or b.get("kind") == "tree":
        keys += ("entries", "with_content")
    elif "lines" in a or "lines" in b:
        keys += ("lines",)
    diffs = {k: {"a": a.get(k), "b": b.get(k)} for k in keys if a.get(k) != b.get(k)}
    return {"mode": "snapshot", "diffs": diffs, "pass": not diffs,
            "sha256_a": a.get("sha256"), "sha256_b": b.get("sha256"),
            "bytes_a": a.get("bytes"), "bytes_b": b.get("bytes")}


def main():
    ap = argparse.ArgumentParser(description="MO2 differential harness")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("manifest")
    p.add_argument("--bin", required=True)
    p.add_argument("--profile", default="V3test")
    p.add_argument("--game-data", default=None)
    p.add_argument("--out", required=True)

    p = sub.add_parser("snapshot")
    p.add_argument("--kind", required=True, choices=["mo2core-text", "mo2core-binary", "tree", "file"])
    p.add_argument("--manifest", default=None)
    p.add_argument("--cli", default=None)
    p.add_argument("--dll", default=None)
    p.add_argument("--root", default=None)
    p.add_argument("--file", default=None)
    p.add_argument("--out", default=None)
    p.add_argument("--out-snapshot", required=True)
    p.add_argument("--threads", type=int, default=16)
    p.add_argument("--repeat", type=int, default=1)
    p.add_argument("--with-content", action="store_true")
    p.add_argument("--label", default="")

    p = sub.add_parser("compare")
    p.add_argument("--a", required=True)
    p.add_argument("--b", required=True)

    p = sub.add_parser("baseline")
    p.add_argument("--snapshot", required=True)
    p.add_argument("--out", required=True)

    p = sub.add_parser("check")
    p.add_argument("--baseline", required=True)
    p.add_argument("--snapshot", required=True)
    p.add_argument("--report", default=None)

    args = ap.parse_args()

    if args.cmd == "manifest":
        bin_dir = Path(args.bin)
        gd = Path(args.game_data) if args.game_data else parse_game_data_from_ini(bin_dir)
        res = generate_manifest(bin_dir, args.profile, gd, Path(args.out))
        print(json.dumps(res, ensure_ascii=False, indent=2))

    elif args.cmd == "snapshot":
        snap_path = Path(args.out_snapshot)
        if args.kind == "mo2core-text":
            obj = snapshot_mo2core_text(Path(args.manifest), Path(args.cli), Path(args.out),
                                        args.threads, args.repeat)
        elif args.kind == "mo2core-binary":
            obj = snapshot_mo2core_binary(Path(args.manifest), Path(args.dll), Path(args.out), args.threads)
        elif args.kind == "tree":
            obj = snapshot_tree(Path(args.root), args.with_content)
        else:
            obj = snapshot_file(Path(args.file))
        obj["label"] = args.label
        write_json(snap_path, obj)
        print(json.dumps({k: v for k, v in obj.items() if k != "tool"}, ensure_ascii=False, indent=2))

    elif args.cmd == "compare":
        pa, pb = Path(args.a), Path(args.b)
        if pa.suffix.lower() == ".json" and pb.suffix.lower() == ".json":
            res = compare_snapshots(read_json(pa), read_json(pb))
        else:
            res = compare_raw(pa, pb)
        print(json.dumps(res, ensure_ascii=False, indent=2))
        sys.exit(0 if res["pass"] else 1)

    elif args.cmd == "baseline":
        obj = read_json(Path(args.snapshot))
        write_json(Path(args.out), obj)
        print(f"BASELINE_OK {args.out} kind={obj.get('kind')} sha256={obj.get('sha256')}")

    elif args.cmd == "check":
        base, cur = read_json(Path(args.baseline)), read_json(Path(args.snapshot))
        res = compare_snapshots(base, cur)
        res["baseline"] = str(args.baseline)
        res["snapshot"] = str(args.snapshot)
        if args.report:
            write_json(Path(args.report), res)
        print(json.dumps(res, ensure_ascii=False, indent=2))
        sys.exit(0 if res["pass"] else 1)


if __name__ == "__main__":
    main()
