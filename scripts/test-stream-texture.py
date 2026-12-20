#!/usr/bin/env python3
"""Unit tests for scripts/stream-texture (pure Python; synthetic pools and PNGs, no game files)."""

from __future__ import annotations

import contextlib
import io
import pathlib
import struct
import sys
import tempfile
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "stream-texture"))

import dgtex  # noqa: E402
import stream_texture  # noqa: E402
import ttpf  # noqa: E402
import zdr_slots  # noqa: E402

try:
    import PIL  # noqa: F401
    HAS_PIL = True
except ImportError:
    HAS_PIL = False
try:
    import numpy  # noqa: F401
    HAS_NUMPY = True
except ImportError:
    HAS_NUMPY = False

KEY_A = dgtex.mm3_64("stock_alpha")
KEY_B = dgtex.mm3_64("stock_beta")
STOCK_KEYS = sorted([KEY_A, KEY_B])


def make_descriptor(width: int, height: int, mips: int, fmt: int, mode: int, base: int) -> bytes:
    a = (width - 1) | ((height - 1) << 14) | (mips << 28)
    b = (fmt << 3) | (1 << 21) | (mode << 23)  # depth 1, 2D, given mode
    c = (base // 4096) & 0x1FFFFF
    return struct.pack("<III", a, b, c) + b"\0\0\0\0"


def chunk_word(file_at: int, virtual_at: int) -> int:
    return (file_at // 256) | ((virtual_at // 4096) << 30)


def write_fake_pool(path: pathlib.Path, records: list[bytes], keys: list[int]) -> None:
    """Write a minimal RDS5/ETPF directory laid out like a stock pool (directory only)."""
    rows = [chunk_word(0, 0), chunk_word(0x1000, 0x1000), chunk_word(0x2000, 0x2000), chunk_word(0x8000, 0x10000)]
    chunk_count = len(rows)
    etpf = (24 + (chunk_count - 1) * 8 + 255) // 256 * 256
    blob = bytearray(max(etpf + 16 + len(records) * 16 + len(keys) * 8, 1024))
    blob[0:4] = b"RDS5"
    struct.pack_into("<I", blob, 4, chunk_count)
    struct.pack_into("<Q", blob, 8, 0x10000)
    for i, word in enumerate(rows):
        struct.pack_into("<Q", blob, 16 + i * 8, word)
    blob[etpf:etpf + 4] = b"ETPF"
    struct.pack_into("<III", blob, etpf + 4, 634, len(keys), 0x100)
    for i, record in enumerate(records):
        blob[etpf + 16 + i * 16:etpf + 32 + i * 16] = record
    keys_at = etpf + 16 + len(records) * 16
    for i, key in enumerate(keys):
        struct.pack_into("<Q", blob, keys_at + i * 8, key)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(blob))


def run_cli(argv: list[str]) -> tuple[int, str]:
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        code = stream_texture.main(argv)
    return code, buf.getvalue()


class FakeDrawable:
    """Enough of zdr.Resource / texture_records for zdr_slots tests: one filled slot."""

    def __init__(self, param: int, key: int, name_hash: int):
        self.sys = bytearray(96)
        self.gfx = bytearray(16)
        asset = 48
        self.recs = {param: asset}
        struct.pack_into("<I", self.sys, asset - 16, 6)
        struct.pack_into("<I", self.sys, asset - 8, name_hash)
        struct.pack_into("<I", self.sys, asset - 4, 0)
        struct.pack_into("<Q", self.sys, asset + 8, key)

    def records(self, _resource, _shader0):
        return self.recs


class TinyPngMixin:
    def write_png(self, directory: pathlib.Path, size: tuple[int, int] = (4, 4)) -> pathlib.Path:
        from PIL import Image
        path = directory / "tex.png"
        Image.new("RGB", size, (200, 40, 60)).save(path)
        return path


class PoolDirectoryTests(unittest.TestCase):
    def test_read_pool_directory_and_list(self):
        with tempfile.TemporaryDirectory() as tmp:
            pool_path = pathlib.Path(tmp) / "data" / "ttdb" / "props" / "ttdb_props_1_3.ttpf"
            records = [
                make_descriptor(4, 4, 1, 72, 4, 0x1000),
                make_descriptor(8, 8, 3, 71, 0, 0x2000),
            ]
            write_fake_pool(pool_path, records, STOCK_KEYS)
            pool = ttpf.read_pool_directory(pool_path)
            self.assertEqual(pool["count"], 2)
            self.assertEqual(pool["keys"], STOCK_KEYS)
            self.assertEqual(pool["record_bytes"], 0x100)
            info = ttpf.descriptor_fields(records[0])
            self.assertEqual((info["width"], info["height"], info["mips"], info["format"], info["mode"]), (4, 4, 1, 72, 4))
            self.assertEqual(ttpf.tile_for_mode(info["mode"]), 4096)
            self.assertEqual(ttpf.tile_for_mode(0), 65536)
            code, out = run_cli(["list", "--pool", str(pool_path)])
            self.assertEqual(code, 0)
            self.assertIn("2 texture(s)", out)
            self.assertIn(f"{STOCK_KEYS[0]:016X} BC1_UNORM_SRGB 4x4 mips 1 mode 4", out)
            code, out = run_cli(["list", "--pool", str(pool_path), "--limit", "1"])
            self.assertEqual(code, 0)
            self.assertEqual(len([line for line in out.splitlines() if line.startswith("    ")]), 1)
            self.assertIn("2 texture(s)", out)

    def test_read_pool_directory_rejects_bad_header(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / "bad.ttpf"
            path.write_bytes(b"NOPE" + bytes(512))
            with self.assertRaises(ValueError):
                ttpf.read_pool_directory(path)

    def test_pool_rel_shard_and_formats(self):
        pool_path = pathlib.Path(r"C:\Games\GTA\data\ttdb\props\ttdb_props_1_3.ttpf")
        self.assertEqual(dgtex.pool_rel_from_path(pool_path), r"data\ttdb\props\ttdb_props_1_3.ttpf")
        self.assertEqual(dgtex.pool_rel_from_path(pool_path, r"data\ttdb\x.ttpf"), r"data\ttdb\x.ttpf")
        with self.assertRaises(ValueError):
            dgtex.pool_rel_from_path(pathlib.Path(r"C:\Games\GTA\weapons\ttdb_weapons.ttpf"))
        with self.assertRaises(ValueError):
            dgtex.pool_rel_from_path(pool_path, r"..\..\Windows\system32\x.ttpf")
        self.assertEqual(dgtex.shard_of(r"data\ttdb\props\ttdb_props_1_3.ttpf"), (1, 3))
        self.assertIsNone(dgtex.shard_of(r"data\ttdb\weapons\ttdb_weapons.ttpf"))
        self.assertEqual(ttpf.format_name(78), "BC3_UNORM_SRGB")

    def test_find_reports_pool_and_shape(self):
        with tempfile.TemporaryDirectory() as tmp:
            game = pathlib.Path(tmp)
            pool_path = game / "data" / "ttdb" / "props" / "ttdb_props_1_3.ttpf"
            records = [make_descriptor(4, 4, 1, 72, 4, 0x1000), make_descriptor(8, 8, 3, 71, 0, 0x2000)]
            write_fake_pool(pool_path, records, STOCK_KEYS)
            code, out = run_cli(["find", "--game", str(game), "--key", f"0x{STOCK_KEYS[1]:016X}"])
            self.assertEqual(code, 0)
            self.assertIn(r"data\ttdb\props\ttdb_props_1_3.ttpf: index 1 BC1_UNORM 8x8 mips 3 mode 0", out)
            code, out = run_cli(["find", "--game", str(game), "--key", "stock_alpha"])
            self.assertEqual(code, 0)
            self.assertIn("BC1_UNORM_SRGB 4x4", out)
            with self.assertRaises(SystemExit) as ctx:
                run_cli(["find", "--game", str(game), "--key", "0x1234"])
            self.assertIn("was not found", str(ctx.exception))

    def test_allocate_add_name_sorts_and_follows_shard(self):
        pool = {"keys": [1, 2], "index_of": {1: 0, 2: 1}}
        name, key, name_hash = dgtex.allocate_add_name("my_texture", pool, r"data\ttdb\props\p_1_3.ttpf")
        self.assertGreater(key, 2)
        self.assertEqual((key & 3), 1)
        self.assertEqual(key, dgtex.mm3_64(name))
        self.assertEqual(name_hash, dgtex.joaat(name))
        self.assertTrue(name == "my_texture" or name.startswith("my_texture_"))
        # A pool whose last key is the base name's own key forces a _N suffix.
        base_key = dgtex.mm3_64("base_name")
        pool = {"keys": [1, base_key], "index_of": {1: 0, base_key: 1}}
        name, key, _ = dgtex.allocate_add_name("base_name", pool, r"data\ttdb\weapons\ttdb_weapons.ttpf")
        self.assertNotEqual(name, "base_name")
        self.assertGreater(key, base_key)


@unittest.skipUnless(HAS_PIL, "Pillow is required to encode PNGs")
class AddReplaceTests(TinyPngMixin, unittest.TestCase):
    def _pool(self, tmp: str, fmt: int = 72):
        pool_path = pathlib.Path(tmp) / "data" / "ttdb" / "props" / "ttdb_props_1_3.ttpf"
        records = [make_descriptor(4, 4, 1, fmt, 4, 0x1000), make_descriptor(4, 4, 1, fmt, 4, 0x1000)]
        write_fake_pool(pool_path, records, STOCK_KEYS)
        return pool_path

    def test_add_writes_dgtex_that_parses_back(self):
        with tempfile.TemporaryDirectory() as tmp:
            pool_path = self._pool(tmp)
            png = self.write_png(pathlib.Path(tmp))
            out = pathlib.Path(tmp) / "mods" / "textures" / "my_tex.dgtex"
            code, text = run_cli([
                "add", "--pool", str(pool_path), "--template", f"0x{STOCK_KEYS[0]:016X}",
                "--png", str(png), "--name", "my_tex", "--out", str(out),
            ])
            self.assertEqual(code, 0)
            self.assertIn("added texture 'my_tex", text)
            parsed = dgtex.read_dgtex(out)
            self.assertEqual(parsed["action"], dgtex.ADD)
            self.assertEqual(parsed["align"], 4096)
            self.assertEqual(parsed["pool_rel"], r"data\ttdb\props\ttdb_props_1_3.ttpf")
            self.assertGreater(parsed["key"], STOCK_KEYS[-1])
            self.assertEqual(parsed["key"] & 3, 1)  # sharded pool rule
            self.assertEqual(parsed["pieces"], [4096])
            self.assertEqual(len(parsed["data"]), 4096)
            # Record template keeps the stock shape with its address word cleared.
            template = make_descriptor(4, 4, 1, 72, 4, 0x1000)
            self.assertEqual(parsed["record"][:8], template[:8])
            self.assertEqual(parsed["record"][8:12], b"\0\0\0\0")  # base address word cleared

    def test_add_template_by_name(self):
        with tempfile.TemporaryDirectory() as tmp:
            pool_path = self._pool(tmp)
            png = self.write_png(pathlib.Path(tmp))
            out = pathlib.Path(tmp) / "by_name.dgtex"
            run_cli(["add", "--pool", str(pool_path), "--template", "stock_alpha", "--png", str(png),
                     "--name", "by_name", "--out", str(out)])
            parsed = dgtex.read_dgtex(out)
            self.assertEqual(parsed["record"][:8], make_descriptor(4, 4, 1, 72, 4, 0x1000)[:8])

    @unittest.skipUnless(HAS_NUMPY, "NumPy is required for BC7 encoding")
    def test_add_bc7_template_and_resize(self):
        with tempfile.TemporaryDirectory() as tmp:
            pool_path = self._pool(tmp, fmt=98)
            png = self.write_png(pathlib.Path(tmp), (8, 8))
            out = pathlib.Path(tmp) / "bc7.dgtex"
            code, text = run_cli([
                "add", "--pool", str(pool_path), "--template", f"0x{STOCK_KEYS[1]:016X}",
                "--png", str(png), "--name", "bc7_tex", "--normal-map", "--out", str(out),
            ])
            self.assertEqual(code, 0)
            self.assertIn("4x4 BC7_UNORM mips 1 mode 4", text)
            parsed = dgtex.read_dgtex(out)
            self.assertEqual(len(parsed["data"]), 4096)
            self.assertEqual(parsed["pieces"], [4096])

    def test_replace_by_key_and_name(self):
        with tempfile.TemporaryDirectory() as tmp:
            pool_path = self._pool(tmp)
            png = self.write_png(pathlib.Path(tmp))
            out = pathlib.Path(tmp) / "rep_key.dgtex"
            code, text = run_cli([
                "replace", "--pool", str(pool_path), "--key", f"{STOCK_KEYS[0]:X}",
                "--png", str(png), "--out", str(out),
            ])
            self.assertEqual(code, 0)
            self.assertIn("replacing texture", text)
            parsed = dgtex.read_dgtex(out)
            self.assertEqual(parsed["action"], dgtex.REPLACE)
            self.assertEqual(parsed["key"], STOCK_KEYS[0])
            self.assertEqual(len(parsed["data"]), 4096)

            out_name = pathlib.Path(tmp) / "rep_name.dgtex"
            # Rename the stock key list so --name resolves a known key in this pool.
            keys = sorted([dgtex.mm3_64("stock_alpha"), dgtex.mm3_64("other")])
            write_fake_pool(pool_path, [make_descriptor(4, 4, 1, 72, 4, 0x1000)] * 2, keys)
            code, _ = run_cli([
                "replace", "--pool", str(pool_path), "--name", "stock_alpha",
                "--png", str(png), "--out", str(out_name),
            ])
            self.assertEqual(code, 0)
            self.assertEqual(dgtex.read_dgtex(out_name)["key"], dgtex.mm3_64("stock_alpha"))

    def test_add_errors_are_clean(self):
        with tempfile.TemporaryDirectory() as tmp:
            pool_path = self._pool(tmp)
            png = self.write_png(pathlib.Path(tmp))
            with self.assertRaises(SystemExit) as ctx:
                run_cli(["add", "--pool", str(pool_path), "--template", "0x1234", "--png", str(png),
                         "--name", "x", "--out", str(pathlib.Path(tmp) / "x.dgtex")])
            self.assertIn("is not in this pool", str(ctx.exception))
            with self.assertRaises(SystemExit) as ctx:
                run_cli(["replace", "--pool", str(pool_path), "--key", "0x1234", "--png", str(png),
                         "--out", str(pathlib.Path(tmp) / "y.dgtex")])
            self.assertIn("use 'add'", str(ctx.exception))


class ZdrSlotTests(unittest.TestCase):
    def test_resolve_slot(self):
        self.assertEqual(zdr_slots.resolve_slot("DiffuseTex"), 0xC8E8C282)
        self.assertEqual(zdr_slots.resolve_slot("bumptex"), 0x1E77BF4C)
        self.assertEqual(zdr_slots.resolve_slot("0xdeadbeef"), 0xDEADBEEF)
        with self.assertRaises(ValueError):
            zdr_slots.resolve_slot("NotASlot")

    def test_read_and_patch_slots(self):
        fake = FakeDrawable(0xC8E8C282, key=0x1111, name_hash=0x2222)
        with mock.patch.object(zdr_slots, "_shader0_records", return_value=(fake, fake.recs)):
            slots = zdr_slots.read_slots(b"\0" * 16)
        self.assertEqual(len(slots), 1)
        self.assertEqual(slots[0]["param"], 0xC8E8C282)
        self.assertEqual(slots[0]["name"], "DiffuseTex")
        self.assertEqual(slots[0]["key"], 0x1111)
        self.assertEqual(slots[0]["name_hash"], 0x2222)

        fake = FakeDrawable(0xC8E8C282, key=0x1111, name_hash=0x2222)
        with mock.patch.object(zdr_slots, "_shader0_records", return_value=(fake, fake.recs)):
            patched = zdr_slots.patch_slots(b"\0" * 16, {0xC8E8C282: (0xFFEEDDCCBBAA9988, 0x11223344)})
            self.assertTrue(patched.startswith(b"\0" * 16))
            slots = zdr_slots.read_slots(patched)
        self.assertEqual((slots[0]["key"], slots[0]["name_hash"]), (0xFFEEDDCCBBAA9988, 0x11223344))
        self.assertEqual(struct.unpack_from("<Q", patched, 16 + 48 + 8)[0], 0xFFEEDDCCBBAA9988)

    def test_slot_cli_edits_in_place_and_out(self):
        with tempfile.TemporaryDirectory() as tmp:
            zdr_path = pathlib.Path(tmp) / "model.zdr"
            zdr_path.write_bytes(b"\x01" * 16 + b"\x02" * 96)
            fake = FakeDrawable(0xC8E8C282, key=0x1, name_hash=0x2)
            with mock.patch.object(zdr_slots, "_shader0_records", return_value=(fake, fake.recs)):
                code, out = run_cli(["slots", str(zdr_path)])
                self.assertEqual(code, 0)
                self.assertIn("DiffuseTex", out)
                code, out = run_cli(["slot", str(zdr_path), "--slot", "DiffuseTex", "--texture", "my_tex"])
                self.assertEqual(code, 0)
                self.assertIn(f"0x{dgtex.mm3_64('my_tex'):016X}", out)
                out_path = pathlib.Path(tmp) / "patched.zdr"
                code, _ = run_cli(["slot", str(zdr_path), "--slot", "DiffuseTex", "--texture", "other",
                                   "--out", str(out_path)])
                self.assertEqual(code, 0)
                self.assertTrue(out_path.is_file())
            # The patch really wrote the new key/hash into the resource bytes (header 16 + asset 48).
            written = zdr_path.read_bytes()
            self.assertEqual(struct.unpack_from("<Q", written, 16 + 56)[0], dgtex.mm3_64("my_tex"))
            self.assertEqual(struct.unpack_from("<I", written, 16 + 40)[0], dgtex.joaat("my_tex"))


class LayoutTests(unittest.TestCase):
    """1024² BC1 mode 4 is the chain that draws grey past ~1 m.

    The game reads bytes 12288-45056 (the 256px mip, 32768 bytes) up close and
    bytes 0-12288 (the 128px mip plus the mip tail) past that. Those offsets are
    the Gfx10 4 KiB layout; the grey is the cutout's empty black texels getting
    into every BC block once the mip is 128px or smaller.
    """

    def test_mode4_bc1_offsets_match_the_reads(self):
        layout = ttpf.Layout(1024, 1024, 9, 72, ttpf.tile_for_mode(4))
        self.assertEqual(layout.tile, 4096)
        self.assertEqual(layout.size, 700416)
        self.assertEqual(layout.tail, 4)
        by_size = {level.across * 4: level for level in layout.levels}
        self.assertEqual(by_size[256].offset, 12288)
        self.assertEqual(by_size[256].region, 32768)
        self.assertFalse(by_size[256].tail)
        self.assertEqual(by_size[128].offset, 4096)
        self.assertEqual(by_size[128].region, 8192)
        self.assertFalse(by_size[128].tail)
        self.assertTrue(all(level.tail and level.offset == 0 for level in layout.levels[4:]))
        # 128px fills its two tiles exactly; the tail shares the first tile
        # without two levels claiming the same element.
        self.assertEqual(_unique_addresses(layout, 3), 1024)
        self.assertEqual(_tail_overlaps(layout), 0)

    def test_mode4_bc7_and_64k_keep_the_same_tail_rule(self):
        bc7 = ttpf.Layout(1024, 1024, 9, 99, 4096)
        # 16-byte blocks: the tail starts once the mip is 32px, and the 64px
        # level is still its own tile. Same size rule as BC1, different element.
        self.assertEqual(bc7.tail, 5)
        self.assertEqual(bc7.levels[4].offset, 4096)
        self.assertEqual(bc7.levels[4].region, 4096)
        self.assertTrue(bc7.levels[5].tail)
        self.assertEqual(_tail_overlaps(bc7), 0)
        wide = ttpf.Layout(512, 512, 8, 72, 65536)
        self.assertEqual(wide.tile, 65536)
        self.assertGreater(wide.tail, 0)
        self.assertEqual(_tail_overlaps(wide), 0)
        self.assertEqual(_unique_addresses(wide, wide.tail - 1), wide.levels[wide.tail - 1].across * wide.levels[wide.tail - 1].down)

    def test_tiled_128_and_tail_roundtrip(self):
        layout = ttpf.Layout(1024, 1024, 9, 72, 4096)
        levels = []
        for level in layout.levels:
            block = bytearray()
            for y in range(level.down):
                for x in range(level.across):
                    block += bytes((x & 255, y & 255, (x * 3 + y) & 255)) + b"\x11\x22\x33\x44\x55"
            levels.append(bytes(block))
        tiled = layout.tiled(levels)
        self.assertEqual(len(tiled), 700416)
        for index in (3, 4, 8):  # 128px, first tail mip, 1px tail mip
            self.assertEqual(_detile_level(layout, tiled, index), levels[index])

    @unittest.skipUnless(HAS_PIL, "Pillow is not installed")
    def test_cutout_small_mips_keep_the_drawn_colour(self):
        from PIL import Image
        image = Image.new("RGBA", (256, 256), (0, 0, 0, 0))
        draw = image.load()
        for y in range(96, 160):
            for x in range(96, 160):
                draw[x, y] = (210, 30, 40, 255)
        levels = ttpf._mip_chain(image, 4)  # 256, 128, 64, 32
        # The 256px level is the one that already draws correctly: leave it.
        self.assertEqual(levels[0].getpixel((0, 0))[0], 0)
        small = levels[2]  # 64px
        # A texel that fell in the hole next to the square must not be black.
        hole = small.getpixel((8, 16))
        self.assertGreater(hole[0], 150)
        self.assertLess(hole[1], 80)
        # Alpha of the hole stays empty; only the colour was filled.
        self.assertEqual(hole[3], 0)
        opaque = Image.new("RGB", (64, 64), (20, 180, 30))
        plain = ttpf._mip_chain(opaque, 3)
        self.assertEqual(plain[0].getpixel((0, 0))[:3], (20, 180, 30))
        self.assertEqual(plain[2].size, (16, 16))


def _address(layout, level, x, y):
    pattern = ttpf.PATTERNS_4K if layout.tile == 4096 else ttpf.PATTERNS_64K
    pat = pattern[layout.element.bit_length() - 1]
    if level.tail:
        return ttpf._part(pat, x + level.tile_x, True) | ttpf._part(pat, y + level.tile_y, False)
    tiles_across = level.stored_across // layout.tile_across
    tile = (y // layout.tile_down) * tiles_across + x // layout.tile_across
    return level.offset + tile * layout.tile + (ttpf._part(pat, x, True) | ttpf._part(pat, y, False))


def _unique_addresses(layout, index):
    level = layout.levels[index]
    return len({_address(layout, level, x, y) for y in range(level.down) for x in range(level.across)})


def _tail_overlaps(layout):
    seen = {}
    for level in layout.levels:
        if not level.tail:
            continue
        for y in range(level.down):
            for x in range(level.across):
                seen.setdefault(_address(layout, level, x, y), 0)
                seen[_address(layout, level, x, y)] += 1
    return sum(1 for n in seen.values() if n > 1)


def _detile_level(layout, tiled, index):
    level = layout.levels[index]
    element = layout.element
    out = bytearray(level.across * level.down * element)
    src = 0
    for y in range(level.down):
        for x in range(level.across):
            at = _address(layout, level, x, y)
            out[src:src + element] = tiled[at:at + element]
            src += element
    return bytes(out)


if __name__ == "__main__":
    unittest.main()
