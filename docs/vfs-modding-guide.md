# Runtime Loose-File & Stream Modding Guide (`vise-vfs.asi`)

`vise-vfs.asi` is VISE's runtime two-layer Virtual Filesystem and streaming loader for offline single-player GTA VI (`1.0.2.1`). It lets players and mod authors override data files, replace individual streamed assets, and register brand-new add-on assets directly from a `mods/` folder next to the runner `.exe` — with **zero `.rpf` repacking** and **zero static executable edits**.

---

## Two-Layer Architecture

```text
<runner_dir>/
├── larp.exe / vesper.exe / victory.exe
├── xinput1_4.dll
├── vise_core.dll
├── plugins/
│   └── vise-vfs.asi
└── mods/
    ├── common/                    <-- Layer 1: maps to common:/...
    │   └── data/
    │       └── handling.meta
    ├── platform/                  <-- Layer 1: maps to platform:/...
    │   └── data/
    │       └── events.ymt
    ├── g/                         <-- Layer 1: maps to g:/...
    │   └── ...
    └── stream/                    <-- Layer 2: RAGE9 RawStreamer (RSC8)
        ├── custom_car.zft
        ├── custom_car.ztd
        └── my_ped_pack/           <-- Subfolders supported!
            ├── npc_jacket.zdr
            └── npc_jacket.ztd
```

### Layer 1 — Loose Virtual Mount Overrides (`mods/<mount>/...`)

