# Offline Luau plugin

## Quickstart: edit the reminder starter

Extract the whole Windows x64 ZIP. In PowerShell, open the extracted folder
and copy the starter into a writable folder:

```powershell
New-Item -ItemType Directory -Path '.\my scripts'
Copy-Item -LiteralPath '.\examples\starter\reminder.luau' -Destination '.\my scripts\reminder.luau'
.\bin\vise-offline-demo.exe --watch '.\my scripts'
```

The reminder counts intervals and logs a short message after each one.
Press Enter twice to advance one second of host time and see the first
reminder. In your editor, change `label` or `interval_ms` at the top of the
copy and save. Press Enter to load the edit, then advance again to see the
new reminders. A successful edit starts a fresh counter.

To try error recovery, break the syntax, save, and press Enter. The console
reports the error and the last working reminder continues. Undo the broken
edit, save, and advance again to see the counter carry on. Type `quit` to
stop. Watch mode leaves your files
in place.

Each Enter drives two 250 ms host ticks. The reminder measures that host
time. Time does not advance while you edit or wait at the prompt.

## Run the Windows demo

Extract the whole ZIP. Open PowerShell in the extracted folder and run
`.\bin\vise-offline-demo.exe`. The demo uses the included plugin and scripts
and runs on Windows x64 without a compiler or a separate Visual C++ Redistributable install.

The console starts the original script. Type `edit` to load the working
revision, then `break` to see a syntax error and the edited script continue
ticking. Type `reset` to restore the original or `quit` to stop. Press Enter
to advance two host ticks. For a manual edit, save the temporary script
whose path the demo prints, then press Enter. The demo removes its temporary
script on exit and leaves the packaged examples available.

## Build an external SDK consumer

The ZIP includes the public headers in `include`, relocatable CMake files in
`lib/cmake/VISE`, the C11 and C++20 samples in `examples/sdk-consumer`, and the
explicit-path offline loader `bin/vise-sdk-host.exe`.

From any PowerShell folder, set `$kit` to the absolute extracted path and
copy the example into a fresh project directory:

```powershell
$kit = 'C:\your path\VISE-Offline-Luau-0.1.0-windows-x64'
Copy-Item -LiteralPath "$kit\examples\sdk-consumer" -Destination '.\my consumer' -Recurse
cmake -S 'my consumer' -B 'my consumer build' -A x64 "-DCMAKE_PREFIX_PATH=$kit"
cmake --build 'my consumer build' --config Release
$modules = (Resolve-Path -LiteralPath '.\my consumer build\modules\Release').Path
& "$kit\bin\vise-sdk-host.exe" "$modules\sdk_c.asi"
& "$kit\bin\vise-sdk-host.exe" "$modules\sdk_cpp.asi"
```

The host takes one absolute path to a trusted native module. Each example
logs init, two ticks, and shutdown. CMake consumers use
`find_package(VISE 0.1 CONFIG REQUIRED)` and link `vise::sdk` for C or
`vise::sdk_cpp` for the C++20 wrapper. Link `vise::luau_host_api` when using
the Luau-specific host header. These header targets carry no runtime library.
The package version follows the 0.1 release line. The runtime C ABI is
1.0, with an exact major match, compatible host minor, and size-tagged tables.
The C++ wrapper still uses the C ABI at module boundaries. The included
loader and examples are verified on Windows x64.

To install the headers, CMake config, examples, and VISE license from source, run
`cmake -S . -B build/sdk` in a fresh build directory and
`cmake --install build/sdk --prefix "C:/your path/VISE SDK"`.

## Host and script API

Enable `VISE_BUILD_LUAU_PLUGIN=ON` to build `vise-luau.asi`, or enable
`VISE_BUILD_LUAU_TESTS=ON` with the offline host and CTest to exercise it.
The plugin links the hash-pinned Luau compiler and interpreter.

A cooperating host calls the public VISE init and shutdown exports and
provides the `script_tick` capability with both registration functions.
One session can run per loaded module. A failed start can be retried. Use the optional `vise_luau_queue_source`
export, declared in `include/vise_luau.h`, to send the latest UTF-8 edit to
the plugin on the host thread. The next tick compiles the edit, runs init in
a candidate VM, and commits it after successful init. Failed initialization
keeps the active VM and timers intact. Successful replacement or shutdown
releases the previous VM, including any suspended handlers.

