#!/usr/bin/env python3
"""Validate a GTA VI 1.0.2.1 clip dictionary (.zcd or a raw .#cd system image).

    py -I scripts/stream-anim/zcd_inspect.py addon/vise_anim_smoke.zcd
    py -I scripts/stream-anim/zcd_inspect.py --raw extracted.#cd --json

Exit status is 0 when the image passes and non-zero when it does not.
"""

from __future__ import annotations

import argparse
import json
import struct
import sys

VBASE = 0x50000000
RSC8_MAGIC = 0x38435352
CLIP_VERSION = 0x41


class Invalid(Exception):
    pass


def _u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def _u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def _u64(b, o):
    return struct.unpack_from("<Q", b, o)[0]


def _f32(b, o):
    return struct.unpack_from("<f", b, o)[0]


def _need(b, o, n, what):
    if o < 0 or n < 0 or o + n > len(b):
        raise Invalid(f"{what} at 0x{o:X} needs {n} bytes, image is 0x{len(b):X}")


def _ptr(b, o, size, what, need_bytes=0):
    _need(b, o, 8, what)
    val = _u64(b, o)
    if val == 0:
        return None
    if val < VBASE or val >= VBASE + size:
        raise Invalid(f"{what} pointer 0x{val:X} is outside the system image")
    off = val - VBASE
    if need_bytes:
        _need(b, off, need_bytes, what)
    return off


def _cstr(b, o, limit=256):
    if o is None:
        return ""
    end = b.find(b"\x00", o, min(len(b), o + limit))
    if end < 0:
        raise Invalid(f"string at 0x{o:X} is not terminated")
    return b[o:end].decode("utf-8", "replace")


def split_rsc8(data, raw):
    if raw:
        if len(data) < 0xB0:
            raise Invalid("raw system image is shorter than a clip dictionary")
        return data, {"raw": True, "sys_size": len(data), "gfx_size": 0}
    if len(data) < 16:
        raise Invalid("file is shorter than an RSC8 header")
    magic, version, sys_flags, gfx_flags = struct.unpack_from("<4I", data, 0)
    if magic != RSC8_MAGIC:
        raise Invalid(f"RSC8 magic is 0x{magic:08X}")
    if (version & 0xFF) != CLIP_VERSION:
        raise Invalid(f"dword at +0x04 is 0x{version:08X}; low byte must be 0x41")
    nibble = ((sys_flags & 0xF) << 4) | (gfx_flags & 0xF)
    if nibble != CLIP_VERSION:
        raise Invalid(f"resource version nibble is 0x{nibble:02X}; ClipStore expects 0x41")
    if sys_flags & 0x7FFF0000:
        raise Invalid("system flags use the multi-page path; this inspector accepts the simple page only")
    sys_size = sys_flags & 0xFFF0
    if gfx_flags < 0x10000:
        gfx_size = gfx_flags & 0xFFF0
    else:
        raise Invalid("graphics flags are outside the simple page")
    if sys_size == 0 or sys_size > 0xFFF0:
        raise Invalid(f"system size 0x{sys_size:X} is outside 1..0xFFF0")
    need = 16 + sys_size + gfx_size
    if len(data) < need:
        raise Invalid(f"file is {len(data)} bytes; header asks for {need}")
    return data[16:16 + sys_size], {
        "raw": False,
        "magic": magic,
        "version": version,
        "sys_flags": sys_flags,
        "gfx_flags": gfx_flags,
        "version_nibble": nibble,
        "sys_size": sys_size,
        "gfx_size": gfx_size,
    }


