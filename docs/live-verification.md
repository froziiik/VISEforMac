# VISE `v0.6.0` Live-Game Verification Matrix

This matrix records live-game and runtime compatibility verification for **VISE `v0.6.0`** targeting offline single-player **GTA VI `1.0.2.1`** (`game_scarlett_master.exe`, image base `0x140000000`, script-thread detour RVA `0x03DE2550`).

> [!NOTE]
> VISE never patches `game_scarlett_master.exe` on disk and ships no game binaries, assets, or compatibility runners. All verification entries below reflect live runtime attach and clean-room automated regression coverage.

---

## 1. Runner Compatibility Matrix (`1.0.2.1`)

### Windows x64 (`xinput1_4.dll` proxy -> `vise_core.dll`)

| Runner | Attach Path | Target Match & 6,829 Natives | Script Thread (`0x03DE2550`) | DX12 Overlay & `vise-menu.asi` | Notes |
| :--- | :--- | :---: | :---: | :---: | :--- |
| **CNF-Larp** | `bin\xinput1_4.dll` | Verified | Verified | Verified | Auto-detected by `Install-VISE.cmd` and `vise-manage`; shared `SDL3.dll` DualSense attach supported |
| **Larp** | `bin\xinput1_4.dll` | Verified | Verified | Verified | Standard `larp.exe` layout; `vise-mnk.asi` auto-standby engages when native M&K or hardware pad is active |
| **LarpCity** | `Larp\bin\xinput1_4.dll` | Verified | Verified | Verified | Non-zero Scarlett TLS slot scan (`0..127`) verified for `VISE::_CREATE_PED`; shared `SDL3.dll` DualSense input |
| **LARPSLOP** | `LARPSLOP\xinput1_4.dll` | Verified | Verified | Verified | Direct folder detection beside `larp.exe`; full plugin & Luau hot-reload support |
| **ReVIctory** | `<runner>\xinput1_4.dll` | Verified | Verified | Verified | Primary Windows reference runner; full C ABI `1.7`, `vise-vfs`, `vise-console`, and `vise-menu` coverage |
| **Vesper** | `vesper\xinput1_4.dll` | Verified | Verified | Verified | Full `VirtualQuery` PE64 matching, script-thread ticks, and DX12/D3D11 overlay support |
| **VIctory** | `<runner>\xinput1_4.dll` | Verified | Verified | Verified | Verified with `stage-victory-test.ps1` and drop-in runner bundle; `xinput1_4.dll` backup/rollback clean |
| **Vodka** | `<vodka>\xinput1_4.dll` | Verified | Verified | Verified | Auto-detected via VODKA Launcher (`launcher-config.json`); ReShade/HDR/per-instance DXGI wrapper self-healing; `vise-mnk` auto-standby |

### Linux x86_64 (`LD_PRELOAD=libvise_core.so` & Proton/Wine)