For file-based reload, call `vise_luau_watch_directory` with one trusted,
absolute UTF-8 directory instead of queueing source. The plugin polls on the
host tick and confirms changes with two matching snapshots at least 250 ms
apart. It reads direct regular `.luau` files in filename order, up to eight
scripts and 64 total directory entries. Edits update individual scripts.
An invalid script retains its current VM. Restoring the exact running
source leaves that VM and its timers in place. A stable deletion retires
the script and its timers. An unreadable or oversized snapshot keeps the last
working scripts active.

The watcher tracks the first 64 distinct module names requested by each VM,
including nested imports and missing files. Two matching polls of a changed
`scripts/lib/` dependency reload its consumers. A failed initialization keeps
the previous VM running and retries when the rejected source or its dependencies
change. Restoring the running files preserves timers and subscriptions. To pick
up changes beyond the tracking limit, edit the entry script.

A `.luau` file over the source size limit is not loaded, and the log says so
once, naming the file and the limit: `Luau script not loaded: big.luau is over
the 262144-byte source limit (raise max_source_bytes in vise.ini or move code
into require() modules)`. If a version of that script is already running, it
keeps running, the same as after an edit that fails to load (`Luau script not
reloaded: ...; its last working version keeps running`). The one exception is
a directory at its `max_scripts` limit: there the kept version is retired so
a loadable file can have its slot (`Luau script unloaded: ...`).

### One-folder packages

Beside the watched `scripts/` directory, a package root is
`<scripts_dir>/../packages/`. A folder is a package only when it contains
`vise.mod.json`; `packages/.disabled/<id>/` is never discovered.

```text
packages/vise_trailer/
  vise.mod.json
  scripts/main.luau          # the one entry script
  scripts/lib/core.luau      # modules, not separate scripts
  assets/icon.png
```

```json
{
  "schema": "vise.mod.v1",
  "id": "vise_trailer",
  "name": "Trailer Hoes",
  "version": "0.4.4",
  "entry": "scripts/main.luau",
  "load_order": 0
}
```

`id` must equal the folder name and match `[A-Za-z0-9][A-Za-z0-9._-]{0,63}`;
`schema`, `id` and `entry` are required, and `entry` must stay inside the package.
Packages load after flat `scripts/*.luau`, sorted by `(load_order, id)`. One
package occupies one `max_scripts` slot; over the limit it is skipped with a
warning. A flat `<id>.luau` that collides with a package id is not loaded and
the package wins (one warning names the loser).

Inside a package entry:

- `require("@/core")` resolves `<package>/scripts/lib/core.luau`;
  `require("name")` still resolves the shared `scripts/lib`.
- `vise.mod` is a read-only table `{ id, name, version, entry }`.
- `vise.storage` is `<scripts_dir>/.data/<id>.json`, never the entry stem.
- `"@/assets/icon.png"` resolves inside the package (`assets/` is required) for
  `vise.gameui.picture_load`, `vise.ui.draw_image`, `vise.ui.load_font` and
  `vise.audio.play*`. The plugin passes the resolved absolute path; for a
  `@/assets/...` path it builds a default `picture_load` name from the package
  id plus the path below `assets/` (`@/assets/ui/icon.png` -> `<id>/ui/icon`;
  non-PNG formats keep their lower-case extension so `icon.jpg` -> `<id>/icon.jpg`,
  other package paths use the file stem), shortens a generated name over the
  dictionary's 255-byte limit to `<id>/<16-hex FNV-1a hash>`, and passes an
  explicit name through unchanged so `joaat(name)` matches the dictionary key.

Hot reload watches the entry plus every `scripts/lib/**/*.luau` file with the
same 250 ms two-snapshot and last-good rules as flat scripts. Any module edit
reloads the entry; assets are never read by the poll. Discovery runs once when
`vise_luau_watch_directory` is called, so adding or removing a package folder
needs a new watch session.

Core-side picture and overlay lookups accept the runner's `packages/<id>/assets`
roots as well as `scripts_dir`; the plugin passes absolute package asset paths
and package-prefixed picture names. Audio validation is entirely plugin-side and
also accepts package paths.

For custom script menus and always-on HUD overlays, an overlay-capable host can
bind a size-tagged `vise_luau_ui_bridge_v1` function table via
`vise_luau_set_ui_bridge` (pass `NULL` to detach) and call
`vise_luau_dispatch_ui(overlay_open)` each rendered frame on the render thread.
`vise-luau.asi` stays free of ImGui or graphics-API links and serializes script
ticks and UI dispatches internally.

