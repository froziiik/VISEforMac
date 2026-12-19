# Vehicle Forge add-on vehicles

A GLB or glTF file is a source model. VISE does not spawn that file. [Vehicle Forge](https://github.com/zexrox/vehicle-forge) compiles it into a native add-on package, and VISE registers, lists, and spawns that package. The startup VFS contract, the `vise-vfs` probe, the menu Add-on Vehicles page, and Luau discovery all read the same installed identity. Nothing from the game is shipped with these tools.

This path was upstreamed from **zexrox** ([vise-forge](https://github.com/zexrox/vise-forge), MIT, and [vehicle-forge](https://github.com/zexrox/vehicle-forge)). Editing stays in Vehicle Forge. VISE only consumes an installed package.

## Install

Stop the host before changing a package. Use a separate game copy. Vehicle Forge never runs the game executable while it scans.

1. In Vehicle Forge, import the GLB or glTF. Offline editing covers the mesh, materials, component assignments, and supported handling. A source check cannot certify stock collisions until a catalog is prepared.
2. Open **Local setup → Game Data & Resources** (or **Settings → Game Data & Resources**) and run **Scan and prepare** on an authorized `1.0.2.1` folder you control. Keep the matching `packs.rpf` and `levels.rpf` next to the executable. Independent handling also needs the matching `data.rpf`. **Partial setup** is enough to keep editing and not enough to compile a native package.
3. **Compile and install** with the host still stopped. That writes the session index and the native fragment set. Restart the host after the install so the startup probe can register the package. VISE Menu does not watch the folder. **Refresh Installed Add-ons** on the vehicle spawner re-reads the index and shows a package installed after the menu opened, without another launch. A row can appear before the model is registered.

The session index is UTF-8 `addons.tsv` under the process-local `VehicleForge` folder. On Windows that is:

```text
%LOCALAPPDATA%\VehicleForge\addons.tsv
```

A custom runner profile can use a different local application-data root. The legacy file `%LOCALAPPDATA%\VehicleSDKStudio\addons.tsv` is opened only when the current `VehicleForge\addons.tsv` is absent. An empty current file is authoritative. A read error does not fall back. Do not hand-edit the index to force a name onto the list, and do not treat the file as a script.

Each record is one line, three tab-separated fields. The menu keeps at most 256 valid rows:

| field | rule |
| :-- | :-- |
| model id | 1..48 bytes, `[a-z0-9_]` only |
| hash | 16 lowercase hex digits |
| display name | 1..400 bytes, the rest of the line |

The hash is the case-insensitive MurmurHash3-x64-128 low 64 bits of the model id (ASCII `A-Z` folded), written as 16 lowercase hex digits with no `0x` prefix. `vise.mm3_64` returns that same number as an uppercase `0x` string. A row whose hex does not match the recomputed hash is dropped. A repeated model id keeps the latest valid row. The menu lists the kept rows by display name, ASCII case-insensitive, and breaks ties by id. The validated reference vehicle is Forge Kestrel, model hash `0xb9b296cd940e3afe`.

Dropping a `.glb` or `.gltf` into `mods/stream/` does not create a vehicle. Loose RAGE resources under `mods/stream/` are a separate path, documented in [vfs-modding-guide.md](vfs-modding-guide.md).

## Startup VFS contract

Registration has to happen after the device exists and before startup readers run. A normal plugin `Init` is too late for that window, so the host and `vise-vfs` share an optional v1 startup table.

The host queries an already loaded module for `vise_vfs_query_startup_v1`, then resolves it with `vise_vfs_discover_startup_v1`. A null query or a table whose `version` is not `1` or whose `size` is smaller than the v1 struct means there is no callback. Discovery itself has no side effects. The returned function lives in that module. Discard it before the module unloads, and do not copy it across a module lifetime.

Call `filesystem_ready` only when the host owns a real filesystem barrier: device construction has finished, and startup readers have not been released. Being on the main thread is not that barrier. Do not call it under the loader lock. Hosts that cannot supply the barrier keep ordinary init and tick. Unknown hosts decline startup participation. A declined or missing phase-2 notification is not retried on another thread. The phase-2 notification and `filesystem_ready` are different calls. Phase 2 alone does not install the resolver.

| result | meaning |
| :-- | :-- |
| `VISE_VFS_NO_RUNTIME` | `vise-vfs` is not loaded |
| `VISE_VFS_NO_OVERRIDES` | loaded, and no loose overrides were requested |
| `VISE_VFS_ACTIVE` | the provider is installed |
| `VISE_VFS_UNAVAILABLE` | startup installation could not run |

`VISE_VFS_ACTIVE` means the provider installed. It does not mean the model is registered, the spawn will succeed, or the vehicle will drive. Keep the module loaded until every acquired reference and callback has finished. A provider can outlive the lookup that returned it, and a stream can outlive the call that opened it.

## What `vise-vfs` probes

On the Windows x64 `1.0.2.1` title image, the add-on probe reads the startup resource list Vehicle Forge installed and accepts the whole set or none of it. One bad row rejects the list. Linux and any host without this title image keep the normal init path and do not run this probe.

Every line is `name`, then whitespace, then a lowercase hex hash, with no extra field. The name is at most 80 bytes, drawn from `[a-z0-9_.]`, unique, and its only dot is the extension dot four bytes from the end. The probe then requires a closed set:

| file | type id | hash digits | required |
| :-- | :-- | :-- | :-- |
| `<stem>.zft` | `3` | 16 | yes |
| `<stem>_hi.zft` | `3` | 16 | yes |
| `<stem>_mid.zft` | `3` | 16 | yes |
| `<stem>_vehicleinfostr.zmt` | `11` | 8 | yes |
| `<stem>_handlinginfo.zmt` | `11` | 8 | only when present |

A stem missing `.zft`, `_hi.zft`, `_mid.zft`, or `_vehicleinfostr.zmt`, or any extra file that is not that stem's optional handling meta, rejects the whole list. Each file is bound at `common:/sdk_addons/<name>` and must already be a resource whose type and hash match that row. A stock streaming slot for the same type and hash fails the set. The probe registers a file only when that slot is empty. An installed index row can therefore exist before the model is registered. Check registration after launch. Do not rebuild the list by hand.

## Add-on Vehicles page

Open the menu with `F4` or `Insert`, then **Vehicle Menu** and the vehicle spawner. An **INSTALLED ADD-ONS** block is placed above Favorites and the stock classes. The block is a cached read of the session index, not a live directory watch. **Refresh Installed Add-ons**, at the bottom of that block, reloads `addons.tsv` and reports `Reloaded N add-on(s)`. The page rebuilds, so a package installed while the game is running shows up without another launch. Registration still happens at startup.

Each add-on gets three rows. `Delete last add-on` sits under those rows when the list is not empty. `Refresh Installed Add-ons` is always the last row of the block:

| row | what it does |
| :-- | :-- |
| `<display> / Spawn` | spawns it in front of you and leaves you on foot |
| `<display> / Spawn and enter` | spawns it and warps you into the driver seat with the engine on |
| `Check registration / <display>` | `STREAMING::IS_MODEL_VALID` and `STREAMING::IS_MODEL_A_VEHICLE`, both required |
| `Delete last add-on` | removes the newest add-on this menu still tracks |
| `Refresh Installed Add-ons` | re-reads `addons.tsv` and rebuilds this block |

Check registration before the first spawn. The row reports `<id> registered` only when both natives return true, and `<id> missing from native registry` otherwise. Spawn also refuses when natives are down, the vehicle spawner is not ready, another spawn or delete is still pending, or the local player is missing. A failed model check notifies `Invalid vehicle model`. The spawn point is 6 m in front of the player, or 9 m in front of the current vehicle, and 1 m up. It faces the same heading. An add-on spawn does not delete the previous vehicle. The request times out after 20 seconds.

Get in and drive before calling the spawn a success. Spawn and enter should leave you in the driver seat with the vehicle moving on its own. Two live add-ons must have different entity handles. Menu visibility is not drivability.

`Delete last add-on` applies only to the newest add-on the menu tracked. Exit first. The row refuses the delete when any seat from `-1` through `14` is occupied, when the handle is gone or now has a different model, when a spawn or delete is already pending, or when `ENTITY::DOES_ENTITY_BELONG_TO_THIS_SCRIPT` is false. A native delete can be deferred. Wait until that same handle is gone before treating the entity as removed. Never point this row at a stock car or at someone else's vehicle.

If the block lists no vehicles, the index had no valid rows, the file was not a regular file, or this process has no `VehicleForge` root. Use **Refresh Installed Add-ons** after a new install. If the name is listed and registration fails, stop at the startup result and the resource preparation. Do not copy another machine's cache in to paper over it.

## Luau discovery

Luau scripts can query installed Vehicle Forge add-ons through `vise.vehicle_addons.list()` and `vise.vehicle_addons.has(model_or_hash)`. It checks `VehicleForge/addons.tsv` under `mods/stream` (or `[vfs] stream_dir` in `vise-vfs.ini`), falling back in a live Windows game session to `%LOCALAPPDATA%\VehicleForge\addons.tsv` (and legacy `VehicleSDKStudio\addons.tsv` when absent). Each entry exposes `id`, `name`, `model`, `hash` (16 lowercase hex digits), `maker`, `category`, and `path`.

Discovery reads the session index, not the live native registry — confirm registration with the streaming natives before requesting the model:

```lua
local reported = false

vise.on_tick(function()
    if reported or not vise.native.available() then
        return
    end
    reported = true
    for _, addon in ipairs(vise.vehicle_addons.list()) do
        local model = "0x" .. addon.hash
        local valid = vise.native.call("STREAMING::IS_MODEL_VALID", "u64->b", model)
        local is_vehicle = vise.native.call("STREAMING::IS_MODEL_A_VEHICLE", "u64->b", model)
        if valid and is_vehicle then
            vise.log(addon.id .. " (" .. addon.name .. ") registered")
        else
            vise.log(addon.id .. " missing from native registry")
        end
    end
end)
```

`vise.vehicle_addons.has("forge_kestrel")` (or `"0xb9b296cd940e3afe"`) checks whether an add-on is present in the catalog by id, display name, hex hash, or exact integer hash up to `2^53`. `vise.mm3_64(id)` also computes the same 64-bit hash as an uppercase `0x` string. Spawning a model that passed both checks is the same queue as any other vehicle: load it, then `VISE::_CREATE_VEHICLE`. The steps and the busy-queue return values are in [luau-cookbook.md](luau-cookbook.md#putting-a-vehicle-in-the-world). Release the model once the vehicle is in the world. Track only entities your own script created, get out, and empty the seats before deleting.

## Credits

Native add-on startup VFS, discovery, and spawning were upstreamed from **zexrox** ([vise-forge](https://github.com/zexrox/vise-forge), MIT). The GLB/glTF compiler and package install are [Vehicle Forge](https://github.com/zexrox/vehicle-forge).
