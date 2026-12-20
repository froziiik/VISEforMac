# Issue #244: protagonist sleep / recovery from Luau (1.0.2.1)

Build `1.0.2.1` (`game_scarlett_master.exe`). This note answers GitHub issue #244: a Sleep In Car mod can already skip time, fade the screen, and shut the vehicle down from Luau, and wants the same tiredness reset a real bed applies.

**Result:** no Luau helper and no synthetic native. The reset is a managed-script handler. The engine call that can reach it is already exported, but the thread, method, and argument object for sleep are not verified. Guessing them is how `_CALL_SCRIPT_THREAD_METHOD` has crashed the game.

## What the report asks for

From the decompiled `1.0.2.1` scripts (reporter, not re-checked against bytecode in this tree):

| Script | Symbol | Claim |
| :--- | :--- | :--- |
| `gamemodes` | `f_1F7330` | Sleep handler. Writes physique timestamp index 8. |
| `gamemodes` | `f_1F9369` | Tired when that timestamp is at least 48 hours old. |
| `shared` | `f_4F662B` | Dispatches event `5` through `m18013`. |
| `shared` | `f_4F6A80` | Dispatches event `0x00100002`. |

Saves taken before and after a normal bed sleep differ in that timestamp. Those function numbers are decompiler labels inside script bytecode. They are not RVAs, native hashes, or entries in `profiles/natives.1.0.2.1.json`.

## What was searched

`docs/re-deep/`, `profiles/natives.1.0.2.1.json`, `core/src/`, `plugins/luau/`, `scripts/lib/`.

No native, story-flow op, or helper is named for bed sleep, tiredness, or physique timestamp index 8.

`core/src/story_flow.cpp` starts and passes story nodes. It does not post the shared-script events above. See `docs/story-flow.md`.

`plugins/vise-menu/src/training_levels.hpp` describes `ScriptCharacterPhysique` (`Record`): body, weight, strength, cardio, focus, and `update_stamp` at the end of that record. That stamp is the training record's update field. It is not documented as timestamp index 8, and the menu only reads the record after a story-VM scan. Poking it would skip the handler's other writes. Not a substitute for `f_1F7330`.

## Nearby natives (verified enough to name, not enough to call for sleep)

| Native | Hash | RVA | Signature in profile / shard | What is actually known |
| :--- | :--- | :--- | :--- | :--- |
| `SCRIPT::_INVOKE_SCRIPT_THREAD_METHOD` | `0x57CD9BE02CC675FC` | `0x029CC430` | `i32,i32,u64->u64` (rage.tools exe-ghidra-medium). Impl cited as `0x029CD780`. | Same hash the in-game script-engine note calls `_CALL_SCRIPT_THREAD_METHOD`. Live note: `(thread id, method hash, object)`. The object is serialised like launch data. Delivering a captured object into the main script **after** that script exists was accepted. Sending one **before** the target script existed crashed the game. 130 ms, 260 ms, and 1200 ms after a start were stable. See `docs/re-deep/script-engine-and-mission-starts-1.0.2.1.md` section 1. |
| `SCRIPT::_SUBMIT_SCRIPT_EVENT` | `0xE220C2324E227F3C` | `0x04465310` | Profile cells disagree with the stub (`u64,u64->` vs 3 cells in handlers). | No payload in-tree maps event `5` or `0x00100002` to this native. |
| `SCRIPT::_SUBMIT_SCRIPT_EVENT_TO_THREAD` | `0x9B712EB409038D31` | `0x04465250` | `u64,u64,i32->` | Same gap. Thread and blob for `m18013` are unknown. |
| `SCRIPT::_CREATE_SCRIPT_ARGUMENT_PACKET` | `0x584E70EE794A16F5` | `0x029CC220` | `u64,b,u32->u64` | Builds a packet. A hand-built or cross-heap object crashes the dispatcher (type id `-1`). Same-session captured blobs only. |
| `SCRIPT::_NOTIFY_SCRIPT_STATE_EVENT` | `0x5778DF968A72F823` | `0x04460980` | `->` | Zero-arg state ping. Not the sleep event. |
| `CLOCK::SET_CLOCK_TIME` | `0x04D21127C5AD3A60` | `0x03CD69A0` | clock set | Already what the mod uses for the time skip. Does not write physique timestamp 8. |
| `CLOCK::_GET_DIFFERENCE_BETWEEN_NOW_AND_TIMESTAMP` | `0xB900CCD4D815908B` | `0x03CD1680` | timestamp to calendar parts | Can measure a 48-hour gap once the stamp is known. Does not write it. |
| `PLAYER::_GET_PLAYER_FITNESS_*` | several, RVAs `0x04500C70`–`0x04500DF0` | read fitness tables | Training levels, not the bed timestamp. |

`SCRIPT::_INVOKE_SCRIPT_THREAD_METHOD` is already in `sdk/luau/vise.d.luau` and `sdk/include/vise_natives.hpp`. A second wrapper that invents a thread id or a method hash for `f_1F7330` would ship an unverified call. The in-game note records a crash for that class of call.

Thread table (in-game, image-relative): `0x9DF7858`. Per thread, program `+0x270`, script hash `+0x2B8`, state `+0x344`, thread id `+0x348`. `GET_ID_OF_THIS_THREAD` inside the thread can disagree with the table id (one test: 41 vs 29). The sleep receiver's hash and id were not recorded.

## What has to be captured before a helper is safe

1. Arm a native recording and a launch-data / argument-object capture **before** using a bed (`docs/re-deep/script-engine-and-mission-starts-1.0.2.1.md` section 7). A capture armed after the sleep records nothing.
2. Sleep once in a real bed. Dump `gamemodes` and `shared` during the handler. They can unload within minutes.
3. From the log, take the call to `0x57CD9BE02CC675FC` (or `_SUBMIT_SCRIPT_EVENT` / `_SUBMIT_SCRIPT_EVENT_TO_THREAD` if that is what `m18013` actually hits). Record thread id, method hash, and the serialised object bytes.
4. Replay that object in the **same session**, only after the target thread is in state 2. Diff the save (or the live stamp) and confirm index 8 moved and `f_1F9369`'s 48-hour check clears.
5. Then a Luau helper may call the existing native with those documented arguments. No new hardcoded RVA. Objects from another session stay invalid.

Until that recording exists, Luau can keep doing time skip, fades, and vehicle shutdown. It cannot honestly clear protagonist tiredness.