Offline test hosts (`vise-mod-test`) can fake keyboard keys with
`vise_luau_set_test_key(name, down)` and a controller with
`vise_luau_set_test_pad(name, value)`: from the first call `vise.input` reads only
the faked input, never the real keyboard or controllers. Game hosts never call them.

### Luau script API and limits

- `vise.log(message)` writes to the host console.
- `vise.mod` is the read-only package identity (`{ id, name, version, entry }`);
  it is absent for flat scripts.
- `vise.on_tick(function(dt_seconds) ... end)` registers a handler during
  initialization. The host starts ready handlers in registration order.
- `vise.wait(ms)` and `WAIT(ms)` pause the running handler for 0 to 60,000
  milliseconds of positive host tick time. A waiting handler resumes where
  it yielded. `WAIT(0)` still waits for the next tick.
- `vise.on_unload(function(reason) ... end)` registers a cleanup handler, at
  any time, up to eight per script. Handlers run once, newest first, when the
  running script goes away. `reason` is `"reload"` (a new version initialized
  and is taking over), `"removed"` (the file left the watched directory), or
  `"shutdown"` (the plugin is stopping). `"reload"` and `"removed"` run on the
  script tick, so `vise.native.call` works and a script can delete what it
  spawned; at `"shutdown"` natives report `unavailable`. A handler cannot
  wait. An error in one is logged and the others still run. A candidate that
  fails to initialize never runs its handlers, and neither does the version
  it failed to replace. During a `"reload"` in a watched directory the new
  version already owns the storage file, so `vise.storage` writes from the
  handler return `false`.
- `vise.joaat(text)` returns the case-insensitive ASCII Jenkins One-At-A-Time
  unsigned 32-bit hash as a Luau number.
- `vise.native.available()` returns `true` when the host advertises the ABI 1.1
  `natives` capability.
- `vise.native.resolve(name)` resolves a canonical native name and returns an
  uppercase `"0x%016llX"` 64-bit hex string or `nil`.
- `vise.native.handle_valid(handle)` returns `true` iff `handle` is a 16-byte
  string containing at least one non-zero byte.
- `vise.native.call(target, sig, ...)` invokes a native by `"0x..."` 64-bit hex
  hash or canonical name on the active script tick using `"<args>-><rets>"`
  slot signatures (`i32`, `u32`, `b`/`bool`, `f32`, `i64`, `u64`, `h`/`handle`,
  `v3`/`vec3`, `str`/`string`, and for arguments `buf`/`buffer`). `u64` returns
  an uppercase `"0x%016llX"` hex string to avoid 53-bit double precision loss.
  `str` passes a Luau string as NUL-terminated text and reads a returned
  `const char*` as a string, or `nil` when there is no readable text behind it. Non-`VISE_OK` host statuses raise a contained
  Luau error naming the status so `pcall` catches them cleanly.
- `vise.native.interface_call(type_id, method_slot, sig, ...)` invokes a typed
  interface virtual slot through the same marshaler.
- `vise.memory.read(address, size)` copies up to `4096` bytes of game memory
  into a new `buffer`, and `vise.memory.read_string(address)` reads
  NUL-terminated text (cut at `4096` bytes). `address` is the `"0x..."` string
  a `u64` native return gives, or a number. Both are checked reads (the ones
  behind `str` returns):
  they return `nil` when the memory is not readable and never fault. There is
  no write counterpart.
- `vise.input.is_key_down(vk)` polls a Win32 virtual key state (dynamically
  resolved from `user32.dll` with foreground process check; returns `false`
  otherwise).
- `vise.input.is_down(vk_or_name)` and `vise.input.just_pressed(vk_or_name)`
  poll held state or per-script rising-edge presses using either numeric VKs
  (`0..255`) or case-insensitive friendly names (`"F7"`, `"W"`, `"SPACE"`,
  `"SHIFT"`, `"NUMPAD5"`, etc.), returning `false` cleanly on Linux/offline
  or invalid keys.
