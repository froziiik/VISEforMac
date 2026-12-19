# Pause rows and Settings rows

[Back to the UI docs index](README.md)

## Pause rows

`pause.row_add(label)` adds up to four rows to the pause list. The list's layout source is edited
before the parser, and the attached widget tree is walked to map our copies.

- **Parser match.** The element is a `Children` with exactly six row children followed by the hidden
  `rage__fwuiStackPanel`. The source nodes do **not** carry a reliable child-count at a fixed offset,
  so the check counts children by walking `+0x48`/`+0x30` (and the parser's array form `+0x50`/`+0x58`
  when the `+0x1A` array flag is set). It requires six rows with at least one child each, then asks the
  title's own attribute lookup (`0x44FDF0`, `add rcx,8; jmp`) for the seventh child's `type` and
  requires `rage__fwuiStackPanel`. The row child counts vary (5,4,5,5,5,4,5 here), so homogeneity is
  not part of the match. The element's own item, its parent at `+0x28` (the title's `insert_after`,
  `0x4FB59E0`, copies that link), must be a `rage__fwuiStackPanel` too. A screen loaded at boot has a
  look-alike, the `Children` of a `rage__fwuiGrid` with the same seven-child shape. A row copied into
  it doubled the phone home's app-name pill whenever a row existed before that screen loaded (e.g. one
  added at plugin load). That list is left alone and logged
  `game ui pause parser: a list shaped like the pause list, not in a stack panel, left alone element=...`
  (up to four times). The detour also matches nested parse calls. The array parser is called twice
  for the same source element (a sizing pass and a fill pass), so an element that already got its copy
  is remembered and skipped; without that the list grew by two rows per opening. When the parser sees
  a 6..9-child candidate it logs
  `game ui pause parser: element=... children=N [i class=... type=... n=...] stack=<0|1>`; a match logs
  `game ui pause parser: pause list matched ...`, and attach keeps logging
  `our rows went into <k> sources of the pause list since the last attach` (k should be 1).
- **Attach walk.** Only a panel is allowed to expose children at `+0x16C`/`+0x170`; a text/leaf
  widget has arbitrary data there. The walk calls the title's own `pause.is_panel` (`0x593240`,
  entry bytes `56 57 48 83 EC 28 48 8D 7C 24 24 48 89 CE 48 89 F9`) and returns for every node it
  rejects. If `pause.is_panel` cannot be byte-verified, the walk falls back to the known container
  vtables (screen `0x061A1AC0`, panel `0x0631AD00`, row `0x06310470`, grid `0x063100A0`,
  `0x061A0F90`, `0x061A7660`) and skips unknown nodes. `find_text_with_hash` and `set_text_hashes`
  use the same gate, so the Settings-label search never reads a leaf's `+0x16C`/`+0x170`.
- **Faults.** A walk fault logs `game ui pause rows: widget walk faulted; keeping the surface on
  and skipping this attach` and leaves `pause_ready` set. One bad node no longer turns the whole
  pause surface off; the next open retries.

### Native entry icons and focus (ABI 1.9)

`vise_pause_entry_desc_v1` retains its 48-byte ABI 1.5 prefix and appends a
16-byte icon tail (64 bytes total). Sizes 48..63 use the default Settings
template; sizes of at least 64 read `icon_kind`, `icon_index`, and `icon_key`.
Larger future descriptors are accepted. `flags` remains zero.

- `VISE_PAUSE_ICON_DEFAULT` (0) clones Settings, stock child 5.
- `VISE_PAUSE_ICON_NONE` (1) returns `VISE_ERR_NOT_SUPPORTED`: hiding a pause
  icon has no verified operation yet.
- `VISE_PAUSE_ICON_STOCK` (2) clones stock child `icon_index` (0..5), including
  its icon. The custom label replaces text hashes found on that template.
- `VISE_PAUSE_ICON_KEY` (3) returns `VISE_ERR_NOT_SUPPORTED` for every key:
  no pause texture field has been verified. Phone texture offsets do not apply.

