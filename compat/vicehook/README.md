# ViceHook compatibility ABI

`vicehook_v020.h` extends the older versioned headers through ViceHook 0.20.0.
The DLL advertises `0x001400` / `0.20.0-compat`. `exports0200.inc` records all
196 upstream export names and their introduction versions. Existing ordinals
1–157 are preserved; 0.18.0–0.20.0 exports are appended at 158–201. C11
fixtures lock all public numeric constants and structure layouts.

The 0.16.0 text-label overrides keep a synchronized local cache and queue changes
for VISE's text-label natives on the game thread. The cache also retains original
label text for reads from other threads. Each plugin's overrides are restored on
reload. Text labels accept up to 511 UTF-8 bytes and 256 simultaneous overrides.

Prompts use the host game UI table, including an appended control-action entry.
`game-picture:` resolves pictures with an accessible source in that pipeline;
loading dictionaries return `-2`, and unavailable pictures return `-1`.
`pictureDictionaryLoad`, `uiPictureSwap`, and `uiPictureRestore` route through
the Game UI texture-set and picture-binding hooks with per-plugin cleanup on
reload.

Overlay drawing supports sub-rectangle blitting (`drawImagePart`) and cached
CPU signed-distance-field rendering (`drawImagePartSdf`) in Direct2D.
Timecycle variable overrides (`timecycleVarGet`/`Set`/`Clear`) bind to VISE's
`VISE::_GET_TIMECYCLE_VAR`, `VISE::_SET_TIMECYCLE_VAR_OVERRIDE`, and
`VISE::_CLEAR_TIMECYCLE_VAR_OVERRIDE` natives. `pedBoneRotationSet`/`Clear`
bridge into VISE's pose FK override service (`vise_anim_pose_api_v1`) and
`PED::GET_PED_BONE_INDEX`. `itemCount` resolves ped inventory quantities via
`INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED`,
`INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_WITH_ITEMID`, and wardrobe queries.
`moneyAdd` supports wallet, stash, and BuckMe checking (`VISE::_BANK_CREDIT`),
and `moneyGet` reads wallet, stash, and bank balances when available.
`inputClaim`/`inputRelease`/`inputConflicts`/`inputClaimsText` maintain a
thread-safe key-combo conflict registry with automatic per-plugin cleanup.

Audio uses Media Foundation and XAudio2, with camera-distance attenuation updated
on the game thread. Mapped PE images are checked before the optional core handoff.

`getHookFeature` answers only exact export names. As with upstream, a symbol's
presence does not promise that its game backend is available. Host-specific
surfaces without a verified VISE backend (entity-pool enumeration, outfit
snapshots, marker introspection, per-plugin timings, arbitrary inline detours,
present callbacks, vicerpf/streamed atlas jobs, shop/award mutations, raw script
internals, and engine symbol/field reflection) return their documented
unavailable values and report feature 0.
