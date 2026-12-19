# Custom animations

A clip dictionary the game can stream is a loose `.zcd` (RSC8, ClipStore version
`0x41`). A MoVE graph is a raw `.mrf` (NetworkDefStore, not RSC8). Bone masks
are `.zfd`. Drop add-on files here:

```text
<runner>/mods/stream/addon/<dict>.zcd
<runner>/mods/stream/addon/<graph>.mrf
<runner>/mods/stream/addon/<filter>.zfd
```

`vise-vfs` registers each file with the same streaming store the game uses for
that extension. The dictionary name is the file stem (`custom@wave.zcd` is
requested as `custom@wave`). Nothing from the game is shipped with these tools.
Do not commit extracted `.mrf`, `.#cd`, or other game files.

## Author a clip

Write a `.vanim.json` spec. Bone values are names (hashed with Jenkins
one-at-a-time, ASCII A-Z folded) or hashes (`0xC090AFAD`, or a decimal
integer). Keyframes are one sample per frame. A single sample is held. A
shorter list than `frames` is resampled across the clip.

```json
{
  "dict": "custom@wave",
  "fps": 30,
  "clips": [
    {
      "name": "wave_hi",
      "tracks": [
        {
          "bone": "skel_r_upperarm",
          "kind": "boneRotation",
          "keyframes": [[0, 0, 0, 1], [0, 0, 0.5, 0.866]]
        }
      ]
    }
  ]
}
```

Track kinds. `format` is the third dword of each track record (bone hash,
track-kind hash, format). It is the DOF format, separate from the channel kind
that stores samples.

| kind | format | components | static channel | moving channel |
| :-- | :-- | :-- | :-- | :-- |
| `boneRotation` | `0` | quaternion x, y, z, w | kind 0, three floats, `w` rebuilt so it stays `>= 0` | kind 4 for x, y, z + kind 7 derived `w` |
| `boneTranslation` | `2` | vec3 | kind 2, one float per component | kind 4 |
| `boneScale` | `2` | vec3 | kind 2 | kind 4 |
| `genericControl` | `4` | one float | kind 2 | kind 4 |

`genericControl` (track-kind hash `0x2DEEFADD`) requires format `4`. That is
the stock DOF layout the game reads for a single float control.

A constant track is stored static. A track whose values change uses 12-bit
kind 4 (`value = bits * quantum + offset`). Kinds 3, 6, and 9 are not written.
Duration is `(frames - 1) / fps`, so two frames at 30 fps last `1/30` second.
Several blocks repeat the last frame of block N as frame 0 of block N+1
(`sum(block.frames) == anim.frames + blockCount - 1`). One dictionary stays on
the simple RSC8 page (`<= 0xFFF0` system bytes).

Root rotation keys are heading-relative by default (`root_space: "relative"`
on each clip). The writer inserts an identity root key if none is authored,
then converts only `skel_root` (its JOAAT32 hash, or numeric root id `0`).
`CTaskScriptedAnimation` at `0x04A4E870` initializes task `+0x8D0` with
`B = (0, 0, 1, 0)`, a 180-degree Z quaternion. For a desired rotation `Q`,
the stored root is `B^-1 * Q`, so `B * (B^-1 * Q) = Q`; an identity key or
an omitted root without this correction leaves a half-turn on playback.
The separate `+0x8C0` basis `(0, 1, 0, 0)` is not a pelvis correction.
Pelvis and arm keys retain their original bone-local values. For keys already
in the game's native root space, set `root_space: "native"`; the writer then
preserves the root keys and does not insert a missing root. Recompile existing
smoke dictionaries to pick up the fix. Offline tests verify the encoded
quaternion composition; confirming Jason's visual heading still requires the game.

`--buckets 11` (the default) matches the bucket count of the shipping
dictionaries. Each clip node is filed at the verified 64-bit slot

```text
((dict_hash << 32) | clip_hash) % bucket_count
```

`dict_hash` is the Jenkins hash of the dictionary stem. `clip_hash` is the
Jenkins hash of the clip name. Both fold ASCII A-Z. A node filed from
`clip_hash` alone can land on another chain. `GetClip` then returns null, the
game reports `Anim did not start`, and the ped stays in the A-pose. `--buckets 1`
puts every clip in bucket 0, which still matches the formula. Animation
dictionary nodes on the `dict-0` side store `0` in the high half, so their
slot is `anim_hash % bucket_count`.

Tracks are sorted ascending by bone hash within each track kind. Every emitted
`.zcd` requires a `pgBasePageMap` at dictionary `+0x08` (one virtual page, the
placeholder is `0x20` bytes). `pgBase::Place` skips the map when that pointer
is null, and `ClipStore` then dereferences null on `REMOVE_ANIM_DICT` while
unloading the dictionary.

