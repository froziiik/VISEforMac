# `vise-vfs.asi` — Loose-File VFS & Stream Override Loader

`vise-vfs.asi` is VISE's runtime two-layer Virtual Filesystem and streaming loader for offline single-player GTA VI (`1.0.2.1`). It lets modders override game configs, loose assets, and individual RAGE9 streaming files — or register brand-new add-on assets — by dropping loose files into `mods/` and `mods/stream/` next to the runner executable, with **zero `.rpf` copying or static archive patching**.

## Folder Layout

### Layer 1: Virtual Mount Overrides (`mods/<mount>/<subpath>`)

Place loose data/config/archive override files under `mods/<mount>/<subpath>` next to your runner executable (`larp.exe`, `vesper.exe`, `victory.exe`):

| Loose File Path | Overrides RAGE Virtual Path |
| :--- | :--- |
| `mods/common/data/handling.meta` | `common:/data/handling.meta` |
| `mods/common/data/levels/americas/dlclist.xml` | `common:/data/levels/americas/dlclist.xml` |
| `mods/platform/data/events.ymt` | `platform:/data/events.ymt` |
| `mods/update/x64/dlcpacks/...` | `update:/x64/dlcpacks/...` |
| `mods/g/common.rpf` | `g:/common.rpf` |

Lookups are case-insensitive and slash-agnostic (`/` and `\` are equivalent). Files placed directly at `mods/<file>` (such as `mods/README.txt`) are ignored. Symlinks and `..` traversal segments are rejected for safety.

### Layer 2: Single-File Streaming Overrides & Add-Ons (`mods/stream/`)

Drop individual RAGE9 streaming files (`.zft`, `.zdr`, `.ztd`, `.zcd`, `.zdd`, `.zbn`, `.zmap`, `.ztyp`, `.zmt`, etc.) directly into **`mods/stream/`** (nested subfolders are scanned recursively to organize mod packs) — **no `.rpf` copying required**:

| Loose Stream File | Behavior |
| :--- | :--- |
| `mods/stream/<existing_asset>.zdr` / `.ztd` / `.zft` | Replaces the stock streaming asset directly via `RawStreamer` (collection `0`) at mount time or safely before load. |
| `mods/stream/<existing_map>.zmap` / `.zbn` | Replaces a stock map or static bounds resource at archive mount. Install the matching RSC8 resource before starting the runner. |
| `mods/stream/<modpack>/<new_asset>.zdr` | Registers a brand-new add-on streaming asset into its matching RAGE9 streaming module. |
| `mods/stream/<dict>.zcd` | Clip dictionary (ClipStore `0x43`, RSC8 version 65). Header nibbles are checked before RawStreamer bind. |
| `mods/stream/<graph>.mrf` | MoVE animgraph (NetworkDefStore `0x40`, raw magic `MoVE`, version 19). RSC8 wrappers are rejected. |
| `mods/stream/<filter>.zfd` | Frame filter (FrameFilterStore `0x56`, RSC8 version 6). |
| `mods/stream/<matcher>.zmmd` | Motion matcher (MotionMatcherStore `0x66`, RSC8 version 36). |

Map and static bounds replacements take effect at archive mount. Restart after changing them. For the warehouse example and the asset editing workflow, see [Static map entities and collision](../../docs/re/map-entities-and-collision.md).

Documentation and config files inside `mods/stream/` (`README.txt`, `.txt`, `.md`, `.ini`), symlinks, `..` path traversal, and paths exceeding 250 bytes are automatically ignored/rejected. If an existing asset is already loaded in memory when hot-rescanned, `vise-vfs` safely skips it (`SkippedLoaded`) rather than crashing.

## Configuration (`vise-vfs.ini`)

Optional INI placed in the runner directory (or `plugins/vise-vfs.ini`):

```ini
[vfs]
enabled = true
mods_dir = mods
enable_stream_overrides = true
stream_dir = mods/stream
log_redirects = false
log_first_hits = true
allow_rpf_overrides = true
max_files = 65536
```

## In-Game Controls (`vise-menu.asi`)

When `vise-menu.asi` is loaded, `vise-vfs.asi` automatically registers a **VFS Loose-File Loader (`mods/`)** submenu under **Extensions & Custom Menus**:
- **Enable Loose-File Redirection** — toggle Layer 1 `mods/` mount redirection live without restarting
- **Enable Stream Overrides (`mods/stream/`)** — toggle Layer 2 `mods/stream/` streaming interception live
- **Rescan `mods/` & `mods/stream/`** — hot-reload added or removed files in `mods/` and `mods/stream/`
- **Verbose Redirect Logging** — log every redirected file open to `vise.log`
- **Log VFS Status & Hit Stats** — print Layer 1 stats (active mounts, overrides, lookups, hits) and Layer 2 stats (`stream_files`, `mount_intercepts`, `addons`, `late_replacements`, `skipped_loaded`) to `vise.log`

## How It Works (Zero Static Patching)

- **Layer 1 (`fiDevice` VFS):**
  - Validates the GTA VI `1.0.2.1` (`game_scarlett_master.exe`) PE64 image fingerprint, `rage::fiDevice::GetDevice` thunk prologue (`RVA 0x00968480`), and `rage::fiDeviceLocal::sm_Instance` (`RVA 0x078F5EB0`).
  - Pre-indexes `mods/` into an `O(1)` thread-safe hash map so non-overridden files incur zero disk I/O.
  - Clones `fiDeviceLocal`'s 81-slot vtable (`RVA 0x062FDAE0`), overriding the 17 path-taking methods (`OpenEx`, `OpenBulk`, `CreateBulk`, `CreateEx`, `Delete`, `Rename`, `MakeDirectory`, `UnmakeDirectory`, `GetDiskFreeSpace`, `GetFileSize`, `GetFileTime`, `SetFileTime`, `FindFileBeginEx`, `FindFileBegin`, `FixRelativeName`, `GetAttributes`, `SetAttributes`) plus `GetDebugName`, while inheriting all 63 handle/async/DirectStorage methods verbatim.
- **Layer 2 (`RawStreamer` & `strPackfileManager`):**
  - Verifies `RawStreamer::sm_Instance` (`RVA 0x07BC7FC0`, vtable `0x0631CDD0`, collection `0`) and the exact 16-byte position-independent prologue of `strPackfileManager::RegisterStreamingFile` (`RVA 0x0258E220`).
  - Binds each file in `mods/stream/` to `RawStreamer` via `GetEntryIndex` (`+0x2A8`) and indexes it by `(fileTypeId, hash32)` and `(fileTypeId, hash64)` for `O(1)` lookup.
  - Intercepts `.rpf` asset registration at mount time (`fiCollection::GetCollection`, `RVA 0x04EFC9F0`) to swap matching handles to `RawStreamer` collection `0`, and runs a safe main-thread sync pass (`GetStreamingModuleByTypeId` `0x055AEC90`, `MakeStrIndex` `0x04D9EDB0`, `IsLoaded` `0x04E51F40`, `SetObjectHandle` `0x05561790`, `SetResourceFlag` `0x055AEC40`) to register brand-new add-on assets and safely rebind unloaded slots.
  - Requests add-on `.ztyp` resources through the game's permanent MapTypesStore path on the title thread after streaming registration. Look for `[stream:requested_map_types]` in the log.
  - On the first title-thread tick after the stream hook is live, logs one read-only headroom line for the addon pools (`ztyp`, `zft`, `zdr`, `ztd`, `zcd`, `mrf`, `zmap`, `zmt`). Example: `[vise-vfs] streaming pool headroom: ztyp=1192/7500 free, zft=9112/64600 free`. A tracked pool with 64 or fewer free slots is tagged `[LOW]` and the line is a warning. These pools do not grow after startup; the next pop past the last free slot faults.
- Animation loose files (`.zcd`, `.mrf`, `.zfd`, `.zmmd`) are pre-flight checked before `RawStreamer` bind. A `.zcd` clip table is read from the RSC8 system page (virtual base `0x50000000`). A `.mrf` must be a raw MoVE v19 graph: the header, `countA`/`countB` hash arrays, and packed `(hash, type)` signal table have to consume the file exactly. Registered, mount-intercepted, and late-replaced assets are published on the VISE event bus as `vise.vfs.anim_registered` and `vise.vfs.anim_catalog_updated`. A `.mrf` that enters `RegisteredAddon` or `InterceptedAtMount` also emits `vise.vfs.animgraph_registered`. The catalog row is `kind: "network_def"` with `version`, `name_hash`, `signal_count`, `signals` (`hash` + `kind`), and `state_count` when a StateMachine node is present. Other plugins can copy a JSON snapshot through `vise_vfs_get_anim_catalog_v1`.
- Cleanly restores both hooks (`0x00968480` and `0x0258E220`) and drains in-flight calls on `VISE_PLUGIN_SHUTDOWN`.

See [`docs/re-deep/rage9-fidevice-vfs-1.0.2.1.md`](../../docs/re-deep/rage9-fidevice-vfs-1.0.2.1.md) for the complete binary reverse-engineering reference.
