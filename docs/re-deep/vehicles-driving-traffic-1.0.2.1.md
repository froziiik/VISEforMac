# GTA VI `1.0.2.1` — Vehicles In Practice: Control Inputs, Driving Tasks, Rotation, Looks & Traffic Lights (In-Game Verified)

> **Build:** `1.0.2.1` (`game_scarlett_master.exe`, Xbox Series package), offline single player, sessions 2026-12-06 to 2026-12-11.
> **Scope:** what the vehicle natives and vehicle AI did when they were actually called or read in the running game: argument layouts, ranges, preconditions, crashes, numbers. Disassembly-only material is in [vehicle-physics-controls-1.0.2.1.md](./vehicle-physics-controls-1.0.2.1.md); this page adds the behaviour.
> **Addresses:** RVAs are title-image RVAs (image base `0x140000000`). `image+X` is the module base plus `X`. Heap addresses change every run; only layouts are given.
> **Tags:** `called` = native called from a mod or a debug port and the result seen or read back; `read` = memory read live while the game ran, nothing written; `seen` = observed on screen. Each row carries a date.

## 1. Handles and cells (what every row below assumes)

| Rule | Detail |
| :--- | :--- |
| One 8-byte cell per int, float, bool, model key | bool = non-zero int; floats in the low 32 bits. `called`, 2026-12-06/08 |
| A vehicle or ped handle is **two cells** | 16-byte reference, all zero = none. `called`, 2026-12-06/08 |
| A vec3 is **two cells** | x and y packed in the first cell, z in the low half of the second. `called`, 2026-12-06/08 |
| An out pointer is one cell | it must stay valid across the call. `called`, 2026-12-06/08 |
| `DELETE_VEHICLE` takes a pointer **to** the 16-byte reference | not the reference itself. `called`, 2026-12-06/08 |
| `REMOVE_BLIP` takes a pointer **to** the blip id | the id is a 32-bit int (kept in the low half of an 8-byte cell), not an entity reference; the call zeroes it. `called`, 2026-12-06/08 |

## 2. Reading who is in what

| Native | Hash | RVA | Finding |
| :--- | :--- | :--- | :--- |
| `PED::GET_VEHICLE_PED_IS_USING` | `0xE5D157829F6B52FE` | `0x04BF5050` | `(ped, false)` returns the vehicle the ped is in or entering. Works. `called`, 2026-12-06/08 |
| `PED::IS_PED_IN_ANY_VEHICLE` | `0xE2DA35F466854298` | `0x04BF5E90` | `(ped, false, false, false)` works as a plain in/out test. `called`, 2026-12-06/08 |
| `PED::IS_PED_GETTING_INTO_A_VEHICLE` | `0xA8DDB87144F9D4D4` | `0x04BF5B70` | `(ped)` true while a ped walks into a car. `called`, 2026-12-06/08 |
| `VEHICLE::GET_PED_IN_VEHICLE_SEAT` | `0x8F49AC9944BF22DD` | `0x04A85110` | `(veh, seat)`, seat `-1` = driver. Seats `-1..6` were looked up one by one. `called`, 2026-12-06/08 |
| `PED::SET_PED_INTO_VEHICLE` | `0x61E3F9C208A4F29D` | `0x04BF8EA0` | `(ped, veh, seat)` seats a ped at once; costs about 2 ms once. `called`, 2026-12-06/08 |
| `PED::CLEAR_PED_TASKS_IMMEDIATELY` | `0x834CDF67555CB075` | `0x044BD5C0` | `(ped, false, false)` takes a ped out of a car. `called`, 2026-12-06/08 |
| `TASK::TASK_ENTER_VEHICLE` | `0xB92F63573DF1AF55` | `0x04BFA020` | `(ped, veh, 5000, seat, 1.0, 0)` walks a ped to the door and in (timeout 5000 ms, speed 1.0). `called`, 2026-12-06/08 |
| `VEHICLE::SET_VEHICLE_ENGINE_ON` | `0x3465D18749B305EB` | `0x04A93160` | `(veh, true, true, false)` starts the engine of a freshly made car. `called`, 2026-12-06/08 |