def _walk_buckets(b, size, base_off, count, what):
    buckets = _ptr(b, base_off + 0x48, size, f"{what} buckets", 8 * count if count else 0)
    found = []
    if count == 0:
        return found
    if buckets is None:
        raise Invalid(f"{what} has {count} buckets and a null bucket pointer")
    for slot in range(count):
        node = _ptr(b, buckets + slot * 8, size, f"{what} bucket {slot}", 0)
        seen = set()
        while node is not None:
            if node in seen:
                raise Invalid(f"cyclic {what} bucket list at 0x{node:X}")
            seen.add(node)
            _need(b, node, 0x18, f"{what} node")
            key = _u32(b, node)
            pad = _u32(b, node + 4)
            expected_slot = (((pad << 32) | key) % count) if count else 0
            if slot != expected_slot:
                raise Invalid(
                    f"{what} node key=0x{key:08X} pad=0x{pad:08X} is in bucket {slot}, "
                    f"expected bucket {expected_slot} (((pad<<32)|key) % {count})"
                )
            obj = _ptr(b, node + 8, size, f"{what} node object", 0)
            if obj is None:
                raise Invalid(f"{what} node at 0x{node:X} has a null object")
            found.append({"slot": slot, "offset": node, "key": key, "pad": pad, "object": obj})
            node = _ptr(b, node + 0x10, size, f"{what} node next", 0)
    return found


def _decode_block(b, size, off, track_count):
    _need(b, off, 0x20, "block header")
    data_len = _u32(b, off + 4)
    frame_off = _u32(b, off + 0x0C)
    stored_len = _u32(b, off + 0x10)
    version = _u16(b, off + 0x14)
    frames = _u16(b, off + 0x16)
    frame_len = _u16(b, off + 0x18)
    bit_width = _u16(b, off + 0x1C)
    kind_count = b[off + 0x1E]
    if version != 2:
        raise Invalid(f"block at 0x{off:X} version {version} is not 2")
    if kind_count != 11:
        raise Invalid(f"block at 0x{off:X} kind count {kind_count} is not 11")
    _need(b, off + 0x20, data_len, "block data")
    data = b[off + 0x20:off + 0x20 + data_len]
    if frame_off > data_len:
        raise Invalid(f"block at 0x{off:X} frame_off past data")
    frame_bytes = frames * frame_len
    tail = frame_off + frame_bytes
    if tail + 22 > data_len:
        raise Invalid(f"block at 0x{off:X} frame region does not fit")
    counts = list(struct.unpack_from("<11H", data, tail))
    pos = tail + 22
    items = []
    pads = []
    sentinel = (track_count & 0x3FFF) << 2
    for kind, count in enumerate(counts):
        padded = count + ((4 - count % 4) % 4)
        if pos + padded * 2 > data_len:
            raise Invalid(f"block at 0x{off:X} kind {kind} items overflow")
        vals = list(struct.unpack_from("<" + "H" * padded, data, pos)) if padded else []
        pad_vals = vals[count:]
        for value in pad_vals:
            if value != sentinel:
                raise Invalid(
                    f"block at 0x{off:X} kind {kind} pad 0x{value:04X} is not "
                    f"track_count<<2 (0x{sentinel:04X})"
                )
        items.append(vals[:count])
        pads.append(pad_vals)
        pos += padded * 2
    if pos > data_len:
        raise Invalid(f"block at 0x{off:X} channel tables end at {pos}, data_len is {data_len}")
    channels = _decode_channels(data, frame_off, frames, frame_len, counts, items, bit_width)
    return {
        "offset": off,
        "data_len": data_len,
        "stored_len": stored_len,
        "frames": frames,
        "frame_len": frame_len,
        "frame_off": frame_off,
        "bit_width": bit_width,
        "counts": counts,
        "items": items,
        "pads": pads,
        "channels": channels,
    }


def _bits_at(data, frame_off, frame_len, frame, bit, width):
    base = frame_off + frame * frame_len
    val = 0
    for i in range(width):
        idx = bit + i
        pos = base + (idx >> 3)
        if pos >= len(data) or idx >> 3 >= frame_len:
            raise Invalid("frame bitstream is shorter than the channel width")
        if data[pos] & (1 << (idx & 7)):
            val |= 1 << i
    return val


