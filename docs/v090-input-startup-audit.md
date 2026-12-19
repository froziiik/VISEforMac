# v0.9.0 input and startup regressions

## Kerosene search

The bundled version is v0.13.5-alpha (`packaging/kerosene.json`). Its
[main.cpp](https://github.com/ACDevkit/Kerosene/blob/v0.13.5-alpha/src/main.cpp)
registers `ui::onKeyboard` with `keyboardHandlerRegister`.
[ui.cpp](https://github.com/ACDevkit/Kerosene/blob/v0.13.5-alpha/src/ui.cpp)
records those virtual-key transitions and handles text, Backspace, Enter and
Escape in `textInputFrame` / `textKey`. Printable text uses ViceHook's
`keyToText` (keyboard layout conversion), with a character-table fallback.
It does not depend on receiving `WM_CHAR` to type into its search field.

While typing, Kerosene refreshes `VH_BLOCK_KEYBOARD` and installs a WndProc
forwarder that deliberately consumes keyboard messages, characters and keyboard
raw input. This protects text entry from other mods. ViceHook must continue
delivering physical keyboard transitions to registered plugin handlers.

VISE instead permanently set `wndproc_keyboard_active` on the first bridged
window key event. All later physical polling was disabled. Opening Kerosene's
guard then removed the remaining event source: no letters, Backspace, Enter or
Escape reached its handler. The still-open text box kept refreshing the block.

The fix reconciles window messages and physical polling **per key**, with a
25 ms grace period, transition deduplication and held-key repeats. A message
never permanently disables polling. Focus loss and detach reset the state.
The runner-only IAT filtering introduced by `906d3075` remains in place:
`vicehook_keys.cpp` excludes ViceHook, VISE and `.asi` imports, so plugin input
and `keyToText` still use real input. `vh_0170.inc` does not replace this input
dispatch. The core WndProc dispatches bridged key callbacks before applying
its game-key filter; changing its `WM_CHAR` swallowing would not repair the
missing handler events behind Kerosene's own guard.

The runner raw-input buffer walker also now follows pointer-aligned block
strides, so an odd-sized HID packet cannot misalign the following keyboard
packet. The existing packet-size and walk-limit checks still apply.

`vise.compat.stress.vicehook_keyboard_search` uses the real compatibility DLL
and controlled physical-input imports, with a hidden window (no focus change).
It establishes a window-message source, stops supplying messages, then checks
text conversion, Backspace, releases, Escape/Enter and block release. It fails
against the original DLL. Portable polling tests cover reconciliation and
repeat timing separately.

## Loading-screen / black-screen startup audit

The reported VODKA 0.8.1 session and GPU are unavailable here. The following
are code-level findings, not a claim of an in-game reproduction.

| v0.8.0 → v0.9.0 change | Finding and disposition |
| --- | --- |
| `d5d4c158`: frame-generation policy in `core_dll.cpp` / `dx12_imgui_overlay.cpp` | **Defect fixed.** The bridge is normally preloaded even without any ViceHook plugin. `vicehook_compat.attached()` therefore always forced the in-process overlay. Its always-registered HUD forwarder also made the callback-count fallback true. A clean VODKA install consequently overrode `auto` and created dummy DX12 devices / patched shared Present and ExecuteCommandLists slots. Consumer detection now counts actual loaded ViceHook plugins, including plain `.asi` files, and excludes the bridge's own HUD registration. Real HUD/UI consumers still request the overlay. |
| `30cda6f0`: deferred overlay probe | The default still waits for an attached image, active core, first dispatched script tick and the settle delay. The installer evaluates the frame-generation decision before creating dummy devices. No boot-gate bypass was added. Existing transient-device retries remain bounded by cancellation. |
| DX12 Present / Present1 / ExecuteCommandLists and deferred discovery | The unsafe probe was selected by the erroneous consumer flag above. Correcting it reaches the existing early safe-skip path before graphics probing or vtable writes on a clean VODKA install. Actual Kerosene/HUD consumers retain the documented `auto` behavior; explicit `safe` and `off` retain their meaning. |
| `16f427c0`: `vise_core_set_game_image` | Stores an optional image hint under a short mutex. The worker copies it before profile validation; the scan does not run with the hint mutex held. No game code is patched by this entry point. |
| `01ddeb5e`: item catalog | `locate` records verified-image addresses. Wheel-array edits and the label detour are demand-driven by item registration; no unconditional registration or label hook was found in startup. |
| `1a6a9f24`: fragment breaking | Startup resolves and verifies code under the fault guard. Mutations require the explicit native call. No unconditional fragment changes or startup wait was found. |
| `061c88ea` / `8d4bc0d4`: redirected title TLS | These read the rewritten title load and retry an unreadable thunk for task-token lookup. They do not install a new title patch or wait for the thunk to appear. No added blocking startup path was found. |
| Script-thread changes | The existing map-row drain gained a fault guard; tick publication now supplies the boot-settle observation. Vehicle-label setup is environment opt-in. No new unconditional wait was found in those changes. |
| `5f7d0130`: `vise-textures` | An empty folder already returned before starting the DirectStorage worker; failed/empty planning also returned without hooks. It was **not proven to be the empty-install culprit**. Discovery now precedes game-folder probing as well. A runtime test supplies an image with inaccessible pages and an instrumented DS import, asserting zero factory calls and unchanged imports for missing, empty and invalid-only folders. |
| `25a74b6e`: XInput orig chaining | **Hazards fixed.** `LoadLibrary(orig)` can execute a foreign DllMain that calls this proxy while its `InitOnce` is still running, deadlocking initialization. A competing loader-lock owner can cause the same wait inversion. Initialization now publishes completed function pointers atomically and returns temporary disconnection instead of waiting while another initialization is in progress. Named and ordinal resolution also rejects orig exports forwarded back into this proxy, preventing recursion after initialization. Existing VISE-marker, same-file and System32 fallback checks remain. |

The XInput regression fixture calls the proxy from its DllMain and forwards an
export back to the proxy. The original implementation times out; the fixed
implementation returns without recursion and still forwards other orig APIs.
Frame-generation tests cover bridge-only standby, real ViceHook consumers,
additional HUD/UI callbacks and explicit policy modes. The compatibility
fixture also verifies detection of loaded plain ViceHook plugins.

## Verification

Build directory: `D:\Temp\wt091-b-compat`, Release x64, MSVC `/W4 /WX /EHsc`.
The full build completed without warnings; all 35 selected tests passed.
The required CTest selection is:

```powershell
ctest --test-dir D:\Temp\wt091-b-compat -C Release `
  -R "vicehook|compat|textures|xinput|frame_gen|item_catalog|dx12" --output-on-failure
```

Linux execution is unavailable in this session: WSL returns
`Wsl/Service/CreateInstance/STATUS_ACCESS_DENIED`, and the Docker Linux engine
pipe is absent. Portable changes use standard C++20 and the portable polling
test is registered for Linux, but Linux Clang/GCC `-Werror` results must not be
represented as locally verified.
