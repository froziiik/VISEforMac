--!strict
-- VISE animation state machine: F8 wave, F9 toggle a layered wave, F10 reset.
-- Compile `zcd_write.py --smoke --out <runner>/mods/stream` first, then copy
-- this file and scripts/lib into the runner's watched scripts directory.
-- Idle leaves locomotion alone. Both gestures use the streamed wave_test clip.

local AnimGraph = require("anim_graph")
local Helpers = require("vise_helpers")

local graph = AnimGraph.new({
    name = "anim_state_machine_demo",
    default = "idle",
    params = {
        layered = { type = "boolean", default = false },
        energy = { type = "number", default = 1 },
    },
    states = {
        idle = {},
        wave = {
            clip = { dict = "vise_anim_smoke", name = "wave_test" },
            duration = 59 / 30,
            upper_body = true,
            secondary = true,
            blend_in = 0.2,
            blend_out = 0.25,
            on_enter = function()
                vise.log("anim_state_machine_demo: waving")
            end,
        },
        layered_wave = {
            clip = { dict = "vise_anim_smoke", name = "wave_test" },
            duration = 59 / 30,
            loop = true,
            rate = 0.65,
            upper_body = true,
            secondary = true,
            blend_in = 0.3,
            blend_out = 0.3,
            pose_overrides = {
                skel_r_hand = { rot = { x = 0, y = 0, z = 0.05, w = 0.998749 }, weight = 0.4, additive = true },
            },
        },
    },
    transitions = {
        { from = "idle", to = "wave", trigger = "wave", priority = 10 },
        { from = "wave", to = "idle", exit_time = 0.98 },
        { from = "*", to = "layered_wave", priority = 20, when = function(params: any, _seconds: number)
            return params.layered and params.energy > 0
        end },
        { from = "layered_wave", to = "idle", when = function(params: any, _seconds: number)
            return not params.layered or params.energy <= 0
        end },
    },
})

local bound: string? = nil

vise.on_tick(function(dt: number)
    local ped = Helpers.player_ped()
    if ped == nil then
        graph:stop()
        bound = nil
        return
    end
    if bound ~= ped or not graph:is_running() then
        graph:attach(ped)
        bound = ped
    end
    if vise.input.just_pressed("F8") then
        graph:trigger("wave")
    end
    if vise.input.just_pressed("F9") then
        graph:set_param("layered", not graph:get_param("layered"))
    end
    if vise.input.just_pressed("F10") then
        graph:set_param("layered", false)
        graph:stop()
        graph:attach(ped)
    end
    graph:step(dt)
end)

vise.on_unload(function()
    graph:destroy()
end)