## 3. Orientation and velocity

| Native | Hash | RVA | Finding |
| :--- | :--- | :--- | :--- |
| `ENTITY::GET_ENTITY_ROTATION` | `0x3CD34B701F635079` | `0x03C0A7B0` | `(ent, 2)` returns x = pitch, y = roll, z = heading, **in radians**; heading 0 faces +y. `called`, 2026-12-06/08 |
| `ENTITY::SET_ENTITY_ROTATION` | `0x0121BBE16337CEB2` | `0x03C14D00` | `(ent, vec3, order 2, false)`. **Setting a vehicle's rotation zeroes its velocity.** Always set velocity after the rotation. `called`, 2026-12-06/08 |
| `ENTITY::SET_ENTITY_HEADING` | | | Does **not** touch velocity, so it is the call to use for a pure turn while moving. `called`, 2026-12-06/08 |
| `ENTITY::SET_ENTITY_VELOCITY` | | | About 0.23 us per call, the dearest of the common entity calls (others 0.05-0.10 us, 200 calls each). `called`, 2026-12-06/08 |

Recipe, tilt a moving car without losing speed: read `GET_ENTITY_SPEED_VECTOR(veh, false)` first (relative = `false`, world frame; the only value we used), `SET_ENTITY_ROTATION(veh, (pitch, roll, yaw), 2, false)`, then `SET_ENTITY_VELOCITY(veh, saved)` in the same tick. Doing it in the other order leaves the car at rest.

## 4. Control inputs

| Native | Hash | RVA | Finding |
| :--- | :--- | :--- | :--- |
| `VEHICLE::TRY_GET_VEHICLE_CONTROL_INPUT_VALUE` | `0x2FB102F52A8CC950` | `0x03826A10` | `(veh, key, &out) -> bool`. Reads a driver's current input. Works for the four keys below. `called`, 2026-12-06/08 |
| `VEHICLE::_SET_VEHICLE_CONTROL_INPUT_FLOAT` | `0x67ECBD982B3D09A5` | `0x038268E0` | `(veh, key, value, 0)`; the key is a joaat of the input name. Turns the front wheels when held every frame (see section 11 for the override question). `called`, 2026-12-06/08 |
| `VEHICLE::_SET_VEHICLE_OVERRIDE_CONTROL_INPUTS` | `0x25E1A7CCE49C0CF5` | `0x04A94110` | `(veh, true)` takes the inputs over; a vehicle with no input is then **held still**. `called`, 2026-12-06/08 |
| `VEHICLE::_GET_VEHICLE_STEERING_ANGLE` | `0x44C7D18B3358FD04` | `0x04A87160` | `(veh) -> float`. Values read stayed inside -1..1. **Crashes on a vehicle with no driver** (section 5). The scale (1 = full lock, or radians) is **not confirmed**: see section 11. `called`, 2026-12-06/08 |

| Input | Key (joaat of the input name) | Seen |
| :--- | :--- | :--- |
| steering | `0x74D5E091` | full steer was about 0.33 rad of front-wheel angle on one car (a `comet7`) |
| throttle | `0xEA0151DC` | the pad's brake trigger reads as **negative** throttle |
| brake | `0x0E83633C` | |
| handbrake | `0x281E61A5` | |


## 5. Crash: steering angle on a driverless vehicle

`_GET_VEHICLE_STEERING_ANGLE` reads the vehicle's control-input block, which some world (crowd) vehicles lack. Called on a crowd car with **no driver**, the game died with an access violation reading `+0x1C` of a null block (`called`, seen once, early sessions 2026-12-06/08). The working rule was to call it only on a vehicle that has a driver (`GET_PED_IN_VEHICLE_SEAT(veh, -1)` returns a ped).

## 6. Driving tasks

