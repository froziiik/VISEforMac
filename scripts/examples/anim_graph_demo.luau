--!strict
-- Example: VISE AnimGraph 3-state machine (idle -> wave -> salute) using
-- custom streamed .zcd clips via `scripts/lib/anim_graph.luau`.

local AnimGraph = require("anim_graph")

local graph = AnimGraph.new({
    name = "wave_demo",
    params = {
        do_wave = { type = "trigger" },
        saluting = { type = "boolean", default = false },
        energy = { type = "number", default = 0 },
    },
    default = "idle",
    states = {
        idle = {
            dict = "vise_anim_smoke",
            clip = "static_pose",
            loop = true,
            duration = 1.0,
        },
        wave = {
            dict = "vise_anim_smoke",
            clip = "wave_test",
            loop = false,
            duration = 2.0,
            upper_body = true,
            events = {
                {
                    t = 0.5,
                    name = "wave_peak",
                    fn = function()
                        vise.log("info", "anim_graph_demo: wave midpoint reached")
                    end,
                },
            },
        },
        salute = {
            dict = "vise_anim_smoke",
            clip = "salute_test",
            loop = true,
            rate = 0.6,
            duration = 1.3,
            upper_body = true,
        },
    },
    transitions = {
        {
            from = "idle",
            to = "wave",
            when = { { param = "do_wave" } },
            priority = 10,
        },
        {
            from = "wave",
            to = "idle",
            has_exit_time = true,
            exit_time = 0.95,
        },
        {
            from = "*",
            to = "salute",
            when = {
                { param = "saluting", op = "==", value = true },
                { param = "energy", op = ">=", value = 0.5 },
            },
            priority = 20,
        },
        {
            from = "salute",
            to = "idle",
            when = { { param = "saluting", op = "==", value = false } },
        },
    },
})

local started = false

vise.on_tick(function(dt: number)
    if not started then
        started = true
        graph:start(nil)
    end
    graph:tick(dt)
end)

vise.on_unload(function()
    graph:destroy()
end)
