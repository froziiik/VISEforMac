# Radio

[Back to the UI docs index](README.md)

## Radio

`radio.station_add(label, pictureKey?)`, `radio.station_remove(id)` and `radio.tile_set(id, pictureKey)`
are implemented, byte-checked and fake-tested, not yet run in game.

Matching display names share a station ID. Each Luau script that adds the station
holds it once, even after repeated adds. Only holders can change its tile or
remove their own hold. A tile change is visible to every holder. The last
release removes the native station. If explicit removal fails temporarily, retry
it with the same ID. VISE also releases holds on failed initialization, unload
and host replacement.

- **The wheel draws from the audio registry, not the parsed `StationList`.** The wheel reads
  `audRadioAudioEntity` at `[image_base + 0x0AB5CDF8]`: a 256-entry pointer table at `+0x40`,
  u32 station count at `+0x840` (stock `141`) and u32 unlocked count at `+0x964` (stock `22`).
  `radio.station_add` builds a station object and **replaces a visible stock slot** below `unlocked`,
  leaving `count` and `unlocked` unchanged:
  - the first add replaces index 20 (WKTT), each further add walks down (19, 18...), so up to 21
    custom stations use distinct broadcast slots;
  - read the replaced stock station, copy its 80-byte descriptor from `station+0x360`
    (class id `+0` must be `0x10`, category bits `flags & 0x3C` must be `0` — i.e. a visible
    broadcast slot — and the key `+0x8` non-zero);
  - allocate the descriptor copy and a `0x660`-byte station through `0x14F97130`, then call the
    constructor `0x141984410` (station, descriptor) and initializer `0x14242ECB0` (station);
  - hold the title lock (`[0x14AAD44E0]` with `0x140004B40` / `0x144D9DAB0`), re-check the
    manager, count, unlocked and slot pointer, then write `table[slot] = station`. `count` (141)
    and `unlocked` (22) are never changed and no write leaves `table[0..count)`.
- **Byte checks before any write:** the registry's allocator, constructor, initializer, lock and
  unlock are byte-checked as their own 5/5 table; the manager global must be inside the image; at
  publish time `count == 141`, the chosen slot is below `unlocked`, every `table[0..count)` pointer
  non-null, and the replaced station's metadata class id is `0x10`. A mismatch answers
  `NOT_SUPPORTED` and writes nothing; a fault turns radio off until restart.
- **Display name:** the descriptor's key (`+0x8`) is our text-hook hash while the page/text hook is
  active (`page_ready`). If the text hook is not installed, the replaced stock station's own key is
  kept so a visible label is guaranteed. This assumes the wheel's label lookup is the title text
  lookup the hook detours; that is the one live-run unknown. If a real run shows a blank or hash
  label, keep the stock key (or a known visible stock hash such as WKTT `0x8AA15692`) as the
  documented fallback; the station itself still draws because the registry slot is published.
- The parsed `StationList` hook (`0x15B23F90`, vtable `0x1461DA110`, storage `+0x8`, u16 count
  `+0x10`, room `+0x12`) still caches the title's `0x18`-byte entries and rebuilds a table of ours
  inside `runtime.radio_stations`. It is our bookkeeping and id/duplicate source, **not** the wheel's
  draw source; the old storage is never modified or freed. Its reader `0x2462970` is byte-checked but
  not called.
- Bounds: at most 16 stations of ours and 21 replaceable visible slots (indices 20 down to 0, 64
  parsed entries, 141 registry entries — never past `count`); a full table or allocation failure
  refuses the add and rolls back. A duplicate label returns the existing station id.
- Known limits: a published station takes over a stock broadcast station's wheel slot (WKTT first),
  `station_remove` clears our list and the parsed table but cannot safely unlink a published
  registry slot, and `tile_set` updates only parsed entry fields, so a removed station and a
  changed tile still show the published registry object until restart. Audio for a new station is
  not implemented (the decoder does not know its samples), so a live press can select the station
  but stay silent.

### Stations beside the stock ones (seen working in ViceRadio)