| Native | Hash | RVA | Finding |
| :--- | :--- | :--- | :--- |
| `TASK::TASK_VEHICLE_DRIVE_STRAIGHT_TO_POINT` | `0x69A0F5D6F7600D04` | `0x044C9390` | `(ped, veh, point vec3, speed m/s, radius 2.0, 0, false)`. The ped really drives: throttle up to the speed, steering toward the point. About 3.75 us per call. `called`, 2026-12-06/08 |
| `TASK::TASK_VEHICLE_TEMP_ACTION` | `0x4CC61ED63BD62311` | `0x044CA420` | `(ped, veh, 27, ms)` brakes the vehicle to a stop for `ms`. `called`, 2026-12-06/08 |

Behaviour numbers:

- Re-issued every 300 ms toward a point about 1 s ahead (at least 4 m) of where the target moves, a driver followed a target on a 15 m circle at 10 m/s about 1.2 m behind it (worst 1.5 m); front wheels visibly turned into the curve. Stopped target (below 0.5 m/s): switch to `TASK_VEHICLE_TEMP_ACTION(…, 27, ms)`; the car stopped within 0.5 m of the mark. `called`, 2026-12-08
- A seated driver with **no task** brakes harder and harder over time; always keep a task on a seated driver you spawned. `seen`, 2026-12-06/08
- Getting in and out still works while the driving task is active. `called`, 2026-12-08

## 7. Making and removing vehicles

| Native | Hash | RVA | Finding |
| :--- | :--- | :--- | :--- |
| `VEHICLE::_CREATE_VEHICLE_FROM_SETUP_ASYNC` | `0xE964952958DEF7B3` | `0x04A80260` | 14 cells. Cells 0-11 are a 96-byte block: cell 0 model key (+0x00), cell 3 `0xFFFFFFFF00000000` (+0x18, so -1 at +0x1C), cell 4 position x and y (+0x20), cell 5 position z (+0x28), cell 6 heading radians (+0x30), cell 7 flags `0x10100` (+0x38), cell 10 `-1.0f` in its high half (+0x54), the rest 0. Cell 12 is 0 (meaning unknown). Cell 13 is the type token. Returns a task object, not a vehicle: status byte at +0x12 (5 = done), result reference at +0x28. A wrong type token crashes the game. `called`, 2026-12-06/08 |
| `VEHICLE::DELETE_VEHICLE` | `0x73B58F071DF56F62` | `0x04A80530` | **Crashes (0xC0000005) on world vehicles.** Fine on ones a script made. What worked: remove the occupants, `SET_ENTITY_AS_MISSION_ENTITY(e, true, true)`, then delete. Afterwards the car is gone from nearby lists at once while `DOES_ENTITY_EXIST` still reads true for that frame. 40-440 us each. `called`, 2026-12-06/08 |

Bulk: 390 peds and vehicles were made in 6 minutes with none failing, about 0.3 ms per tick for the set. `called`, 2026-12-06/08.

## 8. Looks (paint, livery, parts)

A vehicle's look is the set of **mod items** fitted to it, not a paint index. `called`, 2026-12-06/08.