- `vise.input.pad_connected()`, `vise.input.pad_is_down(button)`,
  `vise.input.pad_just_pressed(button)` and `vise.input.pad_axis(axis)` read
  the gamepad. Buttons are case-insensitive names: `"A"`, `"B"`, `"X"`, `"Y"`,
  `"LB"`, `"RB"`, `"LT"`, `"RT"`, `"LS"`, `"RS"`, `"START"`, `"BACK"`,
  `"DPAD_UP"`, `"DPAD_DOWN"`, `"DPAD_LEFT"`, `"DPAD_RIGHT"`, or the
  PlayStation names for the same positions (`"CROSS"`, `"L1"`, `"R2"`,
  `"OPTIONS"`, ...). `"LT"` / `"RT"` count as held past XInput's trigger
  threshold. `pad_just_pressed` is a per-script rising edge that holds for one
  tick. `pad_axis` takes `"LX"`, `"LY"`, `"RX"`, `"RY"` (-1 to 1, dead zone
  removed, up and right positive) or `"LT"`, `"RT"` (0 to 1). On Windows the
  state comes from `XInputGetState` in the XInput module the process already
  has, which in the game is VISE's `xinput1_4.dll`: scripts see what the game
  sees, the physical pad or the `vise-mnk` virtual pad, without the buttons
  `vise-menu` masks while it is open. Nothing is polled until a script asks,
  and no XInput module is loaded for it. With no such module (offline hosts),
  on Linux, with no pad, and for unknown names, the answers are `false` and
  `0`.
- `vise.events.on(name, fn) -> token`, `vise.events.off(token) -> boolean`,
  and `vise.events.emit(name, payload?) -> number` provide a cross-script
  pub/sub event bus with isolated value marshaling, recursion-depth caps, and
  automatic subscription cleanup on script hot-reload or unload.
- `vise.storage.get(key)`, `vise.storage.set(key, value)`,
  `vise.storage.remove(key)`, `vise.storage.clear()`, and `vise.storage.keys()`
  provide sandboxed per-script JSON KV persistence under
  `<scripts_dir>/.data/<script_stem>.json` with strict path-traversal
  protection, atomic file replacement, and a default 64 KiB cap. Each stored
  value has its own 1,024-node write budget (a table and its values each count).
  The file size limit and 256-key limit apply to the whole store. During initialization
  the candidate sees its own staged changes. Successful initialization commits
  them together before the previous script unloads. A script error or failed
  commit leaves the old save and running script intact. Queue-source mode
  applies the same rule to the shared in-memory store.
- `vise.audio.play(path) -> boolean` plays a WAV file from a path relative to
  `<scripts_dir>` with WinMM `PlaySoundW` (`SND_ASYNC`), so it is safe inside a
  tick or UI callback. A new call replaces the sound already playing. Returns
  `false` for a missing/outside-scripts path, a non-`.wav` file, on Linux, or
  when Windows rejects the file.
- `vise.audio.play_at(path, x, y, z, opts?) -> id?` plays a `.wav` or `.opus`
  file at a place in the world through XAudio2 (`xaudio2_9.dll`, loaded by
  name from System32 when the first sound starts), heard from the script's
  `vise.audio.listener(x, y, z, heading)`: panned, quieter and duller with
  distance and behind (`opts.near`, `opts.far`, `opts.volume`). Up to 32 sounds
  play at once; `vise.audio.move(id, x, y, z)`, `vise.audio.stop(id)` and
  `vise.audio.playing(id)` act on the script's own sounds, which stop when it
  unloads. `nil` on Linux, for a bad file, or with no sound device.
- `vise.ui.available()` returns `true` when the host has bound a UI bridge via
  `vise_luau_set_ui_bridge`.
- `vise.ui.on_menu(fn)` and `vise.ui.on_hud(fn)` register render-thread UI
  callbacks during initialization (up to eight each per script). `on_menu`
  runs while the overlay menu is open; `on_hud` runs every rendered frame.
  `vise.native.call` and `vise.native.interface_call` remain disallowed
  (`unavailable`) inside UI callbacks so scripts exchange flags/state with
  `vise.on_tick` safely.
- `vise.ui.window(title, fn, opts?)` opens a custom-styled floating window
  (`opts`: `{x=, y=, w=, h=, no_title=, no_resize=, no_move=, no_bg=, auto_resize=, bg={r,g,b,a}}`)
  and always balances `end_window` and pushed style colors even if `fn` errors.