[ViceRadio](https://github.com/Ember-ReD/ViceRadio), a ViceHook plugin, adds its stations after the
stock ones instead of replacing a stock slot, and they draw on the wheel with their own name and
logo and play their own audio. This was observed with 10 added stations on ViceRadio 2.2.0, which
supports up to 100. ViceRadio writes the following fields on the same `audRadioAudioEntity`:

- **Appending:** the new station pointers go to `table[count..]` (`+0x40`) and `count` (`+0x840`)
  is raised to match, at most 255 entries in all. `unlocked` (`+0x964`) is never raised; while the
  table changes it is only lowered to the unchanged prefix, so it never covers an entry being
  written.
- **Order:** each added station's descriptor (the one `station+0x360` points to) gets its order key at
  `+0xC` (u32) above the largest order key of the stock stations, 1000 apart.
- **Rebuild:** after the table changes, ViceRadio writes `1` to the byte at `+0x978`; the game then
  rebuilds the wheel and the appended stations draw after the stock ones.
- **Name and logo:** the wheel takes each station's text label and tile from a table on the same
  object: pointer at `+0x8`, u16 count at `+0x10` and `+0x12`, `0x18`-byte entries
  `{u32 station hash, u32 label hash, u64 texture hash, u32 0, u32 0}`. ViceRadio replaces the
  pointer with its own copy (the stock entries first, then one entry per added station), and
  writes texture `0` until the texture is loaded.
- **Audio:** each added station plays one endless track that ViceRadio fills from its own decoder.
  The reference implementation is `src/larp/radio.rs` and `src/larp/sound.rs` in ViceRadio.

`radio.station()` / `radio.genre()` read-only paths are unchanged.



`vise.gameui` exists whenever the plugin loads, even with no bridge (offline). Calls then return
`false, "game ui bridge unavailable"`.

```lua
vise.gameui.available() -> boolean
vise.gameui.status() -> string

vise.gameui.notice(kind, title, body?, picture?, seconds?, answers?) -> id | false, reason
vise.gameui.cancel(id) -> true | false, reason
vise.gameui.hud(type, title, body?, picture?, seconds?, answers?) -> id | false, reason
vise.gameui.hud_poll(id) -> choice (0..4) | false, reason

vise.gameui.prompt(desc) -> id | false, reason
vise.gameui.prompt_pressed(id) -> boolean | false, reason
vise.gameui.prompt_hide(id) -> true | false, reason

vise.gameui.group(heading, choices) -> id | false, reason
vise.gameui.group_poll(id) -> choice (0..4) | false, reason
vise.gameui.group_close(id) -> true | false, reason
vise.gameui.page(heading, body, buttons, priority?, background?) -> handle string | false, reason
vise.gameui.page_update(handle, heading?, body) -> true | false, reason
vise.gameui.page_poll(handle) -> slot (1..5, 0 none) | false, reason
vise.gameui.page_close(handle) -> true | false, reason

vise.gameui.picture_load(path, name?) -> key string | false, reason
vise.gameui.picture_release(key) -> true | false, reason
vise.gameui.picture_bind(asset_key, picture_key?) -> true | false, reason   (no picture: unbind)
vise.gameui.mission_flag() -> true | false | nil, reason

vise.gameui.save_get(name) -> generation, payload | nil[, "not_read"]  (false, reason on a refusal)
vise.gameui.save_set(name, generation, payload) -> true | false, reason

vise.gameui.phone.app_add(name, label?, icon?, stock_id?) -> id | false, reason
vise.gameui.phone.app_remove(id) -> true | false, reason
vise.gameui.phone.app_lock(id, locked) -> true | false, reason
vise.gameui.phone.label_watch(hash, on?) -> true | false, reason
vise.gameui.phone.label_show(hash, shown_hash) -> true | false, reason
vise.gameui.phone.label_rows(hash, on?, header?) -> true | false, reason
vise.gameui.phone.reminder_add(title, body?) -> id | false, reason
vise.gameui.phone.message_send(thread, body) -> id | false, reason
vise.gameui.phone.feed_post(title, body?, picture?) -> id | false, reason
vise.gameui.phone.wallpaper_set(picture) -> true | false, reason
vise.gameui.phone.picture_set(picture) -> true | false, reason

vise.gameui.pause.row_add(label) -> id | false, reason
vise.gameui.pause.row_remove(id) -> true | false, reason
vise.gameui.settings.section_add(name) -> id | false, reason
vise.gameui.settings.section_remove(id) -> true | false, reason
vise.gameui.settings.row_add(section_id, label, kind?, value?, on_change?) -> id | false, reason
vise.gameui.settings.row_remove(id) -> true | false, reason

vise.gameui.radio.station_add(label, picture?) -> id | false, reason
vise.gameui.radio.station_remove(id) -> true | false, reason
vise.gameui.radio.tile_set(station_id, picture) -> true | false, reason
```

`kind` is `"tip"`, `"toast"`, `"banner"`, `"big"`, `"card"` or `"choice"` (or 0..5). `hud(type, ...)`
takes the title's raw HUD type (0, 1, 3, 4, 6, 7, 8, 11, 12). `answers` is an array of up to four
strings, used by `choice`/type 7; each becomes a prompt. Picture keys are 64-bit; pass them as a
decimal or `0x` string (a Lua number loses precision above 2^53). `picture_load` returns a `0x`-hex
string key; if pictures or decoding are unavailable it returns `false, "not_supported..."`. A stub
returns `false, "not_supported"`.

Examples: `scripts/examples/game_ui_notice.luau` posts a tip and a prompt;
`scripts/examples/game_ui_picture.luau` loads the 2x2 quadrant picture, posts a card and releases it.
