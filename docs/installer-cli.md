# VISE Installer, Diagnostics Doctor & Mod Manager CLI (`vise-manage`)

`vise-manage` is a zero-dependency Python 3 CLI (`scripts/vise-manage.py` with thin wrappers `scripts/vise-manage.ps1`, `scripts/vise-manage.sh`, and 1-step Linux installer `scripts/Install-VISE.sh`) for installing VISE, diagnosing runner health and `vise.log`, toggling `.asi`/`.so` plugins and `.luau` scripts, and scaffolding new mods on both **Windows** (`ReVIctory` / `Vesper`) and **Linux** (`PengVIn` / `xmem` / Linux Vesper).

- **Requirements:** Python `3.8+` (standard library only — zero `pip` packages).
- **Safety Guarantees:**
  - Preserves existing `vise.ini` on update unless `--force-config` is passed.
  - Enforces safe `enable_overlay = false` default on new installs (and `--force-config`).
  - Only writes allowlisted VISE runtime files — **never touches user save files** (`data/`, `saves/`, `*.toml`, runner executables).
  - Strictly rejects path traversal (`..`, absolute paths, drive letters, symlinks) across archives, plugins, and scripts.

---

## Quickstart

### Windows (`ReVIctory` / `Vesper`)

```powershell
# Preview installation without modifying any files
.\scripts\vise-manage.ps1 install --target "F:\gta6\ReVIctory-v0.5.0" --bundle .\VISE-Runner-Bundle-0.1.0-windows-x64.zip --dry-run

# Install or update VISE runtime, profiles, plugins, and default vise.ini
.\scripts\vise-manage.ps1 install --target "F:\gta6\ReVIctory-v0.5.0" --bundle .\VISE-Runner-Bundle-0.1.0-windows-x64.zip

# Run read-only health & vise.log diagnostics
.\scripts\vise-manage.ps1 doctor --target "F:\gta6\ReVIctory-v0.5.0"
```

### Linux (`PengVIn` / `xmem` / Linux Vesper)

```bash
# 1-step installer (from an extracted release bundle; auto-detects PengVIn / xmem / Vesper)
./Install-VISE.sh --install ~/Games/PengVIn
./Install-VISE.sh --doctor ~/Games/PengVIn

# Or invoke vise-manage directly from a source checkout
./scripts/vise-manage.sh install --target /opt/xmem --bundle ./VISE-Linux-Runner-Bundle-0.1.0-linux-x64.tar.gz --dry-run
./scripts/vise-manage.sh install --target /opt/xmem --bundle ./VISE-Linux-Runner-Bundle-0.1.0-linux-x64.tar.gz
./scripts/vise-manage.sh doctor --target /opt/xmem

# Launch native ELF runner with LD_PRELOAD (or PengVIn Proton via ./run.sh play 'WINEDLLOVERRIDES=...;xinput1_4=n,b')
LD_PRELOAD=/opt/xmem/libvise_core.so /opt/xmem/xmem --game /path/to/game_scarlett_master.exe
```

> You can also invoke `python scripts/vise-manage.py ...` (Windows) or `python3 scripts/vise-manage.py ...` (Linux) directly.

---

From a freshly extracted Windows or Linux runner bundle, you can validate mods and preview an install without a source checkout. The validator and ABI audit data ship in `tools/`. Use `python3` on Linux.

```text
python tools/vise-manage.py validate scripts/lib/math_helpers.luau --strict --check
python tools/vise-manage.py install --target "<runner_dir>" --dry-run
```

## Commands

### 1. `install` — Install or Update VISE

```text
vise-manage install --target <runner_dir> [--bundle <dir_or_zip_or_tar.gz>] [--platform auto|windows|linux] [--dry-run] [--force-config] [--keep-kerosene-hotkeys] [--json]
```

