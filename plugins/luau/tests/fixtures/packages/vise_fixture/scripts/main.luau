-- Offline fixture for the one-folder package tests: entry, package module,
-- read-only vise.mod, package storage id, and an assets folder.
local core = require("@/core")
assert(type(core) == "table" and core.marker == "fixture-core")

assert(vise.mod.id == "vise_fixture")
assert(vise.mod.name == "Luau Fixture")
assert(vise.mod.version == "0.1.0")
assert(vise.mod.entry == "scripts/main.luau")
local ok = pcall(function()
    vise.mod.id = "changed"
end)
assert(not ok, "vise.mod must be read-only")

local runs = (vise.storage.get("runs") or 0) + 1
assert(vise.storage.set("runs", runs))
vise.log("fixture loaded " .. tostring(runs))

vise.on_tick(function()
    vise.log("fixture tick")
end)
