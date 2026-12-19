#!/usr/bin/env python3
"""Compile a VISE clip dictionary to a loose GTA VI 1.0.2.1 .zcd (RSC8).

    py -I scripts/stream-anim/zcd_write.py --smoke --out <runner>/mods/stream
    py -I scripts/stream-anim/zcd_write.py --spec wave.vanim.json --out <runner>/mods/stream --buckets 11

The system image is the layout CreateClipDictFromRsc8 / crClipDictionary place
walk (bucket count 1 puts every node in slot 0; --buckets 11 uses hash % 11).
Channels are only kinds 0, 2, and 4. Kinds 3, 6, and 9 are never written.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import struct
import sys

VBASE = 0x50000000
MAX_SYSTEM = 0xFFF0
RSC8_MAGIC = 0x38435352
# RegisterStreamingFile version is ((sys_flags & 0xF) << 4) | (gfx_flags & 0xF).
# CreateClipDictFromRsc8 also requires the low byte of the dword at +0x04 to be 0x41.
SYS_FLAGS_LOW = 0x4
GFX_FLAGS_LOW = 0x1

TRACKS = {
    "boneRotation": (0x98E1750C, 0, 4),
    "boneTranslation": (0xF791A95F, 2, 3),
    "boneScale": (0x7AAA9F60, 2, 3),
    "genericControl": (0x2DEEFADD, 4, 1),
}
DEFAULT_BITS = 12


def joaat(name: str) -> int:
    """Lowercase ASCII Jenkins one-at-a-time, matching 0x04FC21F0 / 0x04FC21D0."""
    h = 0
    for ch in name.encode("utf-8"):
        if 65 <= ch <= 90:
            ch += 32
        h = (h + ch) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h ^= h >> 6
    h = (h + (h << 3)) & 0xFFFFFFFF
    h ^= h >> 11
    return (h + (h << 15)) & 0xFFFFFFFF


def wrap_rsc8(system: bytes) -> bytes:
    """Same header as stream-prop rsc8.resource(system, b'', 0x4, 0x1)."""
    if len(system) > MAX_SYSTEM:
        raise SystemExit(
            f"system image is {len(system)} bytes (0x{len(system):X}); "
            f"the ClipStore simple path accepts at most 0x{MAX_SYSTEM:X}"
        )
    pad = (-len(system)) & 15
    system = system + bytes(pad)
    version = 0x1F00 | ((SYS_FLAGS_LOW & 0xF) << 4) | (GFX_FLAGS_LOW & 0xF)
    sys_flags = (SYS_FLAGS_LOW & 0x8000000F) | len(system)
    gfx_flags = GFX_FLAGS_LOW & 0xF
    return struct.pack("<4I", RSC8_MAGIC, version, sys_flags, gfx_flags) + system


def _bone_hash(value) -> int:
    if isinstance(value, bool):
        raise SystemExit("bone hash is not a boolean")
    if isinstance(value, int):
        return value & 0xFFFFFFFF
    if isinstance(value, str):
        text = value.strip()
        if text.lower().startswith("0x"):
            return int(text, 16) & 0xFFFFFFFF
        if text.isdigit():
            return int(text, 10) & 0xFFFFFFFF
        return joaat(text)
    raise SystemExit(f"bone must be a name or hash, not {type(value).__name__}")


def _canonicalize_quat(xyzw):
    x, y, z, w = (float(v) for v in xyzw)
    n = math.sqrt(x * x + y * y + z * z + w * w)
    if n == 0:
        return (0.0, 0.0, 0.0, 1.0)
    x, y, z, w = x / n, y / n, z / n, w / n
    if w < 0:
        x, y, z, w = -x, -y, -z, -w
    return (x, y, z, w)


def _as_components(kind_name, raw):
    ncomp = TRACKS[kind_name][2]
    if isinstance(raw, (int, float)) and ncomp == 1:
        return (float(raw),)
    if not isinstance(raw, (list, tuple)) or len(raw) < ncomp:
        raise SystemExit(f"{kind_name} keyframe needs {ncomp} numbers, got {raw!r}")
    comps = tuple(float(v) for v in raw[:ncomp])
    if kind_name == "boneRotation":
        comps = _canonicalize_quat(comps)
    return comps


def _resample(keys, frames):
    if len(keys) == frames:
        return keys
    if len(keys) == 1:
        return keys * frames
    if frames == 1:
        return [keys[0]]
    out = []
    last = len(keys) - 1
    for i in range(frames):
        t = i * last / (frames - 1)
        a = int(math.floor(t))
        b = min(a + 1, last)
        f = t - a
        mixed = tuple(keys[a][c] * (1 - f) + keys[b][c] * f for c in range(len(keys[0])))
        if len(mixed) == 4:
            mixed = _canonicalize_quat(mixed)
        out.append(mixed)
    return out


def _nearly_equal(a, b, eps=1e-6):
    return all(abs(x - y) <= eps for x, y in zip(a, b))


def _quantize(values, bits):
    lo = min(values)
    hi = max(values)
    levels = (1 << bits) - 1
    span = hi - lo
    if span == 0 or levels <= 0:
        return bits, 0.0, lo, [0] * len(values)
    quantum = span / levels
    packed = []
    for v in values:
        q = int(round((v - lo) / quantum))
        if q < 0:
            q = 0
        elif q > levels:
            q = levels
        packed.append(q)
    return bits, quantum, lo, packed


def _pack_frames(rows, total_bits):
    """LSB-first bits inside each byte. Each frame is padded to a 32-bit word."""
    frame_len = ((total_bits + 31) // 32) * 4
    out = bytearray(frame_len * len(rows))
    for fi, bits in enumerate(rows):
        base = fi * frame_len
        for i, bit in enumerate(bits):
            if bit:
                out[base + (i >> 3)] |= 1 << (i & 7)
    return bytes(out), frame_len


class _Chan:
    def __init__(self, kind, track, slot, payload):
        self.kind = kind
        self.track = track
        self.slot = slot
        self.payload = payload  # kind0 tuple, kind2 float, kind4 (bits, q, off, ints)


def _build_channels(tracks, frames, bits, root_space="native"):
    # Stock .#cd files sort tracks ascending by bone hash inside each kind group.
    keyed = []
    for tr in tracks:
        kind_name = tr["kind"]
        if kind_name not in TRACKS:
            raise SystemExit(f"unknown track kind {kind_name!r}")
        kind_hash, fmt, ncomp = TRACKS[kind_name]
        bone = _bone_hash(tr["bone"])
        keyed.append((kind_hash, bone, fmt, ncomp, kind_name, tr))
    keyed.sort(key=lambda item: (item[0], item[1]))

    channels = []
    built_tracks = []
    for ti, (kind_hash, bone, fmt, ncomp, kind_name, tr) in enumerate(keyed):
        keys = [_as_components(kind_name, k) for k in tr["keyframes"]]
        if not keys:
            raise SystemExit(f"track {ti} has no keyframes")
        series = _resample(keys, frames)
        if kind_name == "boneRotation" and bone in (0, joaat("skel_root")) and root_space == "relative":
            # CTaskScriptedAnimation (0x04A4E870) starts task+0x8D0 with
            # B = (0, 0, 1, 0), a 180-degree Z rotation, NOT identity.
            # For a desired heading-relative Q, store B^-1 * Q so that
            # B * (B^-1 * Q) = Q. B^-1 = (0, 0, -1, 0); quaternion signs
            # are equivalent, so canonicalization still permits w >= 0.
            # task+0x8C0 = (0, 1, 0, 0) is a different basis, not a pelvis
            # rotation; do not apply either correction to child bones.
            series = [_canonicalize_quat(_qmul((0, 0, -1, 0), q)) for q in series]
        built_tracks.append((bone, kind_hash, fmt))
        if kind_name == "boneRotation" and all(_nearly_equal(s, series[0]) for s in series):
            channels.append(_Chan(0, ti, 0, series[0][:3]))
            continue
        width = 1 if ncomp == 1 else 3
        for slot in range(width):
            col = [s[slot] for s in series]
            if all(abs(v - col[0]) <= 1e-6 for v in col):
                channels.append(_Chan(2, ti, slot, col[0]))
            else:
                channels.append(_Chan(4, ti, slot, _quantize(col, bits)))
        if kind_name == "boneRotation":
            # Dynamic quaternion tracks derive component 3 (w >= 0) via kind 7.
            channels.append(_Chan(7, ti, 3, None))
    return built_tracks, channels


def _block_bytes(channels, frame_slice, track_count):
    """frame_slice is a list of animation-frame indices included in this block.

    Each channel-list is padded to a multiple of 4 with `track_count << 2`.
    That value is one past the last track (slot 0). A zero pad is track 0
    slot 0; the game still walks it, and a kind-7 hit rereads track 0's
    quaternion as (w, x, y, z).
    """
    grouped = {k: [] for k in range(11)}
    for ch in channels:
        grouped[ch.kind].append(ch)
    params = bytearray()
    bit_rows = [[] for _ in frame_slice]
    total_bits = 0
    for kind in range(11):
        for ch in grouped[kind]:
            if kind == 0:
                params += struct.pack("<3f", *ch.payload)
            elif kind == 2:
                params += struct.pack("<f", ch.payload)
            elif kind == 4:
                nbits, quantum, offset, packed = ch.payload
                params += struct.pack("<Iff", nbits, quantum, offset)
                total_bits += nbits
                for row, src in zip(bit_rows, frame_slice):
                    word = packed[src]
                    for b in range(nbits):
                        row.append((word >> b) & 1)
            elif kind == 7:
                # Derived quaternion component carries zero parameter bytes and zero frame bits.
                pass
            else:
                raise SystemExit(f"refusing to emit channel kind {kind}")
    frame_blob, frame_len = _pack_frames(bit_rows, total_bits) if frame_slice else (b"", 0)
    if total_bits == 0:
        frame_blob, frame_len = b"", 0
    tail = bytearray()
    for kind in range(11):
        tail += struct.pack("<H", len(grouped[kind]))
    for kind in range(11):
        items = grouped[kind]
        for ch in items:
            tail += struct.pack("<H", ((ch.track & 0x3FFF) << 2) | (ch.slot & 3))
        pad = (4 - (len(items) % 4)) % 4
        # One past the last track. Never 0: that aliases track 0, slot 0.
        sentinel = (track_count & 0x3FFF) << 2
        if pad:
            tail += struct.pack("<" + "H" * pad, *([sentinel] * pad))
    data = bytes(params) + frame_blob + bytes(tail)
    header = struct.pack(
        "<5I5H2B",
        0,  # signature; place does not read it. 0 matches the minimal image.
        len(data),
        0,
        len(params),
        len(data),
        2,
        len(frame_slice),
        frame_len,
        0,
        total_bits & 0xFFFF,
        11,
        0,
    )
    return header + data, len(data)


def _split_spans(nframes, max_block):
    if nframes < 1:
        raise SystemExit("a clip needs at least 1 frame")
    if not max_block or max_block >= nframes:
        return [(0, nframes)]
    if max_block < 2:
        raise SystemExit("a block must hold at least 2 frames so the next block can repeat one")
    spans = []
    start = 0
    while start < nframes:
        count = min(max_block, nframes - start)
        spans.append((start, count))
        if start + count >= nframes:
            break
        start += count - 1
    return spans


class _Img:
    def __init__(self):
        self.b = bytearray()

    def align(self, n):
        while len(self.b) % n:
            self.b.append(0)

    def here(self):
        return len(self.b)

    def raw(self, data: bytes):
        off = len(self.b)
        self.b += data
        return off

    def zeros(self, n):
        off = len(self.b)
        self.b += bytes(n)
        return off

    def patch(self, at, data):
        self.b[at:at + len(data)] = data

    def p64(self, at, off):
        self.patch(at, struct.pack("<Q", 0 if off is None else VBASE + off))


def _cstr(text: str) -> bytes:
    return text.encode("utf-8") + b"\x00"


def compile_clips(dict_name, clips, bucket_count=11, bits=DEFAULT_BITS, max_block_frames=None):
    """Return the RSC8 file bytes for one crClipDictionary."""
    if not dict_name:
        raise SystemExit("dictionary name is empty")
    if bucket_count < 1:
        raise SystemExit("bucket count must be at least 1")
    if not clips:
        raise SystemExit("clips list is empty")

    prepared = []
    for clip in clips:
        name = clip.get("name")
        if not name:
            raise SystemExit("clip is missing a name")
        fps = float(clip.get("fps") or 30)
        if fps <= 0:
            raise SystemExit(f"{name}: fps must be above 0")
        raw_tracks = list(clip.get("tracks") or [])
        root_space = clip.get("root_space", "relative")
        if root_space not in ("relative", "native"):
            raise SystemExit(f"{name}: root_space must be relative or native")
        if root_space == "relative" and not any(
            tr.get("kind") == "boneRotation" and _bone_hash(tr["bone"]) in (0, joaat("skel_root"))
            for tr in raw_tracks
        ):
            # Missing root channels otherwise leave the task's half-turn intact.
            raw_tracks.append({"bone": "skel_root", "kind": "boneRotation", "keyframes": [[0, 0, 0, 1]]})
        if "frames" in clip and clip["frames"] is not None:
            frames = int(clip["frames"])
        else:
            frames = 1
            for tr in raw_tracks:
                frames = max(frames, len(tr.get("keyframes") or []))
        if frames < 1:
            raise SystemExit(f"{name}: frame count must be at least 1")
        built_tracks, channels = _build_channels(raw_tracks, frames, int(clip.get("bits") or bits), root_space)
        spans = _split_spans(frames, clip.get("max_block_frames", max_block_frames))
        blocks = []
        for start, count in spans:
            indices = list(range(start, start + count))
            blob, data_len = _block_bytes(channels, indices, len(built_tracks))
            blocks.append((blob, data_len, count))
        block_frames = sum(c for _, _, c in blocks)
        if block_frames != frames + len(blocks) - 1:
            raise SystemExit(f"{name}: block overlap invariant failed")
        duration = (frames - 1) / fps
        anim_name = f"{dict_name}@{name}"
        prepared.append({
            "name": name,
            "hash": joaat(name),
            "anim_name": anim_name,
            "anim_hash": joaat(anim_name),
            "tracks": built_tracks,
            "blocks": blocks,
            "frames": frames,
            "duration": duration,
            "clip_text": f"pack:/{name}.clip",
            "anim_text": f"pack:/{anim_name}.anim",
        })

    dict_hash = joaat(dict_name)
    anim_dict_name = f"{dict_name}-0"
    anim_dict_hash = joaat(anim_dict_name)
    img = _Img()

    dict_at = img.zeros(0xB0)
    clip_at = [img.zeros(0x90) for _ in prepared]
    adict_at = img.zeros(0x70)
    anim_at = [img.zeros(0x70) for _ in prepared]

    block_arr_at = []
    for clip in prepared:
        img.align(8)
        block_arr_at.append(img.zeros(8 * len(clip["blocks"])))
    track_at = []
    for clip in prepared:
        img.align(8)
        raw = b"".join(struct.pack("<3I", *t) for t in clip["tracks"])
        track_at.append(img.raw(raw) if raw else img.here())
        if len(raw) % 8:
            img.zeros(8 - (len(raw) % 8))
        elif not raw:
            pass

    img.align(8)
    clip_tags_at = [img.zeros(0x30) for _ in prepared]
    clip_props_at = [img.zeros(0x30) for _ in prepared]
    img.align(8)
    clip_node_at = [img.zeros(0x18) for _ in prepared]
    anim_node_at = [img.zeros(0x18) for _ in prepared]
    img.align(8)
    clip_buckets = img.zeros(8 * bucket_count)
    anim_buckets = img.zeros(8 * bucket_count)
    entry_at = img.zeros(0x10)

    part_at = []
    layer_at = []
    for _ in prepared:
        img.align(8)
        part_at.append(img.zeros(0x18))
        img.align(8)
        layer_at.append(img.zeros(0x38))

    block_at = []
    for clip in prepared:
        offs = []
        for blob, _, _ in clip["blocks"]:
            img.align(16)
            offs.append(img.raw(blob))
        block_at.append(offs)

    img.align(16)
    strings = {}

    def add_str(text):
        if text not in strings:
            strings[text] = img.raw(_cstr(text))
        return strings[text]

    name_off = add_str(dict_name)
    adict_name_off = add_str(anim_dict_name)
    for clip in prepared:
        clip["clip_off"] = add_str(clip["clip_text"])
        clip["anim_off"] = add_str(clip["anim_text"])

    # pgBasePageMap placeholder (+0x08 on crClipDictionary). pgBase::Place (0x04DA6330)
    # skips filling the page map when +0x08 is 0, causing ClipStore::GetMap (0x01F6DCD0)
    # to dereference NULL on REMOVE_ANIM_DICT / eviction.
    img.align(16)
    page_map_at = img.zeros(0x20)

    def put(at, fmt, *vals):
        img.patch(at, struct.pack(fmt, *vals))

    put(page_map_at + 0x08, "<B", 1)  # 1 virtual page, 0 physical pages

    # dictionary
    img.p64(dict_at + 0x08, page_map_at)
    img.p64(dict_at + 0x38, name_off)
    put(dict_at + 0x40, "<HHI", len(dict_name), len(dict_name) + 1, 1)
    img.p64(dict_at + 0x48, clip_buckets)
    put(dict_at + 0x50, "<I", bucket_count)
    put(dict_at + 0x58, "<H", len(prepared))
    put(dict_at + 0x5C, "<I", 0x01000000)
    put(dict_at + 0x68, "<I", dict_hash)
    put(dict_at + 0x6C, "<I", 2)
    img.p64(dict_at + 0x70, entry_at)
    put(dict_at + 0x78, "<HH", 1, 1)
    put(dict_at + 0x90, "<I", len(prepared))
    put(dict_at + 0x94, "<I", 0x01000000)

    # clip buckets, chained on collision. crClipDictionary keys nodes by u64
    # ((dict_hash << 32) | clip_hash) and indexes bucket = key64 % bucket_count.
    next_of = [None] * len(prepared)
    slot_head = [None] * bucket_count
    for i in range(len(prepared)):
        clip_key64 = (dict_hash << 32) | prepared[i]["hash"]
        slot = clip_key64 % bucket_count
        next_of[i] = slot_head[slot]
        slot_head[slot] = i
    for slot, head in enumerate(slot_head):
        if head is not None:
            img.p64(clip_buckets + slot * 8, clip_node_at[head])
    for i, clip in enumerate(prepared):
        put(clip_node_at[i], "<II", clip["hash"], dict_hash)
        img.p64(clip_node_at[i] + 0x08, clip_at[i])
        nxt = next_of[i]
        img.p64(clip_node_at[i] + 0x10, None if nxt is None else clip_node_at[nxt])

    # anim dictionary
    img.p64(adict_at + 0x38, adict_name_off)
    put(adict_at + 0x40, "<HHI", len(anim_dict_name), len(anim_dict_name) + 1, 1)
    img.p64(adict_at + 0x48, anim_buckets)
    put(adict_at + 0x50, "<I", bucket_count)
    put(adict_at + 0x58, "<H", len(prepared))
    put(adict_at + 0x68, "<I", anim_dict_hash)
    put(adict_at + 0x6C, "<I", 2)

    anim_next = [None] * len(prepared)
    anim_head = [None] * bucket_count
    for i, clip in enumerate(prepared):
        slot = clip["anim_hash"] % bucket_count
        anim_next[i] = anim_head[slot]
        anim_head[slot] = i
    for slot, head in enumerate(anim_head):
        if head is not None:
            img.p64(anim_buckets + slot * 8, anim_node_at[head])
    for i, clip in enumerate(prepared):
        put(anim_node_at[i], "<II", clip["anim_hash"], 0)
        img.p64(anim_node_at[i] + 0x08, anim_at[i])
        nxt = anim_next[i]
        img.p64(anim_node_at[i] + 0x10, None if nxt is None else anim_node_at[nxt])

    img.p64(entry_at, adict_at)
    put(entry_at + 0x08, "<II", anim_dict_hash, 1)

    for i, clip in enumerate(prepared):
        c = clip_at[i]
        put(c + 0x10, "<I", 1)
        img.p64(c + 0x18, dict_at)
        put(c + 0x20, "<I", 2)
        img.p64(c + 0x28, clip["clip_off"])
        text = clip["clip_text"]
        put(c + 0x30, "<HHI", len(text), len(text) + 1, 1)
        # Runtime playback (0x021365CF) dereferences clip+0x40 (crTags) without a null check;
        # emit valid empty 0x30-byte crTags (+0x40) and crProperties (+0x48) structs.
        img.p64(c + 0x40, clip_tags_at[i])
        img.p64(c + 0x48, clip_props_at[i])
        img.p64(clip_tags_at[i] + 0x10, c)
        put(clip_tags_at[i] + 0x20, "<Q", 1)
        img.p64(clip_props_at[i] + 0x10, c)
        put(clip_props_at[i] + 0x20, "<Q", 1)
        put(c + 0x58, "<II", clip["hash"], dict_hash)
        img.p64(c + 0x68, part_at[i])
        put(c + 0x70, "<HH", 1, 1)
        put(c + 0x78, "<f", clip["duration"])

        put(part_at[i] + 0x08, "<HH", 1, 1)
        img.p64(part_at[i], layer_at[i])
        put(part_at[i] + 0x10, "<f", clip["duration"])

        img.p64(layer_at[i], anim_at[i])
        put(layer_at[i] + 0x08, "<I", clip["anim_hash"])
        put(layer_at[i] + 0x28, "<fff", 0.0, clip["duration"], 1.0)

        a = anim_at[i]
        put(a + 0x10, "<Q", 2)
        img.p64(a + 0x18, adict_at)
        put(a + 0x20, "<HHHH", 0x0140, 0, clip["frames"], clip["frames"])
        put(a + 0x28, "<fI", clip["duration"], 0)
        img.p64(a + 0x30, clip["anim_off"])
        put(a + 0x48, "<I", max(len(bl[0]) for bl in clip["blocks"]))
        img.p64(a + 0x50, block_arr_at[i])
        put(a + 0x58, "<HH", len(clip["blocks"]), 1)
        if clip["tracks"]:
            img.p64(a + 0x60, track_at[i])
        put(a + 0x68, "<HH", len(clip["tracks"]), len(clip["tracks"]))
        for bi, off in enumerate(block_at[i]):
            img.p64(block_arr_at[i] + bi * 8, off)

    system = bytes(img.b)
    if len(system) > MAX_SYSTEM:
        raise SystemExit(
            f"system image is {len(system)} bytes (0x{len(system):X}); "
            f"the ClipStore simple path accepts at most 0x{MAX_SYSTEM:X}. "
            "Split the dictionary."
        )
    return wrap_rsc8(system)


def compile_spec(spec, bucket_count=11, max_block_frames=None, bits=DEFAULT_BITS):
    if not isinstance(spec, dict):
        raise SystemExit("spec must be a JSON object")
    name = spec.get("dict")
    if not name or not isinstance(name, str):
        raise SystemExit("spec.dict must be a name")
    fps = spec.get("fps", 30)
    clips = []
    for clip in spec.get("clips") or []:
        if not isinstance(clip, dict):
            raise SystemExit("each clip must be an object")
        item = dict(clip)
        item.setdefault("fps", fps)
        clips.append(item)
    blob = compile_clips(name, clips, bucket_count, bits, spec.get("maxBlockFrames", max_block_frames))
    return blob, name, [c["name"] for c in clips]


def _qmul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    )


def _axis_quat(axis, degrees):
    """Unit quaternion for a right-handed rotation of `degrees` around `axis`."""
    half = math.radians(degrees) * 0.5
    scale = math.sqrt(sum(c * c for c in axis))
    ax = tuple(c / scale for c in axis) if scale > 0.0 else (0.0, 0.0, 1.0)
    s = math.sin(half)
    return (ax[0] * s, ax[1] * s, ax[2] * s, math.cos(half))


def _qrot(q, v):
    """Rotate vector v by quaternion q (xyzw). q and -q are the same rotation."""
    x, y, z, w = _canonicalize_quat(q)
    vx, vy, vz = v
    tx = 2.0 * (y * vz - z * vy)
    ty = 2.0 * (z * vx - x * vz)
    tz = 2.0 * (x * vy - y * vx)
    return (
        vx + w * tx + (y * tz - z * ty),
        vy + w * ty + (z * tx - x * tz),
        vz + w * tz + (x * ty - y * tx),
    )


def wave_rotation(amplitude, frames, phase=0.0, base=(0.0, 0.0, 0.0, 1.0), axis=(0.0, 0.0, 1.0)):
    """Oscillate smoothly around a verified GTA VI bone-local base pose (packs as kind 4)."""
    scale = math.sqrt(sum(c * c for c in axis))
    ax = tuple(c / scale for c in axis) if scale > 0.0 else (0.0, 0.0, 1.0)
    base_q = _canonicalize_quat(base)
    keys = []
    for i in range(frames):
        ang = math.sin(2.0 * math.pi * i / frames + phase) * amplitude
        half = ang * 0.5
        s = math.sin(half)
        delta = (ax[0] * s, ax[1] * s, ax[2] * s, math.cos(half))
        keys.append(list(_canonicalize_quat(_qmul(base_q, delta))))
    return keys


# Bone length is local +X. World axes are +X right, +Y forward, +Z up.
# Identity on skel_r_upperarm is a T-pose (arm straight out to the right).
# A positive Y rotation lowers that arm; negative Y lifts it. Elbow flexion
# that brings the hand up beside the head is a negative Z hinge once the arm
# is raised forward. A -90 degree hand roll around local +X turns the palm
# toward +Y (the person being greeted) without twisting the wrist off the forearm.
# Clavicle rest is the decoded male pose; identity there drives the shoulder
# into the head. Root heading is compensated later by the relative-root pass.
_CLAVICLE_REST = (0.17, 0.69, -0.24, 0.65)
_WAVE_UPPER = _qmul(_axis_quat((0.0, 1.0, 0.0), -75.0), _axis_quat((0.0, 0.0, 1.0), 50.0))
# A few degrees of X on the elbow keeps the hinge from sitting on a pure Z
# quaternion (every component then animates) and gives the forearm a slight
# natural carry angle. The bend itself stays the negative Z hinge.
_WAVE_FORE = _qmul(_axis_quat((1.0, 0.0, 0.0), 8.0), _axis_quat((0.0, 0.0, 1.0), -50.0))
_WAVE_HAND = _axis_quat((1.0, 0.0, 0.0), -90.0)
_SALUTE_UPPER = _qmul(_axis_quat((0.0, 1.0, 0.0), -75.0), _axis_quat((0.0, 0.0, 1.0), 10.0))
_SALUTE_FORE = _axis_quat((0.0, 0.0, 1.0), 65.0)
_SALUTE_HAND = _axis_quat((1.0, 0.0, 0.0), -105.0)


def arm_pose_metrics(upper, fore, hand):
    """Shoulder-local chain: upper 0.28, forearm 0.25, length along local +X.

    `bend` is the angle in degrees between the forearm direction and the hand
    direction. A broken wrist is a large bend. `palm` is local +Z of the hand.
    """
    u = _canonicalize_quat(upper)
    f = _canonicalize_quat(fore)
    h = _canonicalize_quat(hand)
    upper_dir = _qrot(u, (1.0, 0.0, 0.0))
    fore_q = _qmul(u, f)
    fore_dir = _qrot(fore_q, (1.0, 0.0, 0.0))
    hand_q = _qmul(fore_q, h)
    hand_dir = _qrot(hand_q, (1.0, 0.0, 0.0))
    palm = _qrot(hand_q, (0.0, 0.0, 1.0))
    elbow = tuple(0.28 * c for c in upper_dir)
    wrist = tuple(elbow[i] + 0.25 * fore_dir[i] for i in range(3))
    dot = max(-1.0, min(1.0, sum(a * b for a, b in zip(fore_dir, hand_dir))))
    bend = math.degrees(math.acos(dot))
    return {
        "upper": upper_dir,
        "fore": fore_dir,
        "wrist": wrist,
        "palm": palm,
        "bend": bend,
    }


def _gesture_tracks(frames, clavicle, upper, fore, hand, amps):
    tracks = []
    poses = (
        ("skel_r_clavicle", clavicle, (0.0, 1.0, 0.0), amps[0], 0.0),
        ("skel_r_upperarm", upper, (0.0, 1.0, 0.15), amps[1], 0.15),
        ("skel_r_forearm", fore, (0.0, 0.0, 1.0), amps[2], 0.35),
        ("skel_r_hand", hand, (0.0, 0.0, 1.0), amps[3], 0.55),
    )
    for bone, base, axis, amp, phase in poses:
        tracks.append({
            "bone": bone,
            "kind": "boneRotation",
            "keyframes": wave_rotation(amp, frames, phase, base=base, axis=axis),
        })
    return tracks


def smoke_clips():
    """Heading-relative static pose, a forward palm wave, and a palm-down salute.

    Both gestures keep the right hand above the shoulder and in front of the
    chest. The wave shows the palm. The salute holds the hand at the brow with
    the palm down. Neither rolls the wrist off the forearm or turns the body.
    """
    static = {
        "name": "static_pose",
        "fps": 30,
        "frames": 2,
        "tracks": [{
            "bone": "skel_root",
            "kind": "boneRotation",
            "keyframes": [[0, 0, 0, 1], [0, 0, 0, 1]],
        }],
    }
    wave = {
        "name": "wave_test",
        "fps": 30,
        "frames": 60,
        "tracks": _gesture_tracks(
            60, _CLAVICLE_REST, _WAVE_UPPER, _WAVE_FORE, _WAVE_HAND,
            (0.02, 0.05, 0.22, 0.18),
        ),
    }
    salute = {
        "name": "salute_test",
        "fps": 30,
        "frames": 40,
        "tracks": _gesture_tracks(
            40, _CLAVICLE_REST, _SALUTE_UPPER, _SALUTE_FORE, _SALUTE_HAND,
            (0.015, 0.03, 0.04, 0.03),
        ),
    }
    return [static, wave, salute]


def luau_script(dict_name, clip_names):
    def esc(s):
        return s.replace("\\", "\\\\").replace('"', '\\"')
    lines = [
        "-- Plays the compiled clip dictionary once vise-vfs has registered it.",
        "local ready = false",
        "vise.events.on(\"vise.vfs.anim_registered\", function(name)",
        f"    if name == \"{esc(dict_name)}\" then ready = true end",
        "end)",
        "vise.on_tick(function()",
        "    if not ready or not vise.native.available() then",
        "        return",
        "    end",
        "    local ped = vise.native.call(\"PLAYER::PLAYER_PED_ID\", \"->h\")",
        "    if not vise.native.handle_valid(ped) then",
        "        return",
        "    end",
        "    ready = false",
    ]
    for clip in clip_names:
        lines.append(f"    vise.anim.play(ped, \"{esc(dict_name)}\", \"{esc(clip)}\")")
    lines.append("end)")
    lines.append("")
    return "\n".join(lines)


def _write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)
    print(f"{path}: {len(data)} bytes")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--smoke", action="store_true", help="write addon/vise_anim_smoke.zcd (static_pose, wave_test, salute_test)")
    ap.add_argument("--spec", help="VISE .vanim.json clip spec")
    ap.add_argument("--out", help="stream folder; files land in <out>/addon/")
    ap.add_argument("--buckets", type=int, default=11, choices=(1, 11), help="clip/anim hash buckets (default 11)")
    ap.add_argument("--emit-luau", help="also write a Luau script that plays the clips")
    args = ap.parse_args(argv)
    if args.smoke == bool(args.spec):
        raise SystemExit("pass --smoke or --spec, not both")
    if not args.out:
        raise SystemExit("--out is required")
    if args.smoke:
        dict_name = "vise_anim_smoke"
        clips = smoke_clips()
        blob = compile_clips(dict_name, clips, args.buckets)
        names = [clip["name"] for clip in clips]
    else:
        with open(args.spec, "r", encoding="utf-8-sig") as f:
            spec = json.load(f)
        blob, dict_name, names = compile_spec(spec, args.buckets)
    out = os.path.join(args.out, "addon", dict_name + ".zcd")
    _write(out, blob)
    if args.emit_luau:
        text = luau_script(dict_name, names)
        os.makedirs(os.path.dirname(os.path.abspath(args.emit_luau)), exist_ok=True)
        with open(args.emit_luau, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        print(args.emit_luau)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except BrokenPipeError:
        sys.exit(0)