## Compile and check

From the repo:

```text
py -I scripts/stream-anim/zcd_write.py --spec wave.vanim.json --out <runner>/mods/stream --buckets 1 --emit-luau <runner>/scripts/wave.luau
py -I scripts/stream-anim/zcd_inspect.py <runner>/mods/stream/addon/custom@wave.zcd
py -I scripts/stream-anim/mrf_inspect.py <runner>/mods/stream/addon/graph.mrf
py -I scripts/stream-anim/mrf_inspect.py graph.mrf --scaffold
py -I scripts/stream-anim/mrf_inspect.py graph.mrf --emit-luau graph_anim.luau --dict custom_dict
```

`--smoke` writes `addon/vise_anim_smoke.zcd` with three clips. `static_pose`
is a neutral heading with the compensated root. `wave_test` is an upright,
forward-facing right-arm wave: clavicle stays on the male rest
`(0.17, 0.69, -0.24, 0.65)`, the upper arm lifts with a negative Y then a
positive Z (not a +90 degree local-X roll), the elbow is a negative Z hinge
with a few degrees of X carry, and the hand rolls -90 degrees on local X so
the palm faces forward. `salute_test` holds the same arm up, palm down, with
the hand near the brow and only a small settle. Both gestures are kind-4 +
kind-7 on `skel_r_clavicle`, `skel_r_upperarm`, `skel_r_forearm`, and
`skel_r_hand`, plus the compensated `skel_root`. The shipped smoke `.mrf`
stays two states (`static_pose` to `wave_test` on the `wave` request). Play
`salute_test` as its own clip. `zcd_inspect.py` checks
the RSC8 version nibble `0x41`, a non-null `pgBasePageMap` at `+0x08`, virtual
pointers, bucket lists (each clip node must sit at
`((dict_hash << 32) | clip_hash) % bucket_count`), and the one-frame block
overlap. `mrf_inspect.py`
accepts only raw `MoVE` version 19 and requires the parse to end with
`leftover == 0`. Either tool prints `--json` and returns a non-zero status on
a bad file. `--raw` on `zcd_inspect.py` reads a decoded `.#cd` system image.
`--scaffold` prints a JSON graph (states, transitions, signal names) that
matches `anim_graph.luau`. `--emit-luau PATH` writes that graph as a
`require("anim_graph")` module. Request signals become triggers, bools become
booleans, and float, int, and hash signals become numbers. `--dict` sets the
clip dictionary stem (default is the graph name, or the file stem for
`--emit-luau`). A header that is not a real state machine still validates with
`--json`; `--scaffold` and `--emit-luau` fail when the topology is missing.

The `.zcd` header is 16 bytes: `RSC8`, dword `0x00001F41`, system size with low
nibble `0x4`, graphics dword `0x00000001`. That is the version
`RegisterStreamingFile` and `CreateClipDictFromRsc8` both accept.

## Play it

`--emit-luau` writes a script that waits until the dictionary is registered,
then plays each clip:

```lua
local ready = false
vise.events.on("vise.vfs.anim_registered", function(name)
    if name == "custom@wave" then ready = true end
end)
vise.on_tick(function()
    if not ready or not vise.native.available() then
        return
    end
    local ped = vise.native.call("PLAYER::PLAYER_PED_ID", "->h")
    if not vise.native.handle_valid(ped) then return end
    ready = false
    vise.anim.play(ped, "custom@wave", "wave_hi")
end)
```

`vise.anim.list_custom()` returns the add-on dictionaries currently registered.
`vise.anim.play(ped, dict, clip, opts)` plays one clip on an explicit entity handle.

In `vise-menu`, the animation player takes the same dictionary and clip. Type
the dictionary stem (`custom@wave`, or its `0x` hash) and the clip name. The
menu requests the dict and plays it with `TASK::PLAY_ENTITY_SCRIPTED_ANIM`.
The clip has to be registered before that request returns, so keep the `.zcd`
under `mods/stream/addon/` and start the script above (or play from the menu
after the file has streamed). Custom Streamed Packs and each clip page share
Loop, Upper Body Only, and Playback Speed with the parent player (0.25x to
2.50x). Refresh Streamed Packs re-reads the vise-vfs catalog without a
restart. Those rows stay on the page when the catalog is empty.

## Luau animation state machine

Load `local AnimGraph = require("anim_graph")` from the watched folder's `lib/`.
The [runnable example](../scripts/examples/anim_state_machine_demo.luau) uses
`vise_anim_smoke/wave_test` (and `salute_test` in
[`anim_graph_demo.luau`](../scripts/examples/anim_graph_demo.luau)) and leaves
normal locomotion alone while idle.