def _decode_channels(data, frame_off, frames, frame_len, counts, items, bit_width):
    """Decode kinds 0, 2, and 4 when the parameter blob is packed in kind order."""
    known = {0, 1, 2, 4, 7, 8}
    if any(counts[k] for k in range(11) if k not in known):
        return []
    cursor = 0
    params_end = frame_off
    decoded = []
    bit_cursor = 0
    expected_bits = 0
    for kind, count in enumerate(counts):
        for n in range(count):
            if cursor + _param_size(kind) > params_end and kind != 7 and kind != 8:
                # size checked below once bits are known for kind 4
                pass
            if kind == 0:
                if cursor + 12 > params_end:
                    raise Invalid("kind 0 parameters overflow frame_off")
                xyz = struct.unpack_from("<3f", data, cursor)
                cursor += 12
                decoded.append({"kind": 0, "item": items[kind][n], "xyz": xyz})
            elif kind == 1:
                if cursor + 12 > params_end:
                    raise Invalid("kind 1 parameters overflow frame_off")
                cursor += 12
                decoded.append({"kind": 1, "item": items[kind][n]})
            elif kind == 2:
                if cursor + 4 > params_end:
                    raise Invalid("kind 2 parameters overflow frame_off")
                value = struct.unpack_from("<f", data, cursor)[0]
                cursor += 4
                decoded.append({"kind": 2, "item": items[kind][n], "value": value})
            elif kind == 4:
                if cursor + 12 > params_end:
                    raise Invalid("kind 4 parameters overflow frame_off")
                nbits, quantum, offset = struct.unpack_from("<Iff", data, cursor)
                cursor += 12
                values = []
                for fr in range(frames):
                    raw = _bits_at(data, frame_off, frame_len, fr, bit_cursor, nbits) if nbits else 0
                    values.append(raw * quantum + offset)
                bit_cursor += nbits
                expected_bits += nbits
                decoded.append({
                    "kind": 4,
                    "item": items[kind][n],
                    "bits": nbits,
                    "quantum": quantum,
                    "offset": offset,
                    "values": values,
                })
            else:
                decoded.append({"kind": kind, "item": items[kind][n]})
    if cursor != params_end:
        raise Invalid(f"parameters end at {cursor}, frame_off is {params_end}")
    if expected_bits != bit_width:
        raise Invalid(f"kind-4 bit width {expected_bits} does not match block +0x1C ({bit_width})")
    expect_len = ((expected_bits + 31) // 32) * 4 if expected_bits else 0
    if frame_len != expect_len:
        raise Invalid(f"frame_len {frame_len} does not match packed width {expect_len}")
    if frames and frame_len and frame_off + frames * frame_len > len(data):
        raise Invalid("frame bitstream is outside the block")
    return decoded


def _param_size(kind):
    return {0: 12, 1: 12, 2: 4, 4: 12, 7: 0, 8: 0}.get(kind, 0)


def _anim(b, size, off):
    _need(b, off, 0x70, "crAnimation")
    frames = _u16(b, off + 0x24)
    duration = _f32(b, off + 0x28)
    name = _cstr(b, _ptr(b, off + 0x30, size, "anim name"))
    block_count = _u16(b, off + 0x58)
    track_count = _u16(b, off + 0x68)
    blocks = []
    if block_count:
        arr = _ptr(b, off + 0x50, size, "anim blocks", 8 * block_count)
        if arr is None:
            raise Invalid("animation has blocks and a null block array")
        for i in range(block_count):
            bp = _ptr(b, arr + i * 8, size, f"block pointer {i}", 0x20)
            if bp is None:
                raise Invalid(f"block pointer {i} is null")
            blocks.append(_decode_block(b, size, bp, track_count))
    tracks = []
    if track_count:
        tp = _ptr(b, off + 0x60, size, "tracks", 12 * track_count)
        if tp is None:
            raise Invalid("animation has tracks and a null track pointer")
        for i in range(track_count):
            tracks.append({
                "bone": _u32(b, tp + i * 12),
                "kind": _u32(b, tp + i * 12 + 4),
                "format": _u32(b, tp + i * 12 + 8),
            })
    total = sum(bl["frames"] for bl in blocks)
    if blocks and total != frames + block_count - 1:
        raise Invalid(
            f"animation at 0x{off:X} block frames {total} != {frames} + {block_count} - 1"
        )
    return {
        "offset": off,
        "name": name,
        "frames": frames,
        "duration": duration,
        "flags": _u16(b, off + 0x20),
        "blocks": blocks,
        "tracks": tracks,
    }


def _clip(b, size, off):
    _need(b, off, 0x90, "crClip")
    kind = _u32(b, off + 0x20)
    if kind != 2:
        raise Invalid(f"clip at 0x{off:X} kind {kind} is not 2")
    tags = _ptr(b, off + 0x40, size, "clip crTags", 0x28)
    if tags is None:
        raise Invalid(f"clip at 0x{off:X} +0x40 crTags pointer is null (playback at 0x021365CF crashes)")
    props = _ptr(b, off + 0x48, size, "clip crProperties", 0x28)
    if props is None:
        raise Invalid(f"clip at 0x{off:X} +0x48 crProperties pointer is null")
    name = _cstr(b, _ptr(b, off + 0x28, size, "clip name"))
    parts_n = _u16(b, off + 0x70)
    parts_p = _ptr(b, off + 0x68, size, "clip parts", 0x18 * parts_n if parts_n else 0)
    anims = []
    if parts_n:
        if parts_p is None:
            raise Invalid("clip has parts and a null part pointer")
        for pi in range(parts_n):
            part = parts_p + pi * 0x18
            _need(b, part, 0x18, "part")
            layers_n = _u16(b, part + 0x08)
            layers_p = _ptr(b, part, size, "layers", 0x38 * layers_n if layers_n else 0)
            if layers_n and layers_p is None:
                raise Invalid("part has layers and a null layer pointer")
            for li in range(layers_n):
                layer = layers_p + li * 0x38
                _need(b, layer, 0x38, "layer")
                anim = _ptr(b, layer, size, "layer anim", 0x70)
                if anim is None:
                    raise Invalid("layer animation is null")
                anims.append(_anim(b, size, anim))
    return {
        "offset": off,
        "name": name,
        "hash": _u32(b, off + 0x58),
        "dict_hash": _u32(b, off + 0x5C),
        "duration": _f32(b, off + 0x78),
        "anims": anims,
    }


def inspect_bytes(data: bytes, raw: bool = False) -> dict:
    errors = []
    try:
        image, header = split_rsc8(data, raw)
        size = len(image)
        _need(image, 0, 0xB0, "dictionary")
        page_map = _ptr(image, 0x08, size, "pgBasePageMap", 0x18)
        if page_map is None:
            raise Invalid("dictionary +0x08 pgBasePageMap pointer is null (ClipStore unload would crash)")
        bucket_count = _u32(image, 0x50)
        if bucket_count > 4096:
            raise Invalid(f"bucket count {bucket_count} is not plausible")
        name = _cstr(image, _ptr(image, 0x38, size, "dict name"))
        clips_meta = _walk_buckets(image, size, 0, bucket_count, "clip")
        entry_count = _u16(image, 0x78)
        entries = _ptr(image, 0x70, size, "anim-dict entries", 0x10 * entry_count if entry_count else 0)
        anim_dicts = []
        if entry_count:
            if entries is None:
                raise Invalid("dictionary lists anim-dict entries and a null array")
            for i in range(entry_count):
                ent = entries + i * 0x10
                _need(image, ent, 0x10, "anim-dict entry")
                if image[ent + 0x0C] != 1:
                    continue
                ad = _ptr(image, ent, size, "embedded anim dict", 0x70)
                if ad is None:
                    raise Invalid("embedded anim dict pointer is null")
                acount = _u32(image, ad + 0x50)
                if acount > 4096:
                    raise Invalid("anim-dict bucket count is not plausible")
                anim_dicts.append({
                    "offset": ad,
                    "name": _cstr(image, _ptr(image, ad + 0x38, size, "anim-dict name")),
                    "nodes": _walk_buckets(image, size, ad, acount, "anim"),
                })
        second = _u32(image, 0x88)
        if second:
            # next pointer is at node+8; count is the number of head walks the place loop performs
            sp = _ptr(image, 0x80, size, "second map", 8)
            if sp is None:
                raise Invalid("second map count is set and the pointer is null")
            seen = set()
            node = sp
            steps = 0
            while node is not None and steps <= second:
                if node in seen:
                    raise Invalid(f"cyclic second map at 0x{node:X}")
                seen.add(node)
                _need(image, node, 0x10, "second map node")
                node = _ptr(image, node + 8, size, "second map next")
                steps += 1
        clips = []
        seen_objs = set()
        for meta in clips_meta:
            if meta["object"] in seen_objs:
                continue
            seen_objs.add(meta["object"])
            clips.append(_clip(image, size, meta["object"]))
        report = {
            "valid": True,
            "errors": [],
            "header": header,
            "dict_name": name,
            "dict_hash": _u32(image, 0x68),
            "bucket_count": bucket_count,
            "clip_nodes": len(clips_meta),
            "anim_dicts": [{"name": a["name"], "nodes": len(a["nodes"])} for a in anim_dicts],
            "clips": clips,
        }
        return report
    except (Invalid, struct.error) as exc:
        errors.append(str(exc))
    return {"valid": False, "errors": errors}


def _public_clip(clip):
    anims = []
    for anim in clip["anims"]:
        anims.append({
            "name": anim["name"],
            "frames": anim["frames"],
            "duration": anim["duration"],
            "flags": anim["flags"],
            "tracks": anim["tracks"],
            "blocks": [{
                "frames": bl["frames"],
                "frame_len": bl["frame_len"],
                "data_len": bl["data_len"],
                "counts": bl["counts"],
                "channels": bl["channels"],
            } for bl in anim["blocks"]],
        })
    return {
        "name": clip["name"],
        "hash": clip["hash"],
        "dict_hash": clip["dict_hash"],
        "duration": clip["duration"],
        "anims": anims,
    }


def report_for_json(report):
    if not report.get("valid"):
        return {"valid": False, "errors": report.get("errors", [])}
    header = dict(report["header"])
    return {
        "valid": True,
        "errors": [],
        "header": header,
        "dict_name": report["dict_name"],
        "dict_hash": report["dict_hash"],
        "bucket_count": report["bucket_count"],
        "clip_nodes": report["clip_nodes"],
        "anim_dicts": report["anim_dicts"],
        "clips": [_public_clip(c) for c in report["clips"]],
    }


def format_text(report):
    if not report.get("valid"):
        return "invalid: " + "; ".join(report.get("errors") or ["unknown"])
    h = report["header"]
    lines = []
    if h.get("raw"):
        lines.append(f"raw system image  {h['sys_size']} bytes  {report['dict_name']!r}")
    else:
        lines.append(
            f"RSC8 version 0x{h['version']:08X}  nibble 0x{h['version_nibble']:02X}  "
            f"sys 0x{h['sys_size']:X}  gfx 0x{h['gfx_size']:X}  {report['dict_name']!r}"
        )
    lines.append(f"buckets {report['bucket_count']}  clip nodes {report['clip_nodes']}  hash 0x{report['dict_hash']:08X}")
    for ad in report["anim_dicts"]:
        lines.append(f"anim dict {ad['name']!r}  nodes {ad['nodes']}")
    for clip in report["clips"]:
        lines.append(f"clip {clip['name']!r}  hash 0x{clip['hash']:08X}  duration {clip['duration']:.6g}")
        for anim in clip["anims"]:
            lines.append(
                f"  anim {anim['name']!r}  frames {anim['frames']}  blocks {len(anim['blocks'])}  tracks {len(anim['tracks'])}"
            )
            for i, bl in enumerate(anim["blocks"]):
                kinds = ",".join(str(c) for c in bl["counts"])
                lines.append(f"    block {i}: frames {bl['frames']}  frame_len {bl['frame_len']}  counts [{kinds}]")
    return "\n".join(lines)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("path")
    ap.add_argument("--raw", action="store_true", help="file is a decoded .#cd system image, not RSC8")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)
    with open(args.path, "rb") as f:
        data = f.read()
    report = inspect_bytes(data, raw=args.raw)
    payload = report_for_json(report)
    if args.json:
        print(json.dumps(payload, indent=2))
    else:
        print(format_text(report))
    return 0 if report.get("valid") else 1


if __name__ == "__main__":
    sys.exit(main())
