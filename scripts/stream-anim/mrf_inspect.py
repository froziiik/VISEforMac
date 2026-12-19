#!/usr/bin/env python3
"""Validate a raw GTA VI 1.0.2.1 MoVE v19 network (.mrf).

The layout is the one that consumes every byte of the stock networkdefs
(leftover == 0): 32-byte header, count/array tables, then sizeA's node stream
and an optional sizeB tail. RSC8 wrappers are rejected. NetworkDefStore streams
the file raw.

When the node stream is a state machine this tool also builds an anim_graph.luau
scaffold: states, transitions, and signal names become params, clip states, and
trigger transitions.

    py -I scripts/stream-anim/mrf_inspect.py graph.mrf
    py -I scripts/stream-anim/mrf_inspect.py graph.mrf --json
    py -I scripts/stream-anim/mrf_inspect.py graph.mrf --scaffold
    py -I scripts/stream-anim/mrf_inspect.py graph.mrf --emit-luau graph.luau --dict custom@wave
"""

from __future__ import annotations

import argparse
import json
import re
import struct
import sys

import mrf_v19

MAGIC = b"MoVE"
VERSION = 19
RSC8 = b"RSC8"


class Invalid(Exception):
    pass


def _u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def parse_mrf(data: bytes) -> dict:
    if len(data) >= 4 and data[:4] == RSC8:
        raise Invalid("file is RSC8; MoVE networks are raw")
    if len(data) < 0x20:
        raise Invalid(f"header truncated ({len(data)} bytes, need 32)")
    if data[:4] != MAGIC:
        raise Invalid(f"magic is {data[:4]!r}, expected MoVE")
    version = _u32(data, 4)
    if version != VERSION:
        raise Invalid(f"version {version} is not {VERSION}")
    name_hash = _u32(data, 0x14)
    size_a = struct.unpack_from("<i", data, 0x18)[0]
    size_b = struct.unpack_from("<i", data, 0x1C)[0]
    o = 0x20

    def need(n, what):
        nonlocal o
        if o + n > len(data):
            raise Invalid(f"truncated {what} at 0x{o:X} (need {n}, file is {len(data)})")
        start = o
        o += n
        return start

    count_a = _u32(data, need(4, "countA"))
    if count_a > 1_000_000:
        raise Invalid(f"countA {count_a} is not plausible")
    arr_a = [_u32(data, need(4, "arrA")) for _ in range(count_a)]
    count_b = _u32(data, need(4, "countB"))
    if count_b > 1_000_000:
        raise Invalid(f"countB {count_b} is not plausible")
    arr_b = [_u32(data, need(4, "arrB")) for _ in range(count_b)]
    field34 = _u32(data, need(4, "field34"))
    count_c = _u32(data, need(4, "countC"))
    if count_c > 1_000_000:
        raise Invalid(f"countC {count_c} is not plausible")
    sigs = []
    for _ in range(count_c):
        sig_hash = _u32(data, need(4, "sig hash"))
        sig_type = data[need(1, "sig type")]
        sigs.append({"hash": sig_hash, "type": sig_type})
    flag41 = data[need(1, "flag41")]
    flag40 = data[need(1, "flag40")]
    word38 = _u32(data, need(4, "word38"))
    word3c = _u32(data, need(4, "word3c"))
    heap_arrays = (count_a + count_b) * 4
    node_bytes = size_a - 12 - heap_arrays
    if node_bytes < 0 or size_b < 0:
        raise Invalid(f"sizeA {size_a} / sizeB {size_b} do not cover the tables")
    if o + node_bytes + size_b > len(data):
        raise Invalid(
            f"truncated node stream at 0x{o:X}: need {node_bytes}+{size_b} bytes, {len(data) - o} remain"
        )
    end = o + node_bytes + size_b
    leftover = len(data) - end
    if leftover != 0:
        raise Invalid(f"leftover {leftover} bytes after the network")
    return {
        "valid": True,
        "errors": [],
        "version": version,
        "name_hash": name_hash,
        "sizeA": size_a,
        "sizeB": size_b,
        "countA": count_a,
        "arrA": arr_a,
        "countB": count_b,
        "arrB": arr_b,
        "field34": field34,
        "countC": count_c,
        "sigs": sigs,
        "flag41": flag41,
        "flag40": flag40,
        "word38": word38,
        "word3c": word3c,
        "node_bytes": node_bytes,
        "leftover": leftover,
    }


_PARAM_KIND = {
    "request": "trigger",
    "bool": "boolean",
    "float": "number",
    "int": "number",
    "hash": "number",
}
_IDENT = re.compile(r"[A-Za-z_][A-Za-z0-9_]*$")


def _state_key(state):
    name = state.get("name")
    if name:
        return name
    return state.get("name_hash") or "state"