- Widgets inside UI callbacks: `vise.ui.text(s)`, `vise.ui.button(label): boolean`,
  `vise.ui.checkbox(label, value): (boolean, boolean)`,
  `vise.ui.slider_float(label, value, min, max): (number, boolean)`,
  `vise.ui.slider_int(label, value, min, max): (number, boolean)`,
  `vise.ui.separator()`, `vise.ui.same_line()`,
  `vise.ui.push_color(target_name_or_id, r, g, b, a)` (`"window_bg"`/`0`,
  `"text"`/`1`, `"button"`/`2`, `"button_hover"`/`3`, `"border"`/`4`,
  `"title_bg"`/`5`), `vise.ui.pop_color(count?)`.
- Screen-space HUD drawing inside UI callbacks:
  `vise.ui.draw_rect(x, y, w, h, r, g, b, a, rounding?)`,
  `vise.ui.draw_text(x, y, text, r, g, b, a, font_id?)`,
  `vise.ui.draw_line(x1, y1, x2, y2, r, g, b, a, thickness?)`,
  `vise.ui.draw_image(path, x, y, w, h, r, g, b, a)`.
- `vise.ui.load_font(path, size_px) -> number?` loads a `.ttf` or `.otf` relative to
  `<scripts_dir>` (size 6..128). The same path and size returns the same handle.
  It is safe at top level and inside tick or UI callbacks. Nil when the UI bridge
  is missing, the path leaves `scripts`, or the file is not a font.
- `vise.ui.push_font(font_id) -> boolean` and `vise.ui.pop_font()` select that font
  for widgets and draw calls inside `on_menu` / `on_hud`. A push that is still on
  the stack when the callback returns or errors is popped automatically.
  `push_font` is false until the atlas has rebuilt the font (the frame after load).
- `vise.ui.measure_text(text, font_id?) -> (number, number)` is the pixel size of
  the text. Omit `font_id` to measure with the font currently pushed.

Syntax and init errors reject the candidate and preserve the running script.
A handler error retires that handler and its timer while other handlers
continue. A successful replacement starts a fresh interpreter.

Each script can register up to eight tick handlers and eight unload
handlers. Each interpreter has an
8 MiB allocator quota (it counts Luau's 16 or 32 KiB object pages, not live
data) and a budget of 20,000 VM safepoints per init or resume.
The input source is capped at 256 KiB by default. Each script can emit up to 16 log
messages of 256 bytes per tick and buffer up to 16 messages at init. The
sandbox exposes safe Luau base helpers (`pcall`, `tostring`, `tonumber`,
`type`, `assert`, `pairs`, `ipairs`), `math`, `string`, `table`, `bit32`, and
`buffer` (for `buf` native arguments),
with `print`, `os`, `io`, `debug`, `require`, `loadfile`, and `dofile`
excluded. The safepoint budget applies to interpreted execution.

## Build a Windows x64 package

From the repository root with Visual Studio 2022 and CMake:

```powershell
cmake -S . -B build/package -A x64 -DVISE_BUILD_LUAU_PLUGIN=ON
cmake --build build/package --config Release --parallel 4
cpack --config build/package/CPackConfig.cmake -C Release -B build/package/dist
```

The ZIP includes the demo and `bin/vise-luau.asi`, C and C++ headers, Luau
examples, and the VISE and Luau licenses. A cooperating offline host loads the module
from an explicit path and can watch the extracted `examples` directory.

To repeat the Windows Release CI archive check locally, run:

```powershell
./scripts/verify-offline-luau-package.ps1 -Archive build/package/dist/VISE-Offline-Luau-0.1.0-windows-x64.zip -BuiltPlugin build/package/plugins/luau/Release/vise-luau.asi -BuiltDemo build/package/hosts/offline-demo/Release/vise-offline-demo.exe -BuiltSdkHost build/package/hosts/offline-demo/Release/vise-sdk-host.exe
./scripts/smoke-offline-luau-demo.ps1 -Archive build/package/dist/VISE-Offline-Luau-0.1.0-windows-x64.zip -ExtractionParent build/package/dist -VerifyStaticRuntime
./scripts/smoke-offline-sdk-consumer.ps1 -Archive build/package/dist/VISE-Offline-Luau-0.1.0-windows-x64.zip -ExtractionParent (Split-Path -Parent (Get-Location).Path)
./scripts/smoke-offline-luau-starter.ps1 -Archive build/package/dist/VISE-Offline-Luau-0.1.0-windows-x64.zip -ExtractionParent build/package/dist
```