| Native | Hash | RVA | Finding |
| :--- | :--- | :--- | :--- |
| `VEHICLE::GET_MOD_ITEMS_ON_VEHICLE` | `0xA94B764BC661FD57` | `0x04A844F0` | `(veh, &out)` writes a pointer to a script array into `out[0]`: `u32` count at `+0x08`, `u32` element size at `+0x10`, elements from `+0x28`, the item hash in the low 4 bytes of each element. Same array form as the nearby lists ([world-time-density, section 6](./world-time-density-1.0.2.1.md#6-nearby-lists)); copy it in the same tick. About 140 items per car. |
| `VEHICLE::ADD_MOD_ITEM_TO_VEHICLE` | `0xF8D9720AB9633C40` | `0x04A7E390` | `(veh, item, false)`; an item **replaces** whatever sits in its slot. |
| `VEHICLE::REMOVE_MOD_ITEM_FROM_VEHICLE` | `0xBAF45734DD937C4E` | `0x04A8CF40` | `(veh, item)` |
| `VEHICLE::GET_VEHICLE_DIRT_LEVEL` / `SET_VEHICLE_DIRT_LEVEL` | `0x08DEC77710F86AAA` / `0x116EA2F58A73CB9F` | `0x04A863A0` / `0x04A92AA0` | Dirt reads and writes as a float; copy it separately from the items. |

Two cars freshly spawned from one model differed in about 55 of about 140 items, so the same model does not mean the same look.

Recipe, copy one car's look onto another: read the source item list and dirt; on the target remove the items it has that the source lacks; add the source's items; set dirt; read the target's list back about 1.5 s later and repeat for missing items (3 rounds were enough); apply to at most 2 cars per tick to keep a frame short.

### Parts breaking off

Tested by crashing one police car (fragment type `montagne`, 58 pieces, 26 fitted parts) and watching its roof light bar (`cmn_siren_roofbar1_02`).

| Native | Hash | RVA | Finding |
| :--- | :--- | :--- | :--- |
| `VEHICLE::SET_VEHICLE_CAN_BREAK` | `0x4B9B99EE3A1262A6` | `0x04A922D0` | With `false` the light bar still fell off: it sets the vehicle's own fragment instance only. `called`, seen on screen, 2026-12-17 |
| `VEHICLE::_SET_VEHICLE_PART_CAN_BE_BROKEN_OFF` | `0x4206462198644846` | `0x02B79260` | With `false` the light bar still fell off. `called`, seen on screen, 2026-12-17 |
| `VISE::_SET_ENTITY_CAN_BREAK` | `0x5649534546524731` | | With `false` the light bar stayed on: it sets the 26 fitted parts' instances too. `called`, seen on screen, 2026-12-17 |

Each fitted part has a fragment instance of its own, with its own switches. The vehicle's instance points at its cache (`+0x170`); the cache heads a list of the parts' caches (`+0x488` first, then `+0x478` next), and a cache points back at its instance (`+0x100`). `read`, 2026-12-17.

## 9. Traffic lights

| Native | Hash | RVA | Finding |
| :--- | :--- | :--- | :--- |
| `VEHICLE::IS_VEHICLE_STOPPED_AT_TRAFFIC_LIGHTS` | `0xA6F8F9EADD35F464` | `0x04A8A900` | Means **held for a red light**, not "standing still". Its body returns `(driving record +0x198 == 2)`. `read`, 2026-12-08 |
| `MISC::GET_GAME_TIMER` | `0x582C0998B0981713` | `0x03E85810` | The signalled lights run off this timer (below). `read` and one write test, 2026-12-08 |

Driving record fields (found through the lookup the native's body uses; a record exists for an AI car whose slot byte `+0x30` is 2). `read`, 49 cars over 60 s, 2026-12-08:

| Offset | Meaning |
| :--- | :--- |
| `+0x198` | junction state: 0 go, 1 approaching, **2 held at a red line**, 4 no junction ahead (3 unclear; values above 4 were bad reads) |
| `+0x17C` | signed distance along the path to the stop line in metres, negative once past, `FLT_MAX` with no junction |
| `+0xF0` | the stop-line point (vec3) |
| `+0x15C` | colour of the light ahead: 0 green, 1 amber, 2 red (3 seen once) |

What the byte did: it turned 2 about 40 m before the line while the car still did 14-19 m/s, the car braked at about 3.6-4.1 m/s² and `+0x17C` reached about 0 at rest. At green the byte went back to 0 while the car was still at rest; it then pulled away at about 3 m/s². Treat it as "the AI is obeying a red", which leads both the stop and the start.

**The light clock.** Signalled junctions follow `GET_GAME_TIMER`. Game timer is a `u32` at `image+0xABBEF40`, written once per frame (`time += frame ms`).

| Finding | Detail |
| :--- | :--- |
| Period | one junction cluster turned green at timer mod 13500 ms within -25..+125 ms; full cycle 27 s, the crossing direction 13.5 s later. `read`, 200-300 s with 79-94 greens, 2026-12-08 |
| Colours | green near phase 0, amber about 10.2-10.65 s into the phase, red from 13.5 s (the other direction's green). `read`, 2026-12-08 |
| Per-junction offset | each signalled junction has its own constant offset; the colour looks computed on the fly, no stored light state was found. `read`, 2026-12-08 |
| Write test | adding `+6750` to the timer (738565 to 745315) left the lights locked to the timer; greens in the next 150 s (53) still fell at the same timer phase, no crash, no visible side effect. `called`, 2026-12-08 |
| Unsignalled stops | give-way style stop lines released at scattered phases. |

Consequence: shifting the timer by `n` ms shifts every signalled light by `n` ms; setting it to a known phase makes lights predictable to about 0.1 s. Anything else that stores timestamps will see the forward jump as a hitch.

## 10. AI car route (read-only)

All `read`, 2026-12-08, on cars driving ambient traffic; nothing was written.

| Fact | Detail |
| :--- | :--- |
| Mission type | `GET_ACTIVE_VEHICLE_MISSION_TYPE` returned 1 (cruise) for moving AI cars |
| Road node id | `u32` = region in the low 16 bits and index shifted left 16; `GET_NTH_CLOSEST_VEHICLE_NODE_ID_WITH_HEADING` gives it and `GET_VEHICLE_NODE_POSITION(id, &out)` turns it back into a position |
| Top AI task | a heap object with `+0x10` the vehicle slot, `+0x18` a child task (parent at child `+0x20`), `+0x20` the driving controller, and at **`+0x268`** a pointer to the route array. A parent task can wrap it: follow `+0x18` until the vtable matches |
| Route array | records from array `+0x10`, stride `0xA0`; +0x10 lane-centre point (vec3), +0x58 road node id, +0x68 target speed m/s (about 26.8 on a straight, 15.9 before a bend; cars ran about 15 % below it). About 35 points, about 350 m ahead, a moving window |
| Accuracy | projected on the route polyline cars stayed 0.0-0.7 m off the path after 1, 2 and 4 s |
| Finding the tasks | scan the heap in 0x1000-byte chunks for the top task's vtable (`image+0x66BE710`); a scan of the heap range took about 0.3 s and found about 45 moving cars |
| Not in the task | no commanded-speed field was found; speed is not stored there |

Pool slot position (peds and vehicles, slot size 0x100): packed position at `+0x70` (local f32 x, y, z) with a `u32` sector at `+0x7C`; **world = local + 32 × sector**, sector x the low int16, y the high int16. Checked exact on 12 parked cars against `where`. `read`, 2026-12-08.

## 11. Not confirmed

- **Steering-angle unit.** One note: values stayed in -1..1 with 1 = full lock, "not degrees". An older note calls the unit unsettled (radians or -1..1) and the wheel angle at full lock was about 0.33 rad on the tested car. Do not rely on either as the final scale.
- **Does the float setter need the override?** One note: `_SET_VEHICLE_CONTROL_INPUT_FLOAT` only works while the override is on, and the override alone holds the car still, so it cannot drive with it. A later note: held every frame **without** the override, it took effect while a ped sat at the wheel. Both were tested; the conditions differ and were not reconciled.
- Whether `+0x198 == 3` has a meaning, and what the `+0x15C == 3` value was.
- `TASK_LEAVE_ANY_VEHICLE` (`0xC090DDB8AFB2AB20`, RVA `0x044C7440`): the layout `(ped, 0, 0)` was only read from code. `CLEAR_PED_TASKS_IMMEDIATELY` is the tested way out.
- Dirt level scale (0..1 or other) was not measured in game.

## 12. See also

- [vehicle-physics-controls-1.0.2.1.md](./vehicle-physics-controls-1.0.2.1.md) — static layouts, handling, fuel, doors, lights
- [vehicle-paints-cosmetics-1.0.2.1.md](./vehicle-paints-cosmetics-1.0.2.1.md) — paint and cosmetic data
- [world-time-density-1.0.2.1.md](./world-time-density-1.0.2.1.md) — timers, pools and nearby lists
- [natives-verified-1.0.2.1.md](../natives-verified-1.0.2.1.md)