`AnimGraph.new(def)` takes a `states` dictionary, a `default` (or `entry`) state,
optional typed `params`, and a transition list. A state accepts `dict` plus
`clip`, or `clip = { dict = "custom_dict", name = "clip" }` for stock or custom
streamed clips. It also accepts `loop`, `rate` (0.05..8), `duration` (clip seconds
at rate 1), `blend_in`, `blend_out`, `upper_body`, `secondary`, and
`on_enter(graph, state)` / `on_exit(graph, state)`. When duration is omitted,
registered custom clip metadata supplies it; otherwise it defaults to 1 second.
For stock clips, supply duration explicitly to make exit gates accurate.
Blend durations are seconds clamped to 0..1; defaults are 0.25 seconds.
`ease` is `linear` (default), `ease_in` (`t²`), `ease_out` (`1 - (1 - t)²`),
or `smoothstep` / `ease_in_out` (`t² (3 - 2t)`), with `t = elapsed / blend_in`.
Linear omits `ease` from the play options and applies the authored pose weight
immediately. Any other curve is forwarded as `ease` on play and multiplies
pose weight from 0 at entry to the authored weight when `t` reaches 1.
`blend_in == 0` applies the full weight at once. An unknown name warns and
falls back to linear.
Playback passes durations directly, while stopping converts to the host's
reciprocal rate (capped at 32). Use `secondary = true` with upper-body gestures
to keep the primary locomotion task.

`pose_overrides` maps bone names or hashes to `{ rot = {x, y, z, w},
pos = {x, y, z}, scale = {x, y, z}, weight = 1, additive = false }`. `scale`
may also be a uniform number or a 3-array (`{1.5, 2, 0.5}`). Any one of
`rot`, `pos`, or `scale` is enough. A partial scale (or a non-finite
component) skips that bone and warns. These call
`vise.anim.pose.set` with persistent overrides. State changes clear the old
set and compose the active states again, with later layers winning on shared
bones. The crossfade copies each override, so the compiled weight stays put.
One graph owns the poses on its ped because the host clears overrides for a
whole ped, not individual bones. Other peds are untouched.
Unavailable animation/pose services safely leave the logical graph running.
Queued playback holds clip phase until it starts, with a five-second timeout
before falling back to logical timing. Conditional and trigger transitions
remain available while streaming. Cleanup stops only clips owned by the graph;
an idle state with no clip does not stop another task.

Transitions accept `from` (a state or `"*"`), `to`, `priority` (default 0),
`when(params, state_time)`, `trigger`, and `exit_time`. A trigger, predicate,
and exit gate on the same transition must all match. Higher priority wins,
then a specific source beats a wildcard, then declaration order breaks ties.
Only winning transitions consume their triggers. A supplied `exit_time`
enables a normalized 0..1 gate without needing `has_exit_time`; loop threshold
crossings count even when the tick wraps. Self-transitions are ignored.
There is at most one transition per layer per tick. Predicates receive a
read-only parameter snapshot and elapsed seconds; legacy graph getters and
condition tables remain supported. Callbacks are protected and errors go to
`on_error(where, message)` or the log. State changes from inside a callback
are rejected, while `stop()` and `destroy()` remain safe.

Call `graph:attach(ped)` and `graph:step(dt)` from a tick callback.
`set_param(key, value)` accepts finite numbers and booleans, declaring a new
parameter on its first use; `get_param(key)` reads it. `trigger(name)` declares
and latches a trigger. `force_state(name)`, `current_state()`, and `state_time()`
control/read the base layer. `cancel()` (optional layer name) returns that
layer to the state it just left, once, and does not rewind parameters. A
second cancel does nothing. `restore()` copies the parameter values captured
at the last successful `start` / `attach` (after triggers were cleared) and
re-enters each layer's default state. Parameters created after that snapshot
stay. It does not `stop()` the ped, and it returns false when nothing was
captured or the graph is not running. Elapsed time is seconds since entry, independent
of clip rate and wrapping. Invalid delta times advance by zero, and valid
steps are capped at one second. `stop()` resets state/time/triggers and releases
playback/poses; parameter values remain for a later attach. `attach(nil)`
detaches, and attaching another ped restarts from the default state.
Numeric ids and the native bridge's 16-byte handles are accepted. `step()`
detects ped loss when native existence checks are available and stops cleanly.
`destroy()` is final and idempotent. Cleanup also runs automatically on unload;
host shutdown clears poses and leaves task teardown to the host.
The original `start`, `tick`, typed setters, `state`, `phase`, named layers,
and timed clip events continue to work.

Run the offline suites from the repository root:

```powershell
python scripts/stream-anim/test-stream-anim.py
vise-mod-test.exe tests/luau-lib/core_libs --lib scripts/lib --natives profiles/natives.1.0.2.1.json --filter anim_graph
```