def _walk_machines(nodes):
    for node in mrf_v19._walk(nodes or []):
        if node.get("kind") == "statemachine":
            yield node


def build_scaffold(ir, dict_name=None):
    """Turn a parsed MoVE v19 IR into an anim_graph.luau definition.

    Request signals become triggers. Bool signals become booleans. Float, int,
    and hash signals become numbers. Each state machine state becomes a clip
    state whose name is the container name. A transition block that names a
    state and then a signal becomes `from = <initial>, to = <state>, trigger =
    <signal>`.
    """
    if not isinstance(ir, dict):
        raise Invalid("scaffold input is not a MoVE network")
    dict_stem = dict_name or ir.get("name") or "custom_dict"
    signals = []
    params = {}
    signal_names = set()
    for item in ir.get("definitions") or []:
        name = item.get("name") or item.get("hash")
        kind = item.get("kind")
        signals.append({
            "name": name,
            "hash": item.get("hash"),
            "kind": kind,
            "type": item.get("type"),
        })
        param_kind = _PARAM_KIND.get(kind)
        if name and param_kind and name not in params:
            spec = {"type": param_kind}
            if param_kind == "boolean":
                spec["default"] = False
            elif param_kind == "number":
                spec["default"] = 0
            params[name] = spec
            signal_names.add(name)

    machines = []
    for node in _walk_machines(ir.get("nodes")):
        initial = _state_key(node.get("initial") or {})
        states = {}
        order = []
        for state in node.get("states") or []:
            key = _state_key(state)
            if key in states:
                continue
            states[key] = {
                "clip": {"dict": dict_stem, "name": key},
            }
            order.append(key)
        if initial not in states and order:
            initial = order[0]
        transitions = []
        seen = set()
        pending = None
        for hit in node.get("transition_hashes") or []:
            label = hit.get("name")
            if not label:
                continue
            if label in states and label != initial:
                pending = label
                continue
            if label in signal_names and pending:
                edge = (initial, pending, label)
                if edge not in seen:
                    seen.add(edge)
                    transitions.append({"from": initial, "to": pending, "trigger": label})
                pending = None
        machines.append({
            "name": node.get("name") or node.get("name_hash") or "StateMachine",
            "initial": initial,
            "states": states,
            "transitions": transitions,
        })

    if not machines:
        graph = {
            "name": ir.get("name") or "anim_graph",
            "default": None,
            "params": params,
            "states": {},
            "transitions": [],
            "signals": signals,
            "dict": dict_stem,
        }
        return graph

    primary = machines[0]
    graph = {
        "name": ir.get("name") or primary["name"],
        "default": primary["initial"],
        "params": params,
        "states": primary["states"],
        "transitions": primary["transitions"],
        "signals": signals,
        "dict": dict_stem,
        "machines": [
            {"name": m["name"], "initial": m["initial"], "states": list(m["states"])}
            for m in machines
        ],
    }
    if len(machines) > 1:
        graph["layers"] = []
        for index, machine in enumerate(machines):
            upper = index > 0 or "upper" in (machine["name"] or "").lower()
            graph["layers"].append({
                "name": machine["name"] if index else "base",
                "default": machine["initial"],
                "upper_body": upper and index > 0,
                "states": machine["states"],
                "transitions": machine["transitions"],
            })
    return graph


def _attach_scaffold(report, data, dict_name):
    try:
        ir = mrf_v19.parse_mrf(data)
    except (mrf_v19.MRFError, struct.error, ValueError):
        return
    try:
        report["scaffold"] = build_scaffold(ir, dict_name)
    except Invalid:
        return


def inspect_bytes(data: bytes, dict_name: str | None = None) -> dict:
    try:
        report = parse_mrf(data)
    except (Invalid, struct.error) as exc:
        return {"valid": False, "errors": [str(exc)], "leftover": None}
    _attach_scaffold(report, data, dict_name)
    return report


def _lua_string(text):
    return '"' + str(text).replace("\\", "\\\\").replace('"', '\\"') + '"'


def _lua_key(name):
    if _IDENT.match(str(name)):
        return str(name)
    return "[" + _lua_string(name) + "]"


def _lua_param(spec):
    kind = spec.get("type")
    if kind == "trigger":
        return "{ type = \"trigger\" }"
    if kind == "boolean":
        return "{ type = \"boolean\", default = false }"
    return "{ type = \"number\", default = 0 }"