Use a host with ABI minor 9 or later for icon selection. Older hosts accept
the descriptor prefix and retain their default Settings icon. An older
internal backend reports unsupported when it cannot honor another stock template.

Each build snapshots the registered row IDs, labels and stock templates through parsing and
attach, in registration order. Reusing a removed entry's slot appends the new row after the
surviving entries. Clones receive distinct source `Name` strings in owned storage so the
title does not share Settings focus/bindings between them; widget lookup uses the row ID.
All of this remains internal: the public ABI is still 1.10 with the existing icon tail.

Accept on an attached, focused custom row is consumed even when its native callback returns
zero or is unavailable; the copied stock Settings action must never run for that row.
Other unhandled custom-page commands retain their existing pass-through behavior.

Focus transitions clear the cloned row's verified highlight bit `0x2000` at
widget `+0x148`, under the fault guard and a row-vtable check. Stock-row focus
also clears the custom focus index. Both native and Luau Accept routing require
a visible PauseMenu and a router captured while its original dispatch delivers
focus to an attached custom row. An Accept never establishes router ownership.
Custom-page commands require the same router. The router's three binding-list
counts must also match its stamp, taken when the router's dispatch that
delivered the focus returns: while it moves focus the router's second binding
list is empty (`(2,0,1)` at FocusGained in game, `(2,2,1)` before and after).
A route call nested in a dispatch of the same router leaves the stamp to the
outer dispatch.
Returning from a custom page restores the index but requires fresh focus to arm Accept.
Closing Pause clears focus, router ownership, and cached widget pointers,
including on the game-thread tick.
The visibility check reads the HUD screen manager through the pointer at
`0x0999ABD8` (the slot holds the manager's address; it is not the manager), finds
`PauseMenu` (`0x01C46AD2`) in the table at manager `+0x20` (count `u16` at `+0x28`),
and applies the `0x052295A0` predicate to the entry's component: visibility bits
`+0x34`, hidden `+0x38`, state `+0x3A` (2 while shown). `0x052295A0` itself reads
them as `+0x1C`, `+0x20`, `+0x22` of what the component's vtable slot `+0x28`
returns (`0x04DF8430`: `lea rax,[rcx+18h]`, so component `+0x18`). These layout
corrections come from the live observations recorded with PR #356.

The v0.8.0 Accept path used the focused row directly. v0.9.0 added visibility and
router-ownership gates, but read the screen-manager slot as the manager and applied the
visibility offsets before the component's `+0x18` adjustment. It also stamped binding
counts while focus dispatch temporarily emptied a list. Those failures rejected custom
rows and let their cloned Settings bindings run (#357). The corrected visibility and
settled router stamp retain the ownership checks; PR #346's identity/snapshot changes
are integrated without its ABI 1.11 extensions or visibility-bypassing focus fallback.

## Settings rows

`settings.section_add(name)` adds one section at the end of the Display tab, and
`settings.row_add(section, label)` adds a row to it (up to eight). The native side detours the
section count (`0x239E0A0`) and the value-change path (`0x23A7A20`); a new row is lent from the tab's
own first bool row (`row_maker` `0x23A1050`), gets its label through the text hook, and the section
grows when it is full. `settings_row_poll(id)` reports the value and a changed flag for the C ABI's
switch rows.

Use `GameUI.settings.row` to register a toggle. The callback receives a Luau boolean
on the script tick when the switch changes.

```luau
local id, err = GameUI.settings.row({
    section = section_id,
    label = "Show timer",
    kind = "toggle",
    value = true,
    on_change = function(enabled: boolean)
        show_timer = enabled
    end,
})
```

The raw binding is `vise.gameui.settings.row_add(section_id, label, "bool", true, callback)`.
It also accepts kind `0` and initial values `0` or `1`. A callback may remove its own row,
other rows or its section. Newly registered callbacks start polling on the next tick.
An error disables only the failing callback.
