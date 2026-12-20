# `re-deep` index (GTA VI Xbox Series `1.0.2.1`)

One line per report. **Static** reports come from disassembly. **In game** reports record what happened when the natives were called in a running game (offline single player, 2026-12), with how each finding was checked and the date. Most static reports link to the in-game ones that cover the same natives.

## Adding to this folder

- Static result: add it to the matching report or write a new `<topic>-1.0.2.1.md`.
- Tested result: add a dated row to the matching report and say how you checked it: called and read back, seen on screen, or read from memory. If it crashed or hung the game, say so in bold.
- Add the report here with one line. No game dumps, binaries or assets (see [CONTRIBUTING.md](../../CONTRIBUTING.md)).

## Reports

| Report | Kind | Covers |
| :--- | :--- | :--- |
| [entity-lifecycle](entity-lifecycle-1.0.2.1.md) | in game | async create, task objects, type tokens, deleting, reuse hazard, pools |
| [world-doors](world-doors-1.0.2.1.md) | in game | door registry, record layout, unlocking from a script |
| [blips-and-cash](blips-and-cash-1.0.2.1.md) | in game | blip styles that draw, robbery cash props |
| [ambient-speech](ambient-speech-1.0.2.1.md) | in game | triggering and forcing ambient ped speech; `SubtitleData` bottom-center subtitles (`VISE::_SHOW_SUBTITLE`) and per-line viseme clips |
| [skeleton-pose](skeleton-pose-1.0.2.1.md) | in game | writing ped pose, what gets overwritten |
| [outfits-and-peds-tasks](outfits-and-peds-tasks-1.0.2.1.md) | in game | outfit natives, ped tasks, ragdoll, shooting |
| [vehicles-driving-traffic](vehicles-driving-traffic-1.0.2.1.md) | in game | control inputs, driving tasks, rotation, traffic lights |
| [world-time-density](world-time-density-1.0.2.1.md) | in game | time scale, pause, clock, density, pools |
| [script-engine-and-mission-starts](script-engine-and-mission-starts-1.0.2.1.md) | in game | starting scripts and missions from code, threads, recording |
| [issue-244-sleep-recovery-audit](issue-244-sleep-recovery-audit.md) | audit | bed tiredness is a managed-script handler; no verified Luau call yet |
| [stage-tables](stage-tables-1.0.2.1.md) | offline, with in-game starts | stage 1 hash of 99 of the 105 mission scripts; 29 tested in game, 25 of them at stage 1 |
| [reverse-engineering-methods](reverse-engineering-methods-1.0.2.1.md) | method | how-tos that worked: memory tables, call recording, stage tables |
| [ped-spawning-population](ped-spawning-population-1.0.2.1.md) | static | ped spawning, population |
| [vehicle-physics-controls](vehicle-physics-controls-1.0.2.1.md) | static | vehicle physics and controls |
| [ped-flags-anims-tasks](ped-flags-anims-tasks-1.0.2.1.md) | static | ped flags, animations, tasks |
| [wardrobe-ped-models](wardrobe-ped-models-1.0.2.1.md) | static | ped models, wardrobe |
| [law-peds-world](law-peds-world-1.0.2.1.md) | static | law system, world peds |
| [weather-time-water](weather-time-water-1.0.2.1.md) | static | weather, wind, clock and time, water and ocean |
| [cam-hud-streaming](cam-hud-streaming-1.0.2.1.md), [explosions-radio-weapons](explosions-radio-weapons-1.0.2.1.md), [interiors-props-timecycles](interiors-props-timecycles-1.0.2.1.md), [inventory-weapons-combat](inventory-weapons-combat-1.0.2.1.md), [player-swap-and-mods](player-swap-and-mods-1.0.2.1.md), [vehicle-paints-cosmetics](vehicle-paints-cosmetics-1.0.2.1.md), [zones-pathfind-scripts](zones-pathfind-scripts-1.0.2.1.md) | static | camera and HUD, explosions and weapons, interiors, inventory (`CInventory::Ext4` wardrobe, `HUD_SHOP_MENU`, `CPhotoManager`), player swap, paints, zones and scripts |

Native-name discovery and file-system reports (`discovered-unnamed-natives*`, `promotion-candidates-v0.3`, `rage9-fidevice-vfs`, `scarlett-1.0.2.1-assets`) are generated or file-format reports and are not listed.