def emit_luau(scaffold):
    """Render a scaffold dict as a loadable anim_graph.luau module."""
    if not isinstance(scaffold, dict):
        raise Invalid("scaffold must be an object")
    pad = "    "
    lines = [
        "-- Generated by scripts/stream-anim/mrf_inspect.py",
        "-- MoVE v19 state machine bridged into VISE anim_graph. Fill clip dicts before play.",
        "local AnimGraph = require(\"anim_graph\")",
        "",
        "local graph = AnimGraph.new({",
        f"{pad}name = {_lua_string(scaffold.get('name') or 'anim_graph')},",
    ]
    default = scaffold.get("default")
    if default:
        lines.append(f"{pad}default = {_lua_string(default)},")
    params = scaffold.get("params") or {}
    lines.append(f"{pad}params = {{")
    for name in params:
        lines.append(f"{pad}{pad}{_lua_key(name)} = {_lua_param(params[name])},")
    lines.append(f"{pad}}},")
    lines.append(f"{pad}states = {{")
    for name, state in (scaffold.get("states") or {}).items():
        clip = (state or {}).get("clip") or {}
        lines.append(
            f"{pad}{pad}{_lua_key(name)} = {{ clip = {{ dict = {_lua_string(clip.get('dict') or scaffold.get('dict') or 'custom_dict')}, "
            f"name = {_lua_string(clip.get('name') or name)} }} }},"
        )
    lines.append(f"{pad}}},")
    lines.append(f"{pad}transitions = {{")
    for edge in scaffold.get("transitions") or []:
        lines.append(
            f"{pad}{pad}{{ from = {_lua_string(edge.get('from') or '')}, to = {_lua_string(edge.get('to') or '')}, "
            f"trigger = {_lua_string(edge.get('trigger') or '')} }},"
        )
    lines.append(f"{pad}}},")
    lines.append("})")
    lines.append("")
    lines.append("return graph")
    lines.append("")
    return "\n".join(lines)


def format_text(report):
    if not report.get("valid"):
        return "invalid: " + "; ".join(report.get("errors") or ["unknown"])
    sigs = " ".join(f"0x{s['hash']:08X}:{s['type']}" for s in report["sigs"]) or "-"
    arr_a = " ".join(f"0x{v:08X}" for v in report["arrA"]) or "-"
    arr_b = " ".join(f"0x{v:08X}" for v in report["arrB"]) or "-"
    lines = [
        f"MoVE version {report['version']}  name 0x{report['name_hash']:08X}",
        f"sizeA {report['sizeA']}  sizeB {report['sizeB']}  node stream {report['node_bytes']} bytes  leftover {report['leftover']}",
        f"arrA ({report['countA']}) {arr_a}",
        f"arrB ({report['countB']}) {arr_b}",
        f"sigs ({report['countC']}) {sigs}",
    ]
    scaffold = report.get("scaffold")
    if scaffold:
        machines = scaffold.get("machines") or []
        state_names = " ".join(scaffold.get("states") or []) or "-"
        edges = " ".join(
            f"{edge.get('from')}->{edge.get('to')}:{edge.get('trigger')}"
            for edge in scaffold.get("transitions") or []
        ) or "-"
        signal_names = " ".join(
            f"{item.get('name')}({item.get('kind')})" for item in scaffold.get("signals") or []
        ) or "-"
        lines.append(f"machines {len(machines)}  default {scaffold.get('default') or '-'}")
        lines.append(f"states {state_names}")
        lines.append(f"transitions {edges}")
        lines.append(f"signals {signal_names}")
    return "\n".join(lines)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("path")
    ap.add_argument("--json", action="store_true", help="print the validator report as JSON")
    ap.add_argument("--scaffold", action="store_true", help="print the anim_graph.luau scaffold as JSON")
    ap.add_argument("--emit-luau", help="write an anim_graph.luau module for this network")
    ap.add_argument("--dict", help="clip dictionary stem used by scaffold states")
    args = ap.parse_args(argv)
    with open(args.path, "rb") as f:
        data = f.read()
    dict_name = args.dict
    if dict_name is None and args.emit_luau:
        from pathlib import Path
        dict_name = Path(args.path).stem
    report = inspect_bytes(data, dict_name)
    scaffold = report.get("scaffold")
    if args.scaffold or args.emit_luau:
        if not report.get("valid"):
            print(format_text(report), file=sys.stderr)
            return 1
        if not scaffold:
            print("invalid: MoVE header parsed but the state machine topology did not", file=sys.stderr)
            return 1
    if args.emit_luau:
        text = emit_luau(scaffold)
        from pathlib import Path
        out = Path(args.emit_luau)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(text, encoding="utf-8", newline="\n")
        print(args.emit_luau)
    if args.scaffold:
        print(json.dumps(scaffold, indent=2))
    elif args.json:
        print(json.dumps(report, indent=2))
    elif not args.emit_luau:
        print(format_text(report))
    return 0 if report.get("valid") else 1


if __name__ == "__main__":
    sys.exit(main())