- `--bundle`: Accepts a release `.zip`, Linux `.tar.gz`, or extracted bundle directory (automatically strips single top-level archive directories). If omitted, the source checkout searches for a local build or archive under `build*/dist/`. The CLI in an extracted release uses its own bundle when both `vise-bundle.json` and `SHA256SUMS.txt` are present. Keep the extracted folder separate from your runner.
- `--platform`: Defaults to `auto` (inferred from target runner files, bundle contents, then host OS).
- With `--target` omitted, the Windows CLI can detect the runner from VODKA's `paths.larpExe` launcher setting or from AmericasLauncher's build folders. Use `--target` with the folder containing `vodka.exe` for a portable VODKA setup or when multiple runners are detected.
- For VODKA, `vise-manage doctor` and the Windows install summary compare the target with the runner folder in `%APPDATA%\app.skuza.vodka\launcher-config.json`. If they differ, update the runner path in VODKA Launcher or close the launcher and rename `%APPDATA%\app.skuza.vodka` to reset its settings. A stale launcher path can launch a different copy of the runner and leave the VISE target without `vise.log`. The checks also flag standalone `bin/ViceHook.dll` and `bin/ViceMenu.asi`. Move any flagged files out of `bin/` before launching with VISE.
- `VIctory-Bogdy-Launcher.exe` is a launcher, not a runner. Discovery reads `%LOCALAPPDATA%\VIctoryBogdy\launcher\config.json` (`selected`) and uses `%LOCALAPPDATA%\VIctoryBogdy\launcher\versions\<selected>\` (`victory-amd.exe`, or another `victory*.exe`).
- Bundled `mods/BogdyMenu.asi` plus `mods/ViceHook.dll` steal F4 and Insert. `vise-manage install --disable-bundled-vicehook` (or `Install-VISE.cmd /install "<runner_dir>" -DisableExternalViceHook`) moves those files, `mods/BogdyMenu/`, and `mods/.victory-launcher-bogdy-menu.txt` into `mods_disabled_external/` before installing VISE's root `ViceHook.dll`. The interactive Windows installer also offers to move the files. A lone `mods/ViceHook.dll` is left in place unless that flag is passed or the launcher marker is present and you accept the move.
- Before clicking **Play**, open the VIctory-Bogdy Launcher's **Mods** tab and toggle **Bogdy Menu** off. When enabled, the launcher re-copies `mods/BogdyMenu.asi` and its own `mods/ViceHook.dll` into the version folder on launch. The installers and `vise-manage doctor` flag the runtime marker or the launcher copy under `%LOCALAPPDATA%\VIctoryBogdy\mods\menu-bogdy`.
- `--dry-run`: Prints planned actions (`CREATE`, `UPDATE`, `KEEP`, `UNCHANGED`) without writing to disk.
- `--force-config`: Overwrites an existing `vise.ini` while keeping `enable_overlay = false`. A `vise.ini` that differs from the new one is first copied to `vise.ini.bak-<YYYYmmdd-HHMMSS>`, and the install summary prints its path (`vise_ini_backup` in `--json`).
- On Windows, when `plugins/Kerosene.asi` or `plugins/Kerosene/settings.ini` is present, install sets Kerosene's extra hotkeys that are still `auto` (`clean_key`, `ghost_key`, `noclip_key`, `first_person_key`, `waypoint_key`, `undo_teleport_key`, `auto_drive_key`, `vehicle_jump_key`, `restore_character_key`, `spooner_key`) to `none`. `menu_key` stays `auto`, and a binding the user already set (for example `F7` or `J`) is left alone. Comments and key order are preserved. If the ASI is present and `settings.ini` is not, install writes a minimal file so the first launch does not bind those keys. `--keep-kerosene-hotkeys` skips the edit. `doctor` warns when those keys are still `auto`, because they resolve to VictoryBogdy and VODKA keys such as F5 (on-foot), F8 (auto-center), and F9 (Bogdy FPS overlay).
- On Windows, an `xinput1_4.dll` or `ViceHook.dll` that VISE did not write (found on a fresh install, or replaced since the last one) is first copied to `<name>.pre-vise.bak`, or `.pre-vise.bak-2` and so on if that name already holds a different file.
- User plugin configs (`plugins/vise-menu-settings.json`, `plugins/vise-mnk.ini`) and community translation overrides under `plugins/locales/` are always preserved across upgrades and uninstalls.
- `packages/` and `packages/.disabled/` are user mod content: this release's `install` and `uninstall` write nothing under `packages/`, and never create, move, or delete a package directory. Package installation is launcher-owned (see below).
- A script you edited since the last install is kept; delete it and reinstall to get the bundled version. A script that differs from the bundle and has no install record (for example after a manual install) is copied to `<name>.pre-vise.bak` and then updated.
- The CLI backs up local builds of the core and plugins before replacing them. A differing binary without an install record or with a changed hash gets a `.pre-vise.bak` copy beside it. Existing backups with different contents are numbered. Unmodified upgrades need no permanent copy.
- A plugin or script in `.disabled/` stays disabled. The CLI updates the disabled copy and places any backup in that same folder.
- Upgrading with the Windows proxy switched off updates `xinput1_4.dll.off` in place. The proxy stays off until you run `toggle --on`. The doctor checks disabled copies against their original manifest entries.
- The CLI installs the UI kit atlas from `scripts/lib/`, UI kit example PNGs, and the GameUI demo images and sound under `scripts/examples/`. Edited pictures get the same protection as edited scripts.

On Windows, `install` and `doctor` read the more recently written record from
`vise-manage` or `Install-VISE.cmd`. The JSON report names it in `manifest.source`.
Keep both records with the runner if you switch installers. The CLI uses the
recorded hashes to preserve edited scripts and recognize unchanged binaries.

#### Bundle integrity and recovery

When a bundle contains `SHA256SUMS.txt`, even a dry run verifies every listed file and requires a checksum for each installable payload. If a check fails, extract a fresh copy from a trusted release. The list detects corrupted or incomplete bundles. It cannot establish who published them. Local builds and older bundles without a list still work.

`doctor` warns when the install manifest is empty, belongs to another platform, has an unknown schema, lacks a valid core record, or contains malformed or duplicate entries. It still checks unambiguous records in a damaged list. The installer uses those records to preserve edited scripts, including Windows filenames whose capitalization changed.

Before applying an upgrade, `vise-manage` saves temporary copies of changed files next to their originals. Allow enough disk space for those copies. Unchanged payloads stay in place. If a write fails or you press Ctrl+C while applying the update, the CLI restores replaced files and removes newly installed files in reverse order. It updates the manifest last. If a restore fails, the error identifies the affected path and any retained `.vise-old-*` copy. Close the runner and restore that copy before trying again. Permanent backups and empty directories may remain after a failed install. A power loss or forced process termination can interrupt recovery.

The standalone Windows `Install-VISE.cmd` also checks the list when copying from a separate extracted bundle. It skips this check for in-place installs where the folder can contain user edits. Automatic rollback across files is specific to `vise-manage`.

#### Packages (`packages/<id>/`) and the Capability Flag

A package is one directory with a `vise.mod.json` manifest (`schema`, `id`, and `entry` required; see [`modding-guide.md`](modding-guide.md#one-folder-packages-packagesid)). VISE only reads `packages/`; it is the user mod root, not an installer-managed runtime path.

**This release:** `vise-manage` and `Install-VISE.cmd` do not install, update, or remove package payloads. Their install allowlists and manifests cover only flat runtime paths (`plugins/*.asi`, `scripts/**`, `profiles/`, `tools/`, root binaries), so `packages/` is outside the installer payload and is left untouched by `install` and `uninstall`. Package installation is launcher-owned for now.

- **Preserve:** an upgrade or uninstall must leave every `packages/<id>/` and `packages/.disabled/<id>/` folder untouched, just as it leaves user scripts and third-party plugins. Neither shipped installer creates, moves, or deletes a package directory.
- **Contract to add package installs:** an installer or launcher that adds package support records each file it owns under its real relative path (`packages/<id>/vise.mod.json`, `packages/<id>/scripts/main.luau`, `packages/<id>/plugins/<name>.asi`, ...) in the per-file install manifest. Its allowlist accepts only `packages/<id>/**` with a strict per-extension allowlist and rejects traversal (`..`), drive letters, absolute paths, and symlinks. An update replaces only unchanged recorded files and backs up a user-edited file like an edited script.
- **Contract for uninstall:** remove only unchanged, recorded package files; never delete an unrecorded package; prune a package directory only when the install emptied it and no unrecorded files remain. The whole folder is the install unit: one record, one version, one delete.
- **Disable:** rename `packages/<id>/` to `packages/.disabled/<id>/`. The `plugins` and `scripts` commands manage flat files only and do not rewrite package contents.

Launchers and installers choose the deploy shape from the installed bundle manifest, not from a version number. A bundle that supports packages lists `"features": ["packages"]` in `vise-bundle.json`:

```json
{
  "schema": "vise.bundle_manifest.v1",
  "version": "0.6.0",
  "features": ["packages"]
}
```

When the field is present and contains `"packages"`, install the mod as `packages/<id>/`. When it is absent or lacks the entry, deploy flat instead: entry `scripts/<id>.luau`, modules `scripts/lib/<id>/**`, assets `scripts/<id>/assets/**`, native `plugins/<id>__<name>.asi`.

The flat fallback is only a relocation, so it is valid only when the bundle ships a flat-compatible variant. A package entry written for packages uses `require("@/core")`, `@/assets/...` paths and `vise.mod`; those do not work after a byte-for-byte copy to the flat layout. An old runtime rejects the `@/` prefix outright, and the current runtime rejects package imports from flat scripts. If the bundle has no flat variant, refuse the install and tell the user to update the VISE bundle (or use a package-capable launcher) instead of half-converting the files. A converted variant must replace package imports with shared `scripts/lib` names, rewrite asset paths to the flat layout, and drop `vise.mod` access.

Unknown `features` entries are ignored, and consumers that do not read the field keep working because it is additive. Old runtimes do not scan `packages/`, so a mistakenly deployed package is inert rather than a half-load.

### `uninstall` — Remove What `install` Wrote

```text
vise-manage uninstall --target <runner_dir> [--dry-run] [--json]
```

- Uses the install record left by `install` or `Install-VISE.cmd`. Without one, nothing is removed.
- Removes only files that are unchanged since install. An edited script, `vise.ini` or plugin is kept, and files VISE never installed (saves, your own mods, logs, user packages under `packages/`) are not touched.
- Where install backed a file up to `<name>.pre-vise.bak`, the newest backup is put back.
- `--dry-run` lists what would be removed, restored and kept without changing anything.

### 2. `doctor` — Comprehensive Runner Diagnostics

```text
vise-manage doctor --target <runner_dir> [--platform auto|windows|linux] [--json]
```

Performs read-only checks on `<runner_dir>`:

1. **Core binaries & compatibility bridge:** Verifies PE64 (`xinput1_4.dll`, `vise_core.dll` + `vise_core_bootstrap`, and `ViceHook.dll` when present or required by a ViceHook `.asi` plugin) on Windows or ELF64 (`libvise_core.so`) on Linux.
2. **Configuration (`vise.ini`):** Validates sections, keys, integer ranges (`tick_hz`, `poll_interval_ms`), `log_level`, booleans, and relative directory paths using the same rules as `core/src/core_config.cpp`.
3. **Profiles:** Validates `profiles/1.0.2.1.json` (`vise.profile.v1` + `hooks.script_tick`) and `profiles/natives.1.0.2.1.json` (`vise.native_map.v1` + entry count).
4. **Plugins (`plugins/` & `plugins/.disabled/`):** Inspects PE64/ELF64 headers, export tables, and PE64 import tables in pure Python to classify native VISE plugins (`vise_plugin_init`), ScriptHook-VI compatibility plugins (`shvi_plugin_load`), and ViceHook compatibility plugins (importing `ViceHook.dll`), and checks community locale JSONs in `plugins/locales/` when present.
5. **Luau scripts (`scripts/` & `scripts/.disabled/`):** Inventories `.luau` scripts, checks the 8-script / 256 KiB watcher limits, and verifies an enabled Luau plugin (`vise-luau.asi` / `libvise-luau.so`) when scripts are active. Doctor follows literal `require()` calls from enabled scripts into `scripts/lib/`, reporting the importing file and line for missing targets, cycles and chains deeper than 16 modules. In JSON, each `broken_requires` entry includes the ordered module names in `chain`. This static check cannot resolve computed names or tell whether a conditional import runs.
6. **Runtime log (`vise.log`):** Extracts matched image base, verified native count, loaded plugins, Luau directory watch state, script-thread inline hook status (`0x03DE2550`), and every `[WARN]`/`[ERROR]` line paired with actionable fixes.

Exits `0` when healthy (or warnings-only) and `1` if any error is detected.

### 3. `plugins` — Manage Native Plugins (`.asi` / `.so`)

```powershell
# List enabled and disabled plugins (with binary format & ABI export check)
.\scripts\vise-manage.ps1 plugins list --target "F:\gta6\ReVIctory-v0.5.0"

# Disable a plugin (moves plugins/hello.asi -> plugins/.disabled/hello.asi)
.\scripts\vise-manage.ps1 plugins disable hello --target "F:\gta6\ReVIctory-v0.5.0"

# Re-enable a plugin (moves plugins/.disabled/hello.asi -> plugins/hello.asi)
.\scripts\vise-manage.ps1 plugins enable hello.asi --target "F:\gta6\ReVIctory-v0.5.0"
```

### 4. `scripts` — Manage Luau Scripts (`.luau`)

```bash
# List active and disabled .luau scripts
./scripts/vise-manage.sh scripts list --target /opt/xmem

# Disable a script (moves scripts/vise_trainer.luau -> scripts/.disabled/vise_trainer.luau)
./scripts/vise-manage.sh scripts disable vise_trainer --target /opt/xmem

# Re-enable a script
./scripts/vise-manage.sh scripts enable vise_trainer --target /opt/xmem
```

### 5. `new-mod` — Scaffold a New Mod

Delegates to `scripts/create-vise-mod.ps1` (Windows) or `scripts/create-vise-mod.sh` (Linux):

```powershell
# Scaffold a C++20, C11, or Luau mod
.\scripts\vise-manage.ps1 new-mod MyCoolMod --template cpp --out .\my-cool-mod --author "YourName"
.\scripts\vise-manage.ps1 new-mod MyHud --template luau --out .\my-hud --author "YourName"
```

Generated C++20 templates reference `<vise_game.hpp>` Wave 2 helpers (`Protagonist`, `Vehicle` Mod Shop, `Fire`, `Audio`, `Object`, `Graphics`), and generated Luau templates use `vise.events`, `vise.storage`, and `vise.input` while passing strict static validation out of the box.

### 6. `lookup` — Offline 1.0.2.1 Terminal Lookup

```text
vise-manage lookup <query> [--kind all|native|vehicle|weapon|explosion|radio|mod] [--limit N] [--repo <path>] [--json]
```

Searches VISE's binary-verified GTA VI `1.0.2.1` datasets completely offline:
- `profiles/natives.1.0.2.1.json` (6,829 natives by name, namespace, or `0x...` hash, enriched with `docs/ragetools-pr-patches.json` ABI notes)
- `docs/re-deep/discovered-unnamed-natives.json` (349 newly discovered unnamed natives with ABI signatures and proof confidence)
- `docs/re-deep/scarlett-1.0.2.1-assets.json` (329 vehicles across 25 classes + Leonida map landmarks)
- `docs/re-deep/explosions-radio-weapons-1.0.2.1.json` (69 `eExplosionTag` entries, 79 `RadioGenre` entries, weapon hashes/groups/enums)
- `docs/re-deep/player-swap-and-mods-1.0.2.1.json` (30 vehicle mod slots/parts + Jason/Lucia `PersChar` hashes)

```powershell
# Look up an explosion tag ID (e.g. EXP_TAG_ROCKET = 38, EXP_TAG_FLASHBANG = 53)
.\scripts\vise-manage.ps1 lookup rocket --kind explosion

# Look up a vehicle mod shop item or Jason/Lucia PersChar hash
.\scripts\vise-manage.ps1 lookup NITROUS_BOOST_BASIC --kind mod
.\scripts\vise-manage.ps1 lookup jason --kind mod

# Look up a native by name or 64-bit hash (including discovered unnamed natives)
.\scripts\vise-manage.ps1 lookup GET_PLAYER_PED --kind native
.\scripts\vise-manage.ps1 lookup 0xF03D6B0B7AB5351B --kind native

# Look up a vehicle MM3_lo64 model hash or RadioGenre entry as JSON
./scripts/vise-manage.sh lookup comet --kind vehicle --json
./scripts/vise-manage.sh lookup hiphop --kind radio --limit 10
```

### 7. `validate` — Static Luau Script Validator

```text
vise-manage validate [paths...] [--strict] [--check] [--repo <path>] [--max-source-bytes <n>] [--json]
```

Delegates to `scripts/validate-luau-scripts.py` to statically verify `.luau` scripts (defaulting to `scripts/`) against `profiles/natives.1.0.2.1.json` and `docs/ragetools-pr-patches.json` (catching unknown native names/hashes, NOOP stubs, crash hazards, `u64` width mismatches, and radian-vs-degree pitfalls):

```powershell
# Validate all scripts in scripts/ in strict CI mode
.\scripts\vise-manage.ps1 validate scripts/ --strict --check

# Validate a single mod script with JSON output
./scripts/vise-manage.sh validate ./my-hud/my_hud.luau --strict --json
```

`--max-source-bytes <n>` is passed on to the validator: give it the `max_source_bytes` value from your `vise.ini` when that differs from the 256 KiB default.

Exits `0` on pass, `1` on validation errors (or warnings under `--strict`), and `2` if a path or validator file is missing.

---

## Automation & GUI Frontend Integration (`--json`)

Pass `--json` to `doctor`, `plugins list`, `scripts list`, `install`, `lookup`, or `validate` for stable machine-readable output:

```powershell
.\scripts\vise-manage.ps1 doctor --target "F:\gta6\ReVIctory-v0.5.0" --json
.\scripts\vise-manage.ps1 plugins list --target "F:\gta6\ReVIctory-v0.5.0" --json
.\scripts\vise-manage.ps1 scripts list --target "F:\gta6\ReVIctory-v0.5.0" --json
.\scripts\vise-manage.ps1 lookup rocket --kind explosion --json
.\scripts\vise-manage.ps1 validate scripts/ --strict --json
```

JSON schemas emitted:
- `vise.doctor.v1` — overall `status` (`healthy` | `warnings` | `unhealthy`), `summary`, `runtime_binaries`, `config`, `profiles`, `plugins`, `scripts`, `log`, and `checks`.
- `vise.plugins.v1` — plugin inventory with `state`, `format`, `valid_binary`, `exports_vise_plugin_init`, `exports_shvi_plugin_load`, `imports_vicehook_dll`, and `compat_layer`.
- `vise.scripts.v1` — script inventory with `state`, `size_bytes`, and `over_size_limit`.
- `vise.install.v1` — planned or applied install actions, `dry_run` flag, `vise_ini_backup` (path or `null`) and `verified_checksums` (number checked or `null` when no list was supplied).
- `vise.lookup.v1` — offline dataset search matches (`results`, `total_matches`, `returned`, `datasets_loaded`) and, when nothing matched, close native names in `suggestions`.
- `vise.luau-validator.v1` — Luau static validation `passed`, `summary`, `files`, and `diagnostics`.

---

## Running the Test Suite

```bash
python scripts/test-vise-manage.py
```

The `unittest` suite runs completely offline in isolated temporary directories and validates PE64/ELF64 export inspection, `install` (dry-run, ZIP, `.tar.gz`, directory, `vise.ini` preservation, save-file safety), `doctor` (healthy, broken config/profiles/plugins, `vise.log` warnings/errors, `--json`), `plugins`/`scripts` enable/disable/list, `new-mod` delegation & strict Luau template validation, `lookup`, `validate`, and path-traversal rejection.
