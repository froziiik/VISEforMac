# ViceHook compatibility ABI

`vicehook_v017.h` extends the older versioned headers. The DLL advertises
`0x001100` / `0.17.0-compat`. `exports0170.inc` records all 152 upstream export
names and their introduction versions. Existing ordinals 1?86 are preserved;
later exports are appended. The C11 fixture locks all public numeric constants
and the structure layouts.

The 0.16.0 text-label overrides keep a synchronized local cache and queue changes
for VISE's text-label natives on the game thread. The cache also retains original
label text for reads from other threads. Each plugin's overrides are restored on
reload. Text labels accept up to 511 UTF-8 bytes and 256 simultaneous overrides.

Prompts use the host game UI table, including an appended control-action entry.
`game-picture:` resolves pictures with an accessible source in that pipeline;
loading dictionaries return `-2`, and unavailable pictures return `-1`.
Audio uses Media Foundation and XAudio2, with camera-distance attenuation updated
on the game thread. Mapped PE images are checked before the optional core handoff.

`getHookFeature` answers only exact export names. As with upstream, a symbol's
presence does not promise that its game backend is available. The host currently
has no compatibility backend for entity-pool enumeration, outfit snapshots,
marker introspection, per-plugin timings, arbitrary inline detours, present
callbacks, separate account balances, or vicerpf jobs. Those optional exports
return their documented unavailable values and report feature 0.
