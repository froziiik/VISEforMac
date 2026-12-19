#!/usr/bin/env python3
"""Unit tests for scripts/stream-anim. Synthetic bytes only; no game files."""

from __future__ import annotations

import contextlib
import io
import json
import math
import pathlib
import struct
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "stream-anim"))

import mrf_inspect  # noqa: E402
import zcd_inspect  # noqa: E402
import zcd_write  # noqa: E402

VBASE = 0x50000000


def _canon(x, y, z, w):
    n = math.sqrt(x * x + y * y + z * z + w * w) or 1.0
    x, y, z, w = x / n, y / n, z / n, w / n
    if w < 0:
        x, y, z, w = -x, -y, -z, -w
    return (x, y, z, w)


class HashTests(unittest.TestCase):
    def test_known_names(self):
        self.assertEqual(zcd_write.joaat("boneRotation"), 0x98E1750C)
        self.assertEqual(zcd_write.joaat("boneTranslation"), 0xF791A95F)
        self.assertEqual(zcd_write.joaat("boneScale"), 0x7AAA9F60)
        self.assertEqual(zcd_write.joaat("genericControl"), 0x2DEEFADD)
        self.assertEqual(zcd_write.joaat("tongue_lick_loop"), 0x665A9A8C)
        self.assertEqual(zcd_write.joaat("ABC"), zcd_write.joaat("abc"))


class HeaderTests(unittest.TestCase):
    def test_minimal_static_header_and_roundtrip(self):
        blob = zcd_write.compile_clips("custom@bone", [{
            "name": "idle",
            "fps": 30,
            "frames": 2,
            "tracks": [{"bone": "root", "kind": "boneRotation", "keyframes": [[0, 0, 0, 1]]}],
        }], bucket_count=1)
        magic, version, sys_flags, gfx_flags = struct.unpack_from("<4I", blob, 0)
        self.assertEqual(magic, 0x38435352)
        self.assertEqual(version, 0x00001F41)
        self.assertEqual(((sys_flags & 0xF) << 4) | (gfx_flags & 0xF), 0x41)
        self.assertEqual(gfx_flags, 1)
        sys_size = sys_flags & 0xFFF0
        self.assertGreaterEqual(sys_size, 0x380)
        self.assertEqual(sys_flags, sys_size | 0x4)
        report = zcd_inspect.inspect_bytes(blob)
        self.assertTrue(report["valid"], report.get("errors"))
        self.assertEqual(report["dict_name"], "custom@bone")
        clip = report["clips"][0]
        self.assertEqual(clip["hash"], zcd_write.joaat("idle"))
        anim = clip["anims"][0]
        self.assertEqual(anim["frames"], 2)
        self.assertEqual(len(anim["blocks"]), 1)
        self.assertEqual(anim["blocks"][0]["counts"][0], 2)
        track_index = next(i for i, t in enumerate(anim["tracks"]) if t["bone"] == zcd_write.joaat("root"))
        xyz = next(c["xyz"] for c in anim["blocks"][0]["channels"] if c["item"] >> 2 == track_index)
        self.assertEqual(xyz, (0.0, 0.0, 0.0))
        self.assertEqual(sum(bl["frames"] for bl in anim["blocks"]), anim["frames"] + len(anim["blocks"]) - 1)