- **How it works:** Hooks `rage::fiDevice::GetDevice` (`RVA 0x00968480`, 16-byte jump thunk to body `0x00968490`) in memory and clones `rage::fiDeviceLocal::sm_Instance` (`RVA 0x078F5EB0`, 81-slot vtable `0x062FDAE0`).
- **Zero overhead on stock files:** On startup (and hot-rescan), `mods/` is pre-indexed into an `O(1)` thread-safe hash map. Files you have not modded bypass disk I/O completely and load from stock `.rpf` archives as normal.
- **Mount mapping:** The first folder name under `mods/` becomes the RAGE virtual mount name (case-insensitive, `/` and `\` interchangeable):

| Loose File Path | Overrides RAGE Virtual Path |
| :--- | :--- |
| `mods/common/data/handling.meta` | `common:/data/handling.meta` |
| `mods/common/data/levels/americas/dlclist.xml` | `common:/data/levels/americas/dlclist.xml` |
| `mods/platform/data/events.ymt` | `platform:/data/events.ymt` |
| `mods/update/x64/dlcpacks/...` | `update:/x64/dlcpacks/...` |
| `mods/g/common.rpf` | `g:/common.rpf` *(enabled when `allow_rpf_overrides = true`)* |

### Layer 2 — Single-File Streaming Overrides & Add-Ons (`mods/stream/...`)

- **How it works:** Hooks `strPackfileManager::RegisterStreamingFile` (`RVA 0x0258E220`, 16-byte position-independent prologue) and binds loose assets through RAGE9's native `RawStreamer::sm_Instance` (`RVA 0x07BC7FC0`, collection `0`, `RSC8` resource header `0x38435352`).
- **No multi-GB `.rpf` copies:** Drop individual RAGE9 streaming files — `.zft`, `.zdr`, `.ztd`, `.zcd`, `.zdd`, `.zbn`, `.zmap`, `.ztyp`, `.zmt`, etc. — directly into `mods/stream/` (subfolders are scanned recursively so you can organize packs cleanly).
- **Replaces stock assets AND registers brand-new add-ons:**
  - **Stock replacement:** If a file's stem + extension matches an asset inside a stock `.rpf`, `vise-vfs` swaps the packfile handle to `RawStreamer` at mount time (`intercepted_at_mount`) or safely rebinds the streaming slot before it loads (`replaced_late`).
  - **Brand-new add-ons:** If no stock streaming slot exists for that `(fileTypeId, hash)`, `vise-vfs` registers it automatically into the matching RAGE9 streaming module (`registered_addon`). For add-on `.ztyp` resources, it then requests a permanent MapTypesStore reference on the title thread (`requested_map_types`).
  - **Loaded-asset safety guard:** If an asset is already loaded in memory when you hot-rescan mid-session, `vise-vfs` checks `strStreamingInfoManager::IsLoaded` and safely skips it (`skipped_loaded`) rather than mutating a live slot and triggering an engine `int3` crash. Restart the game to swap assets that are already resident in memory.

### Custom Engine & Audio Banks (`.awc` + `.dat151`)

`vise-vfs` streams custom audio banks through the same Layer 2 hook — do not place `.awc` files under Layer 1 (`mods/<mount>/...`):

- **Stock bank override:** Match the lowercase stock stem + extension anywhere under `mods/stream/`, shipping both the wave container (`.awc`) and its Audio GameObject metadata (`.dat151`) together:
  ```text
  mods/stream/engine_banks/adder_engine.awc
  mods/stream/engine_banks/adder_engine.dat151
  ```
  `vise-vfs` intercepts the packfile mount (`intercepted_at_mount`) or safely skips banks that are already resident (`skipped_loaded`, avoiding late `RegisterStreamingFile` `int3` traps).
- **Brand-new add-on bank:** Place new bank stems inside a subfolder whose immediate parent is named `addon` so `vise-vfs` registers them at first mount before stock type files are read:
  ```text
  mods/stream/engine_banks/addon/my_v10.awc
  mods/stream/engine_banks/addon/my_v10.dat151
  ```
  Then load and poll the bank from Luau with `vise.audio.bank_register("my_v10")` / `vise.audio.bank_loaded("my_v10")` (or `require("audio").bank_wait("my_v10", 2000)`), and unload on script exit with `vise.audio.bank_unregister("my_v10")`.
- **Standalone WAV / Ogg Opus engine loops:** If you do not have RSC `.awc`/`.dat151` banks, drop `.wav` or `.opus` loop files under `scripts/` and drive pitch/crossfade directly from engine RPM with `vise.audio.engine_bind(...)` or `require("audio")`.
- Pool headroom diagnostics in `vise.log` include `awc` and `dat151` slots and tag pools with `<= 64` free slots as `[LOW]`.

---

## Installing a Mod in 10 Seconds

1. Open your runner directory (the folder containing `larp.exe`, `vesper.exe`, or `victory.exe` — where `vise_core.dll` and `plugins/vise-vfs.asi` live).
2. Create a `mods/` folder if it does not exist yet.
3. Drop the mod files into the right layer:
   - **Data / `.meta` / `.xml` / `.ymt` mod:** Put it under `mods/<mount>/<subpath>`, for example:
     ```text
     mods/common/data/handling.meta
     ```
   - **Model / Texture / Map streaming mod (`.zft`, `.zdr`, `.ztd`, `.zcd`, `.zdd`, `.zbn`, `.zmap`, `.ztyp`, `.zmt`):** Put it under `mods/stream/` (optionally inside a subfolder named after the mod), for example:
     ```text
     mods/stream/vice_drift_pack/cheetah.zft
     mods/stream/vice_drift_pack/cheetah.ztd
     ```
4. Launch the game normally. No `.rpf` editing, no archive rebuilding, and uninstalling is just deleting the file from `mods/`.

---

## Creating a Mod Pack

You can ship a drag-and-drop mod pack that users simply extract into their runner folder. Combine Layer 1 data files, Layer 2 streaming assets, and even a Luau script in one clean layout:

```text
MyViceCarPack.zip
├── mods/
│   ├── common/
│   │   └── data/
│   │       └── handling.meta          # Layer 1: overrides common:/data/handling.meta
│   └── stream/
│       └── my_vice_car/
│           ├── README.txt             # Safely ignored by StreamIndex
│           ├── my_vice_car.zft        # Layer 2: vehicle fragment
│           ├── my_vice_car.ztd        # Layer 2: texture dictionary
│           └── my_vice_car_hi.zft     # Layer 2: high-LOD fragment
└── scripts/
    └── spawn_my_vice_car.luau         # Optional hot-reloadable Luau helper
```

Keep folder names short and clean so full Windows paths stay well below the 250-byte RAGE local path cap (see [Safety & Path Rules](#safety--path-rules)).

---

## Live Status & Hot-Rescan In-Game (`vise-menu.asi`)

When `vise-menu.asi` is loaded, press **`F4`** (or **`Insert`**) and open:

**`Extensions & Custom Menus` -> `VISE VFS (mods/ & stream/)`**

| Menu Item | Description |
| :--- | :--- |
| **`Enable Loose-File Redirection`** | Toggle Layer 1 (`mods/<mount>/...`) overrides on or off live without restarting. |
| **`Enable Stream Overrides (mods/stream/)`** | Toggle Layer 2 (`mods/stream/`) interception and add-on sync live. |
| **`Rescan mods/ & mods/stream/`** | Atomically re-indexes both `mods/` and `mods/stream/` and triggers a safe main-thread sync pass for newly added stream assets. |
| **`Verbose Redirect Logging`** | Logs every redirected Layer 1 file open and Layer 2 stream event to `vise.log` (useful for debugging which files the game reads). |
| **`Log VFS Status & Hit Stats`** | Writes a complete status line with hook states, mount/file counts, lookup/hit counters, and stream binding counts to `vise.log`. |
| **`L1 Loose: ...`** *(live row)* | Shows Layer 1 hook status (`active` / `deferred` / `failed`), indexed files, mounts, and redirect hits. Press `Enter` to dump full stats to `vise.log`. |
| **`L2 Stream: ...`** *(live row)* | Shows Layer 2 hook status, bound count, failure count, and total stream files. Press `Enter` to dump full stats to `vise.log`. |

---

## Optional Configuration (`vise-vfs.ini`)

`vise-vfs.asi` works with zero configuration. If you want to customize paths, limits, or logging, create `vise-vfs.ini` in your runner directory (or `plugins/vise-vfs.ini`):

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

| Key | Default | Valid Values | Description |
| :--- | :---: | :---: | :--- |
| `enabled` | `true` | bool | Enable or disable Layer 1 (`mods/<mount>/...`) loose-file redirection. |
| `mods_dir` | `mods` | path | Layer 1 root folder (relative to runner directory, or absolute path). |
| `enable_stream_overrides` | `true` | bool | Enable or disable Layer 2 (`mods/stream/`) streaming overrides & add-ons. |
| `stream_dir` | `mods/stream` | path | Layer 2 root folder (relative to runner directory, or absolute path). |
| `log_redirects` | `false` | bool | When `true`, logs every individual redirect and stream bind event to `vise.log`. |
| `log_first_hits` | `true` | bool | Logs the first redirect hit for each overridden path (up to 512 Layer 1 / 1024 Layer 2 unique keys). |
| `allow_rpf_overrides` | `true` | bool | Allows Layer 1 to redirect `.rpf` paths (such as `mods/g/common.rpf`). Set `false` to skip `.rpf` files in `mods/`. |
| `max_files` | `65536` | `16` – `524288` | Maximum indexed files per layer. |

---

## Safety & Path Rules

`vise-vfs.asi` enforces strict path validation during both startup and hot-rescan so malformed folders never crash the game:

- **Ignored documentation & config files:**
  - Inside `mods/stream/`, `.txt`, `.md`, `.ini`, and extensionless `README` files are ignored automatically (counted as `ignored=N` in `vise.log`).
  - Inside Layer 1 (`mods/`), any file dropped directly at the root without a `<mount>/` subfolder (such as `mods/README.txt`) is ignored silently.
- **`mods/stream/` is excluded from Layer 1:** The top-level `mods/stream/` folder is reserved exclusively for Layer 2 (`StreamIndex`) and is skipped during Layer 1 mount scanning so it is never registered as a `stream:/` mount.
- **Symlinks are rejected:** Both scanners detect symbolic links (`is_symlink`), skip them without recursing into symlinked folders, and log a warning in `vise.log`.
- **`..` path traversal & control characters are rejected:** Any path containing `..` segments, ASCII control characters (`< 0x20` or `0x7F`), or invalid colons is rejected.
- **250-byte UTF-8 local path cap:** GTA VI `1.0.2.1`'s `fiDeviceLocal::FixName` copies local paths into a 256-byte stack buffer (255 characters + NUL). Any resolved file path longer than **250 bytes** is skipped with a warning in `vise.log` instead of silently truncating. Keep your runner folder short (for example `D:\GTA6\Larp\bin\`) if you install deeply nested mod packs.
- **Clean hook restoration:** Both inline hooks (`0x00968480` and `0x0258E220`) verify exact 1.0.2.1 prologues before patching in memory and restore their original bytes on shutdown.

---

## Verifying Hooks in `vise.log`

After launching the game, open `vise.log` in your runner folder and look for `[vise-vfs]` entries:

```text
[vise-vfs] initial scan: 2 loose override(s) across 1 mount(s) [common:/] (148 KB)
[vise-vfs] initial stream scan: 4 stream asset(s) (12480 KB, ignored=1)
[vise-vfs] hooked rage::fiDevice::GetDevice (RVA 0x00968480 -> body 0x00968490)
[vise-vfs] [stream] hooked strPackfileManager::RegisterStreamingFile (RVA 0x0258E220); bound 4 stream file(s) (0 failed)
[vise-vfs] registered submenu inside vise-menu Extensions
```

When the game loads your modded files, you will see hit confirmations:

```text
[vise-vfs] redirect common:/data/handling.meta -> D:\GTA6\Larp\bin\mods\common\data\handling.meta
[vise-vfs] [stream:intercepted_at_mount] D:\GTA6\Larp\bin\mods\stream\my_pack\cheetah.zft (...)
[vise-vfs] [stream:registered_addon] D:\GTA6\Larp\bin\mods\stream\my_pack\custom_prop.zdr (...)
```

If a hook reports `deferring fiDevice hook` or `deferring stream hook` on init, that is normal — `vise-vfs` automatically retries every 30 ticks until `game_scarlett_master.exe` (`1.0.2.1`) finishes initializing `fiDeviceLocal` and `RawStreamer`.

For low-level RVA and vtable documentation, see [docs/re-deep/rage9-fidevice-vfs-1.0.2.1.md](re-deep/rage9-fidevice-vfs-1.0.2.1.md).