| Runner | Attach Path | Target Match & Natives | Script Thread (`0x03DE2550`) | Plugins & Luau | Notes |
| :--- | :--- | :---: | :---: | :---: | :--- |
| **PengVIn** | `Install-VISE.sh` -> `./run.sh play 'WINEDLLOVERRIDES=...;xinput1_4=n,b'` *(Proton)* or `LD_PRELOAD="$PWD/libvise_core.so" ./pengvin` *(native ELF)* | Supported | Supported | Proton: `.asi` + DX12 overlay; Native: `.so` + `libvise-luau.so` | Auto-detected by `Install-VISE.sh` and `vise-manage` (`PENGVIN_DIR`, `~/Games/PengVIn`, `target/x86_64-pc-windows-msvc/release`, `bin/`); see [Linux Runner Guide](linux-runner-guide.md#pengvin-linux) |
| **xmem** | `LD_PRELOAD="$PWD/libvise_core.so" ./xmem` | Verified | Verified | `plugins/*.so`, `libvise-luau.so` | `/proc/self/maps` executable PE64 scan, `.pdata` enumeration, `ms_abi` + 128B AVX2 bridge, W^X `mmap` detour, POSIX signal guard with `dladdr` telemetry; see [Linux Runner Guide](linux-runner-guide.md) |

---

## 2. Verified Live-Game Features (`v0.6.0`)

| Subsystem | Status | Verified Behavior & Technical Scope | Reference |
| :--- | :---: | :--- | :--- |
| **1.0.2.1 Native Catalog** | **6,829 / 6,829 Verified** | `.pdata`-bounded handler verification across all 58 namespaces (`skipped=0`), 128B AVX2 return buffer, 1,051 audited `ragetools` ABI diffs, and 648 binary-proven unnamed native discoveries | [natives-verified-1.0.2.1.md](natives-verified-1.0.2.1.md) |
| **C11 / C++20 SDK (`ABI 1.7`)** | **Verified** | Strictly append-only `ABI 1.0 -> 1.7`: live host log ring buffer (`read_log` / `"log_read"`, `ABI 1.7`), native game function hooking (`register_hook` / `unregister_hook` with auto x64 trampoline, RIP-relative rewriting, thread suspension & unload cleanup), native pause-menu callbacks (`ABI 1.5`), cooperative fibers / 2D HUD draw / keyboard callbacks (`ABI 1.4`), C++ <-> Luau JSON event bus (`ABI 1.3`), `vise_menu_ext_v1` (`ABI 1.2`), and direct `vise_core_get_gameui_api` C table | [abi.md](abi.md), [hooks.md](hooks.md) |
| **Native Console & Live Tracer** | **Verified** | In-game `~` Native Console (`vise-console.asi`) with live color-coded `vise.log` streaming (`ABI 1.7`), Tab-autocomplete across all 6,829 natives, live `me`/`veh`/`pos`/`$last` variables, typed arg marshaling, and fault-guarded memory `peek`; zero-overhead-when-disabled Live Native Call Tracer (`[tracer]` in `vise.ini`) with `unnamed_only` filtering, allowlist/blocklist, throttling, and `.log`/`.jsonl` dumps | [native-console.md](native-console.md), [native-tracer.md](native-tracer.md) |
| **DX12 Overlay + ReShade / HDR / AMD FSR FG Fix** | **Verified** | Hooks `IDXGISwapChain1::Present1` and `IDXGISwapChain3::ResizeBuffers1`, normalizes `_TYPELESS` RTV/PSO formats (`R16G16B16A16_FLOAT` / `R10G10B10A2_UNORM`) for **ReShade 6.8+ / RenoDX HDR / OptiScaler / Streamline**, preserves ImGui's font SRV slot across custom font rebuilds, and decouples an 8-slot DX12 frame ring to eliminate overlay flicker under deep present queues such as **AMD FSR Frame Generation** | [architecture.md](architecture.md) |
| **ViceHook `0.10.1` & Kerosene Compatibility** | **Verified** | Clean-room MIT `ViceHook.dll` with **77 exports** (63 ViceHook `0.10.1` SDK names + `scriptRegisterAdditionalThread` + eight overlay extensions + 5 VISE host bindings, prior ordinals 1–62 preserved, `getHookVersion` = `0x000A01`), real DX12 GPU textures (`createTexture`/`drawImage`), ViceHook overlay painting, live handle polling, multi-monitor `gameInView()`, `ViceHook.ini` (`reload_key=145`) co-install with Kerosene (`F4`) + VISE Menu (`Insert`), automatic external `ViceHook.dll` coexistence, and built-in ScriptHook-VI (`ABI 1.0–1.14`) loader | [compat-layer.md](compat-layer.md), [migrating-to-vise.md](migrating-to-vise.md) |
| **PlayStation DualSense / DualShock (`SDL3`)** | **Verified** | Dynamic `GetModuleHandleW`-first `SDL3.dll` attachment (shares the runner's live SDL3 instance with zero static `SDL3.dll` import), native PlayStation prompts & `L1 + D-Pad Right` menu open, `PAD::DISABLE_CONTROL_ACTION` pass-through blocking while `vise-menu` is open, Free-Cam flight, and Luau PlayStation button aliases (`vise.input.pad_type()`, `vise.input.pad_name()`, `vise.input.pad_backend()`) | [getting-started.md](getting-started.md) |
| **My Garage (`vise-menu.asi`)** | **Verified** | Persistent vehicle preset store saving and restoring model hash, 4 paint shop hashes (primary/secondary/pearlescent/tertiary), plate text/type/style, up to 256 installed mod items, up to 64 light groups, handling/stance tuning, dirt, and health; delayed preset application avoids `SET_VEHICLE_FIXED` reset conflicts | [getting-started.md](getting-started.md) |
| **Saved Prop Sets (`vise-menu.asi`)** | **Verified** | Persistent multi-prop placement sets storing anchor, heading, and per-prop model hash, relative position/rotation, and frozen/dynamic/collision flags with paced playback and cancellation | [getting-started.md](getting-started.md) |
| **Story Flow (`220` Named Missions / `266` Nodes)** | **Verified** | Full 1.0.2.1 story graph (`266` nodes: `220` named missions across Chapters 1–5 + `46` hash-only nodes) plus `105` Script Stage Catalog records; accessible in `vise-menu` (`World & Time > Mission Replay / Stage Launcher`), C++ (`<vise_story.hpp>`), Luau (`vise.story.list_missions()`, `vise.story.run_flow()`, `vise.story.flow_status()`, `vise.story.is_mission_active()`), and built-in natives `VISE::_FLOW_RUN`, `VISE::_FLOW_STATUS`, `VISE::_IS_MISSION_ACTIVE`, `VISE::_FLOW_IS_RUNNING`, `VISE::_FLOW_ACTIVE_COUNT`, `VISE::_FLOW_ACTIVE_NODE`, `VISE::_FLOW_REFRESH`, and `VISE::_FLOW_PASS_NODE` with free-roam and 30 s teardown cooldown guards | [story-flow.md](story-flow.md) |
| **Save Protection & Story-Save Blobs** | **Verified** | Default-on `Save Protection` in `vise-menu` keeps an on-screen disguise banner while morphed into an NPC ped, blocks new model swaps during detected saves, and flags observed save submissions; `save_blob` prefers `GetModuleHandleA("xgameruntime.dll")` before `LoadLibraryExA`, waits for late runner IAT binding, and supports `enable_save_blob = false` in `vise.ini` for runners whose save subsystem rejects external runtime hooks | [story-flow.md](story-flow.md), [luau-cookbook.md](luau-cookbook.md) |
| **Early Runtime VFS & Streaming (`vise-vfs.asi`)** | **Verified** | Early-attached Layer 1 `mods/<mount>/<path>` (`fiDevice`) mount redirection + Layer 2 `mods/stream/` single-file RAGE9 streaming overrides and startup `addon/` `.zdr` model registration with zero `.rpf` repacking; `ReadableRegions` cache eliminates multi-minute `VirtualQuery` black-screen startup stalls when `mods/stream/` is populated | [vfs-modding-guide.md](vfs-modding-guide.md) |
| **PC Mouse & Keyboard (`vise-mnk.asi`)** | **Verified** | Dual `SDL3.dll` + `xinput1_4.dll` virtual gamepad bridges, `F2` Mouse Look Lock, `X` QTE fix, live in-menu sensitivity/deadzone tuning (`plugins/vise-mnk.ini`), and automatic standby on native-M&K runners and connected hardware controllers | [mnk-controls.md](mnk-controls.md) |

---

## 3. Verifying Your Local Install

1. Launch your runner once and open `vise.log` next to the runner executable (or run `vise-manage doctor --target "<runner_dir>"`).
2. Confirm these log milestones:
   - `matched target image: build='1.0.2.1'`
   - `verified 6829/6829` native handlers (`skipped=0`)
   - `loaded plugin 'vise-menu.asi'` (when trainer is installed) and `loaded plugin 'vise-luau.asi'` / `'libvise-luau.so'`
3. Confirm in-game:
   - Press `Insert` *(fresh installs)* or `F4` *(preserved on upgrades)* — or `LB / L1 + D-Pad Right` / `RB + D-Pad Left` on controller — to open **VISE Menu** (`402` vehicle spawn presets across 25 classes, `117` verified weapons across 10 categories, `266` Story Flow nodes / `220` named missions, **My Garage**, **Saved Prop Sets**, **Training & Fitness**, **17 Sandbox Toys**, and **Save Protection**).
   - If a runner's save subsystem conflicts with `xgameruntime.dll` save-blob hooks, set `enable_save_blob = false` under `[vise]` in `vise.ini`.

---

## 4. Automated Verification Baseline

Alongside live-game verification on `1.0.2.1`, every release candidate is gated by:

- **Cross-platform CTest suite**: Windows x64 MSVC (`/WX`), Linux x64 GCC (ASan + UBSan + LSan), and Linux x64 Clang (`-Werror`) covering Core ABI `1.7`, hooks, DX12 overlay/ring-buffer logic, save-blob, story flow, ViceHook `0.10.1` & ScriptHook-VI compat, VFS `ReadableRegions`, `vise-menu` garage/prop sets/save protection, and Luau `0.748` sandboxing.
- **Static import hygiene**: all 7 shipped Windows `.asi` plugins verified strictly `KERNEL32.dll`-only (no static `SDL3.dll`, `d3d12.dll`, or MSVC runtime DLL dependency).
- **Repository & portal checks**: `python scripts/check-repo-integrity.py` (`11/11`), `python scripts/sync-luau-stubs.py --check`, `python scripts/validate-luau-scripts.py --strict --check` (`85` scripts), and `python scripts/build-docs-site.py --check`.