class SmokeTests(unittest.TestCase):
    def test_wave_kind4_matches_input(self):
        blob = zcd_write.compile_clips("vise_anim_smoke", zcd_write.smoke_clips(), 1)
        report = zcd_inspect.inspect_bytes(blob)
        self.assertTrue(report["valid"], report.get("errors"))
        by_name = {c["name"].split("/")[-1].replace(".clip", ""): c for c in report["clips"]}
        # stored text is pack:/name.clip; the cstring keeps that prefix
        clips = {}
        for clip in report["clips"]:
            stem = clip["name"]
            if stem.startswith("pack:/") and stem.endswith(".clip"):
                stem = stem[len("pack:/"):-len(".clip")]
            clips[stem] = clip
        self.assertEqual(set(clips), {"static_pose", "wave_test", "salute_test"})
        wave = clips["wave_test"]["anims"][0]
        self.assertEqual(wave["frames"], 60)
        self.assertEqual(wave["blocks"][0]["counts"][4] > 0, True)
        chans = [c for c in wave["blocks"][0]["channels"] if c["kind"] == 4]
        # Tracks are sorted ascending by bone JOAAT32 inside boneRotation.
        wave_spec = next(c for c in zcd_write.smoke_clips() if c["name"] == "wave_test")
        input_tracks = sorted(
            ((zcd_write.joaat(t["bone"]), t["keyframes"]) for t in wave_spec["tracks"]),
            key=lambda x: x[0],
        )
        expected_bones = sorted(
            zcd_write.joaat(b)
            for b in ("skel_r_clavicle", "skel_r_upperarm", "skel_r_forearm", "skel_r_hand")
        )
        self.assertEqual([t["bone"] for t in wave["tracks"]], sorted(expected_bones + [zcd_write.joaat("skel_root")]))
        self.assertEqual([b for b, _ in input_tracks], expected_bones)
        expected = []
        for _, keyframes in input_tracks:
            series = [_canon(*k) for k in keyframes]
            for comp in range(3):
                expected.append([s[comp] for s in series])
        self.assertEqual(len(chans), len(expected))
        for got, want in zip(chans, expected):
            for a, b in zip(got["values"], want):
                self.assertLessEqual(abs(a - b), 0.002)
        # 12 channels * 12 bits = 144 bits -> 20 bytes per frame; 4 kind-7 derived w channels.
        self.assertEqual(wave["blocks"][0]["frame_len"], 20)
        self.assertEqual(wave["blocks"][0]["counts"][7], 4)
        salute = clips["salute_test"]["anims"][0]
        self.assertEqual(salute["frames"], 40)
        self.assertEqual(
            [t["bone"] for t in salute["tracks"]],
            sorted(expected_bones + [zcd_write.joaat("skel_root")]),
        )
        del by_name

    def test_wave_and_salute_stay_upright_and_forward(self):
        """Right hand stays above the shoulder, in front of the chest, wrist intact.

        Length is local +X. +Y is forward and +Z is up. The wave palm faces
        forward. The salute palm faces down. A 180 degree body turn would fail
        the root test; a rolled wrist fails the bend limit.
        """
        def samples(name):
            clip = next(c for c in zcd_write.smoke_clips() if c["name"] == name)
            by_bone = {t["bone"]: t["keyframes"] for t in clip["tracks"]}
            frames = range(0, clip["frames"], max(1, clip["frames"] // 8))
            return [zcd_write.arm_pose_metrics(
                by_bone["skel_r_upperarm"][i],
                by_bone["skel_r_forearm"][i],
                by_bone["skel_r_hand"][i],
            ) for i in frames]

        for pose in samples("wave_test"):
            self.assertGreater(pose["upper"][2], 0.45)
            self.assertGreater(pose["wrist"][0], 0.0)
            self.assertGreater(pose["wrist"][1], 0.05)
            self.assertGreater(pose["wrist"][2], 0.25)
            self.assertGreater(pose["palm"][1], 0.55)
            self.assertLess(pose["bend"], 35.0)
            self.assertGreater(pose["fore"][1], -0.35)
        for pose in samples("salute_test"):
            self.assertGreater(pose["upper"][2], 0.4)
            self.assertGreater(pose["wrist"][1], 0.05)
            self.assertGreater(pose["wrist"][2], 0.25)
            self.assertLess(pose["palm"][2], -0.6)
            self.assertLess(pose["bend"], 35.0)
            self.assertGreater(pose["fore"][2], 0.0)


    def test_clip_bucket_uses_64bit_dict_and_clip_key(self):
        blob = zcd_write.compile_clips("vise_anim_smoke", zcd_write.smoke_clips(), 11)
        report = zcd_inspect.inspect_bytes(blob)
        self.assertTrue(report["valid"], report.get("errors"))
        img = blob[16:]
        buckets_off = struct.unpack_from("<Q", img, 0x48)[0] - VBASE
        dict_hash = zcd_write.joaat("vise_anim_smoke")
        wave_hash = zcd_write.joaat("wave_test")
        # 32-bit leaf % 11 is 4, but 64-bit ((dict << 32) | clip) % 11 is 8.
        self.assertEqual(wave_hash % 11, 4)
        expected_slot = ((dict_hash << 32) | wave_hash) % 11
        self.assertEqual(expected_slot, 8)
        node_ptr = struct.unpack_from("<Q", img, buckets_off + expected_slot * 8)[0]
        self.assertNotEqual(node_ptr, 0)
        key, pad = struct.unpack_from("<II", img, node_ptr - VBASE)
        self.assertEqual(key, wave_hash)
        self.assertEqual(pad, dict_hash)
        # Moving the node into bucket 4 must be rejected by zcd_inspect.
        broken = bytearray(blob)
        struct.pack_into("<Q", broken, 16 + buckets_off + expected_slot * 8, 0)
        struct.pack_into("<Q", broken, 16 + buckets_off + 4 * 8, node_ptr)
        bad_report = zcd_inspect.inspect_bytes(bytes(broken))
        self.assertFalse(bad_report["valid"])
        self.assertTrue(any("expected bucket 8" in e for e in bad_report["errors"]))

    def test_clip_emits_non_null_cr_tags_and_properties(self):
        blob = zcd_write.compile_clips("vise_anim_smoke", zcd_write.smoke_clips(), 11)
        report = zcd_inspect.inspect_bytes(blob)
        self.assertTrue(report["valid"], report.get("errors"))
        img = blob[16:]
        clip_off = report["clips"][0]["offset"]
        tags_ptr = struct.unpack_from("<Q", img, clip_off + 0x40)[0]
        props_ptr = struct.unpack_from("<Q", img, clip_off + 0x48)[0]
        self.assertGreaterEqual(tags_ptr, VBASE)
        self.assertGreaterEqual(props_ptr, VBASE)
        self.assertEqual(struct.unpack_from("<I", img, tags_ptr - VBASE + 0x1C)[0], 0)
        self.assertEqual(struct.unpack_from("<Q", img, tags_ptr - VBASE + 0x20)[0], 1)
        self.assertEqual(struct.unpack_from("<Q", img, props_ptr - VBASE + 0x20)[0], 1)
        # Nulling clip+0x40 must be rejected by zcd_inspect.
        broken = bytearray(blob)
        struct.pack_into("<Q", broken, 16 + clip_off + 0x40, 0)
        bad = zcd_inspect.inspect_bytes(bytes(broken))
        self.assertFalse(bad["valid"])
        self.assertTrue(any("crTags" in e for e in bad["errors"]))


class RootBasisTests(unittest.TestCase):
    def _root(self, clip):
        report = zcd_inspect.inspect_bytes(zcd_write.compile_clips("root_test", [clip]))
        self.assertTrue(report["valid"], report.get("errors"))
        anim = report["clips"][0]["anims"][0]
        index = next(i for i, t in enumerate(anim["tracks"]) if t["bone"] in (0, zcd_write.joaat("skel_root")))
        channel = next(c for c in anim["blocks"][0]["channels"] if c["item"] >> 2 == index)
        return _canon(*channel["xyz"], math.sqrt(max(0, 1 - sum(v * v for v in channel["xyz"]))))

    def test_smoke_root_cancels_task_half_turn(self):
        for clip in zcd_write.smoke_clips():
            stored = self._root(clip)
            effective = zcd_write._qmul((0, 0, 1, 0), stored)
            self.assertAlmostEqual(abs(effective[3]), 1)
            self.assertEqual(effective[:3], (0, 0, 0))

    def test_explicit_root_names_hashes_and_authored_turn(self):
        desired = (0, 0, math.sin(0.3), math.cos(0.3))
        for bone in ("SKEL_ROOT", zcd_write.joaat("skel_root"), 0, "0x0"):
            clip = {"name": "turn", "tracks": [{"bone": bone, "kind": "boneRotation", "keyframes": [desired]}]}
            stored = self._root(clip)
            effective = zcd_write._qmul((0, 0, 1, 0), stored)
            self.assertAlmostEqual(abs(sum(a * b for a, b in zip(effective, desired))), 1, places=6)
            self.assertEqual(len(clip["tracks"]), 1)  # Compilation never mutates the spec.

    def test_native_root_is_not_corrected_twice(self):
        clip = {"name": "native", "root_space": "native", "tracks": [
            {"bone": "skel_root", "kind": "boneRotation", "keyframes": [[0, 0, 1, 0]]},
        ]}
        self.assertEqual(self._root(clip), (0, 0, 1, 0))
        with self.assertRaises(SystemExit):
            zcd_write.compile_clips("bad", [{"name": "bad", "root_space": "typo"}])

    def test_moving_root_and_pelvis_remain_independent(self):
        desired = [(0, 0, math.sin(a), math.cos(a)) for a in (0.15, 0.3, 0.45)]
        pelvis = _canon(0.1, 0.2, 0.3, 0.9)
        clip = {"name": "turn", "tracks": [
            {"bone": "skel_root", "kind": "boneRotation", "keyframes": desired},
            {"bone": "skel_pelvis", "kind": "boneRotation", "keyframes": [pelvis]},
        ]}
        report = zcd_inspect.inspect_bytes(zcd_write.compile_clips("turn", [clip]))
        self.assertTrue(report["valid"], report.get("errors"))
        anim = report["clips"][0]["anims"][0]
        for index, track in enumerate(anim["tracks"]):
            channels = [c for c in anim["blocks"][0]["channels"] if c["item"] >> 2 == index]
            if track["bone"] == zcd_write.joaat("skel_pelvis"):
                for a, b in zip(channels[0]["xyz"], pelvis[:3]):
                    self.assertAlmostEqual(a, b, places=6)
                continue
            xyz = []
            for slot in range(3):
                ch = next(c for c in channels if c["item"] & 3 == slot)
                xyz.append(ch["values"] if ch["kind"] == 4 else [ch["value"]] * 3)
            for frame, want in enumerate(desired):
                components = [axis[frame] for axis in xyz]
                stored = (*components, math.sqrt(max(0, 1 - sum(c * c for c in components))))
                effective = zcd_write._qmul((0, 0, 1, 0), stored)
                self.assertAlmostEqual(abs(sum(a * b for a, b in zip(effective, want))), 1, places=5)


class SpecTests(unittest.TestCase):
    SPEC = {
        "dict": "custom@wave",
        "fps": 30,
        "clips": [
            {
                "name": "wave_hi",
                "tracks": [
                    {"bone": "skel_r_upperarm", "kind": "boneRotation",
                     "keyframes": [[0, 0, 0, 1], [0, 0, 0.5, -0.86602540378]]},
                    {"bone": "skel_r_hand", "kind": "boneTranslation",
                     "keyframes": [[0, 0, 0], [0, 0.1, 0]]},
                    {"bone": "skel_r_hand", "kind": "boneScale",
                     "keyframes": [[1, 1, 1], [1, 1, 1]]},
                    {"bone": "0x2DEEFADD", "kind": "genericControl",
                     "keyframes": [0.0, 1.0]},
                ],
            },
            {
                "name": "held",
                "frames": 1,
                "tracks": [
                    {"bone": "root", "kind": "boneRotation", "keyframes": [[0, 0, 0, 1]]},
                ],
            },
        ],
    }

    def _compile(self, buckets):
        return zcd_write.compile_spec(self.SPEC, bucket_count=buckets)

    def test_both_bucket_counts_and_kinds(self):
        for buckets in (1, 11):
            blob, name, clips = self._compile(buckets)
            self.assertEqual(name, "custom@wave")
            report = zcd_inspect.inspect_bytes(blob)
            self.assertTrue(report["valid"], report.get("errors"))
            self.assertEqual(report["bucket_count"], buckets)
            self.assertEqual(report["clip_nodes"], 2)
            wave = next(c for c in report["clips"] if c["name"].endswith("wave_hi.clip"))
            anim = wave["anims"][0]
            counts = anim["blocks"][0]["counts"]
            self.assertEqual(counts[3], 0)
            self.assertEqual(counts[6], 0)
            self.assertEqual(counts[9], 0)
            self.assertGreater(counts[4], 0)
            self.assertGreater(counts[2], 0)
            # negative w is flipped before the three stored components
            rot = next(t for t in anim["tracks"] if t["kind"] == 0x98E1750C)
            self.assertEqual(rot["format"], 0)
            trans = next(t for t in anim["tracks"] if t["kind"] == 0xF791A95F)
            self.assertEqual(trans["format"], 2)
            scale = next(t for t in anim["tracks"] if t["kind"] == 0x7AAA9F60)
            self.assertEqual(scale["format"], 2)
            ctrl = next(t for t in anim["tracks"] if t["kind"] == 0x2DEEFADD)
            self.assertEqual(ctrl["format"], 4)
            self.assertEqual(ctrl["bone"], 0x2DEEFADD)
            kind4 = [c for c in anim["blocks"][0]["channels"] if c["kind"] == 4]
            # first rotation channel is x, constant 0 stored as kind 4 or 2.
            # z of the second key is negative because w was negative.
            z_series = None
            for ch in kind4:
                slot = ch["item"] & 3
                if slot == 2 and abs(ch["values"][-1] - (-0.5)) < 0.02:
                    z_series = ch["values"]
            self.assertIsNotNone(z_series)
            held = next(c for c in report["clips"] if c["name"].endswith("held.clip"))
            self.assertEqual(held["anims"][0]["frames"], 1)

    def test_emit_luau_and_cli_spec(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            spec = root / "wave.vanim.json"
            spec.write_text(json.dumps(self.SPEC), encoding="utf-8")
            luau = root / "play.luau"
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = zcd_write.main(["--spec", str(spec), "--out", str(root), "--buckets", "11", "--emit-luau", str(luau)])
            self.assertEqual(rc, 0)
            self.assertIn(str(root), buf.getvalue())
            zcd = root / "addon" / "custom@wave.zcd"
            self.assertTrue(zcd.is_file())
            text = luau.read_text(encoding="utf-8")
            self.assertIn('vise.events.on("vise.vfs.anim_registered"', text)
            self.assertIn('vise.anim.play(ped, "custom@wave", "wave_hi")', text)
            self.assertIn('vise.native.call("PLAYER::PLAYER_PED_ID", "->h")', text)
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(zcd_inspect.main([str(zcd)]), 0)
            raw = zcd.read_bytes()[16:]
            self.assertEqual(zcd_inspect.inspect_bytes(raw, raw=True)["valid"], True)


def _channel_list_pads(blob):
    """Every padding u16 in every channel list, plus the sentinel it must match."""
    report = zcd_inspect.inspect_bytes(blob)
    found = []
    if not report.get("valid"):
        return report, found
    for clip in report["clips"]:
        for anim in clip["anims"]:
            sentinel = (len(anim["tracks"]) & 0x3FFF) << 2
            for block in anim["blocks"]:
                found.append((sentinel, block["pads"], block))
    return report, found


class ChannelPadTests(unittest.TestCase):
    def _assert_pads(self, blob):
        report, found = _channel_list_pads(blob)
        self.assertTrue(report["valid"], report.get("errors"))
        self.assertGreater(len(found), 0)
        saw_pad = False
        residues = set()
        for sentinel, pads, block in found:
            self.assertNotEqual(sentinel, 0)
            for kind, count in enumerate(block["counts"]):
                residue = count % 4
                residues.add(residue)
                self.assertEqual(len(pads[kind]), (4 - residue) % 4)
                for value in pads[kind]:
                    saw_pad = True
                    self.assertEqual(value, sentinel)
                    self.assertNotEqual(value, 0)
                    self.assertEqual(value & 3, 0)
                    self.assertGreaterEqual(value >> 2, 1)
        self.assertTrue(saw_pad)
        return residues

    def test_every_compiled_channel_list_pads_with_track_count(self):
        """Padding is track_count<<2, including kind 7. A 0 pad is track 0 slot 0."""
        static = zcd_write.compile_clips("custom@bone", [{
            "name": "idle",
            "fps": 30,
            "frames": 2,
            "tracks": [{"bone": "root", "kind": "boneRotation", "keyframes": [[0, 0, 0, 1]]}],
        }])
        smoke = zcd_write.compile_clips("vise_anim_smoke", zcd_write.smoke_clips(), 11)
        spec_blob, _name, _clips = zcd_write.compile_spec(SpecTests.SPEC, bucket_count=11)
        frames = 20
        keys = [[i / (frames - 1), 0, 0] for i in range(frames)]
        blocks = zcd_write.compile_clips("multi@block", [{
            "name": "slide",
            "fps": 30,
            "frames": frames,
            "max_block_frames": 8,
            "tracks": [{"bone": "root", "kind": "boneTranslation", "keyframes": keys}],
        }], 1)
        # 1, 2, and 3 real channels so the pad length is 3, 2, and 1.
        varied = []
        for n in (1, 2, 3, 4, 5):
            tracks = []
            for i in range(n):
                tracks.append({
                    "bone": f"skel_r_finger{i:02d}",
                    "kind": "boneRotation",
                    "keyframes": [
                        [0.1 * ((i % 3) + 1), 0.05, -0.2, 0.9],
                        [0.05, 0.2 * ((i % 3) + 1), -0.1, 0.95],
                    ],
                })
            varied.append(zcd_write.compile_clips(f"pad@{n}", [{
                "name": "pose",
                "frames": 2,
                "tracks": tracks,
            }], 1))
        residues = set()
        for blob in (static, smoke, spec_blob, blocks, *varied):
            residues |= self._assert_pads(blob)
        self.assertEqual(residues, {0, 1, 2, 3})

        # Wave's four kind-7 channels are an exact multiple of 4 (no pad).
        # A single animated bone emits one kind-7 item and three sentinel pads.
        report = zcd_inspect.inspect_bytes(smoke)
        wave = next(c for c in report["clips"] if c["name"].endswith("wave_test.clip"))
        block = wave["anims"][0]["blocks"][0]
        self.assertEqual(block["counts"][7], 4)
        self.assertEqual(block["pads"][7], [])
        one = zcd_inspect.inspect_bytes(varied[0])
        pose = one["clips"][0]["anims"][0]
        sentinel = (len(pose["tracks"]) & 0x3FFF) << 2
        self.assertEqual(pose["blocks"][0]["counts"][7], 1)
        self.assertEqual(pose["blocks"][0]["pads"][7], [sentinel, sentinel, sentinel])
        self.assertNotIn(0, pose["blocks"][0]["pads"][7])

    def test_zero_pad_is_rejected(self):
        blob = bytearray(zcd_write.compile_clips("custom@bone", [{
            "name": "idle",
            "fps": 30,
            "frames": 2,
            "tracks": [{"bone": "root", "kind": "boneRotation", "keyframes": [[0, 0, 0, 1]]}],
        }]))
        report = zcd_inspect.inspect_bytes(bytes(blob))
        self.assertTrue(report["valid"], report.get("errors"))
        block = report["clips"][0]["anims"][0]["blocks"][0]
        image_off = 16 + block["offset"] + 0x20
        pos = block["frame_off"] + block["frames"] * block["frame_len"] + 22
        patched = False
        for count in block["counts"]:
            pad = (4 - count % 4) % 4
            if pad:
                struct.pack_into("<H", blob, image_off + pos + count * 2, 0)
                patched = True
                break
            pos += (count + pad) * 2
        self.assertTrue(patched)
        bad = zcd_inspect.inspect_bytes(bytes(blob))
        self.assertFalse(bad["valid"])
        self.assertTrue(any("track_count<<2" in e for e in bad["errors"]))


class BlockTests(unittest.TestCase):
    def test_overlap(self):
        frames = 20
        keys = [[i / (frames - 1), 0, 0] for i in range(frames)]
        blob = zcd_write.compile_clips("multi@block", [{
            "name": "slide",
            "fps": 30,
            "frames": frames,
            "max_block_frames": 8,
            "tracks": [{"bone": "root", "kind": "boneTranslation", "keyframes": keys}],
        }], 1)
        report = zcd_inspect.inspect_bytes(blob)
        self.assertTrue(report["valid"], report.get("errors"))
        anim = report["clips"][0]["anims"][0]
        self.assertGreater(len(anim["blocks"]), 1)
        total = sum(bl["frames"] for bl in anim["blocks"])
        self.assertEqual(total, anim["frames"] + len(anim["blocks"]) - 1)
        # x is the only moving component; kind 4 values overlap by one frame
        xs = []
        for bl in anim["blocks"]:
            chan = next(c for c in bl["channels"] if c["kind"] == 4 and (c["item"] & 3) == 0)
            xs.append(chan["values"])
        for prev, nxt in zip(xs, xs[1:]):
            self.assertLessEqual(abs(prev[-1] - nxt[0]), 1e-6)


class MrfTests(unittest.TestCase):
    def _synth(self, version=19, extra=b"", cut=None):
        node = b"\x16\x00" + bytes(14)
        size_a = 12 + len(node)
        body = struct.pack("<IIII", 0, 1, 0, 1)  # countA, countB, field34, then arrB is missing
        # Rebuild explicitly so arrB has one hash and one signature.
        body = struct.pack("<I", 0)  # countA
        body += struct.pack("<I", 1) + struct.pack("<I", 0xAABBCCDD)  # countB + arrB
        body += struct.pack("<I", 1)  # field34
        body += struct.pack("<I", 1) + struct.pack("<IB", 0x08D17348, 7)  # one sig
        body += bytes([0, 0]) + struct.pack("<II", 0, 0)
        size_a = 12 + (0 + 1) * 4 + len(node)
        hdr = struct.pack("<4s5Iii", b"MoVE", version, 0, 0, 0, 0x1234ABCD, size_a, 0)
        data = hdr + body + node + extra
        if cut is not None:
            data = data[:cut]
        return data

    def test_leftover_zero(self):
        report = mrf_inspect.inspect_bytes(self._synth())
        self.assertTrue(report["valid"], report.get("errors"))
        self.assertEqual(report["version"], 19)
        self.assertEqual(report["leftover"], 0)
        self.assertEqual(report["name_hash"], 0x1234ABCD)
        self.assertEqual(report["countB"], 1)
        self.assertEqual(report["sigs"][0]["type"], 7)
        self.assertGreater(report["node_bytes"], 0)

    def test_scaffold_bridges_smoke_graph_into_anim_graph(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = pathlib.Path(tmp) / "vise_anim_smoke.mrf"
            out = pathlib.Path(tmp) / "vise_anim_smoke.luau"
            import mrf_v19
            mrf_v19.emit_smoke(src)
            report = mrf_inspect.inspect_bytes(src.read_bytes(), "vise_anim_smoke")
            self.assertTrue(report["valid"], report.get("errors"))
            scaffold = report["scaffold"]
            self.assertEqual(scaffold["default"], "static_pose")
            self.assertEqual(scaffold["params"]["wave"]["type"], "trigger")
            self.assertEqual(scaffold["states"]["wave_test"]["clip"]["dict"], "vise_anim_smoke")
            self.assertEqual(scaffold["states"]["wave_test"]["clip"]["name"], "wave_test")
            self.assertEqual(scaffold["transitions"], [
                {"from": "static_pose", "to": "wave_test", "trigger": "wave"},
            ])
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = mrf_inspect.main([str(src), "--emit-luau", str(out), "--dict", "vise_anim_smoke"])
            self.assertEqual(rc, 0)
            text = out.read_text(encoding="utf-8")
            self.assertIn('require("anim_graph")', text)
            self.assertIn('trigger = "wave"', text)
            self.assertIn('name = "wave_test"', text)
            self.assertIn(str(out), buf.getvalue())

    def test_rejects(self):
        good = self._synth()
        self.assertFalse(mrf_inspect.inspect_bytes(b"RSC8" + good[4:])["valid"])
        self.assertFalse(mrf_inspect.inspect_bytes(self._synth(version=18))["valid"])
        self.assertFalse(mrf_inspect.inspect_bytes(self._synth(version=20))["valid"])
        self.assertFalse(mrf_inspect.inspect_bytes(self._synth(cut=10))["valid"])
        self.assertFalse(mrf_inspect.inspect_bytes(self._synth(extra=b"\x00"))["valid"])


class NegativeTests(unittest.TestCase):
    def _good(self):
        return bytearray(zcd_write.compile_clips("custom@bone", [{
            "name": "idle",
            "fps": 30,
            "frames": 2,
            "tracks": [{"bone": "root", "kind": "boneRotation", "keyframes": [[0, 0, 0, 1]]}],
        }]))

    def test_bad_magic_nibble_truncation_pointer_cycle(self):
        bad = self._good()
        bad[0] = 0
        self.assertFalse(zcd_inspect.inspect_bytes(bytes(bad))["valid"])

        nibble = self._good()
        sys_flags = struct.unpack_from("<I", nibble, 8)[0]
        struct.pack_into("<I", nibble, 8, sys_flags & ~0xF)
        report = zcd_inspect.inspect_bytes(bytes(nibble))
        self.assertFalse(report["valid"])
        self.assertTrue(any("nibble" in e for e in report["errors"]))

        self.assertFalse(zcd_inspect.inspect_bytes(bytes(self._good())[:24])["valid"])

        outside = self._good()
        sys_flags = struct.unpack_from("<I", outside, 8)[0]
        sys_size = sys_flags & 0xFFF0
        struct.pack_into("<Q", outside, 16 + 0x48, VBASE + sys_size)
        report = zcd_inspect.inspect_bytes(bytes(outside))
        self.assertFalse(report["valid"])
        self.assertTrue(any("outside" in e for e in report["errors"]))

        cycle = self._good()
        buckets = struct.unpack_from("<Q", cycle, 16 + 0x48)[0]
        bucket_count = struct.unpack_from("<I", cycle, 16 + 0x50)[0]
        node = 0
        for s in range(bucket_count):
            cand = struct.unpack_from("<Q", cycle, 16 + (buckets - VBASE) + s * 8)[0]
            if cand:
                node = cand
                break
        self.assertNotEqual(node, 0)
        struct.pack_into("<Q", cycle, 16 + (node - VBASE) + 0x10, node)
        report = zcd_inspect.inspect_bytes(bytes(cycle))
        self.assertFalse(report["valid"])
        self.assertTrue(any("cyclic" in e for e in report["errors"]))

        no_pagemap = self._good()
        struct.pack_into("<Q", no_pagemap, 16 + 0x08, 0)
        report = zcd_inspect.inspect_bytes(bytes(no_pagemap))
        self.assertFalse(report["valid"])
        self.assertTrue(any("pgBasePageMap" in e for e in report["errors"]))

    def test_empty_clips(self):
        with self.assertRaises(SystemExit):
            zcd_write.compile_clips("custom@bone", [])


if __name__ == "__main__":
    unittest.main()
