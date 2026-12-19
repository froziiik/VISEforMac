--!strict
local T = require("vise_test")
local AnimGraph = require("anim_graph")

local FAKE_PED = "0123456789abcdef"

T.test("anim_graph runs param/trigger transitions, priority, timed events, and destroy cleanup", function()
    local played: { string } = {}
    local stopped = 0
    local events_hit: { string } = {}
    local log_order: { string } = {}

    AnimGraph.hooks = {
        play = function(_ped: any, dict: any, clip: any, _opts: any)
            table.insert(played, tostring(dict) .. "/" .. tostring(clip))
            return true
        end,
        stop = function(_ped: any)
            stopped += 1
            return true
        end,
        is_playing = function()
            return true
        end,
    }

    local g = AnimGraph.new({
        name = "test_graph",
        params = {
            go = { type = "trigger" },
            alert = { type = "boolean", default = false },
            speed = { type = "number", default = 0 },
        },
        default = "idle",
        states = {
            idle = {
                dict = "smoke",
                clip = "static_pose",
                loop = true,
                duration = 1.0,
                on_enter = function()
                    table.insert(log_order, "enter:idle")
                end,
                on_exit = function()
                    table.insert(log_order, "exit:idle")
                end,
            },
            wave = {
                dict = "smoke",
                clip = "wave_test",
                loop = false,
                duration = 1.0,
                on_enter = function()
                    table.insert(log_order, "enter:wave")
                end,
                on_exit = function()
                    table.insert(log_order, "exit:wave")
                end,
                events = {
                    {
                        t = 0.5,
                        name = "mid",
                        fn = function(_graph: any, info: any)
                            table.insert(events_hit, info.name .. "@" .. info.state)
                        end,
                    },
                },
            },
            sprint = {
                dict = "smoke",
                clip = "sprint_clip",
                loop = true,
                duration = 1.0,
                on_enter = function()
                    table.insert(log_order, "enter:sprint")
                end,
            },
        },
        transitions = {
            {
                from = "idle",
                to = "wave",
                when = { { param = "go" } },
                priority = 5,
            },
            {
                from = "wave",
                to = "idle",
                has_exit_time = true,
                exit_time = 0.9,
            },
            {
                from = "*",
                to = "sprint",
                when = {
                    { param = "alert", op = "==", value = true },
                    { param = "speed", op = ">", value = 2.0 },
                },
                priority = 20,
            },
        },
    })

    T.expect(g:start(FAKE_PED)):to_equal(true)
    T.expect(g:state()):to_equal("idle")
    T.expect(#played):to_equal(1)

    -- Trigger moves idle -> wave and consumes trigger.
    g:trigger("go")
    g:tick(0.1)
    T.expect(g:state()):to_equal("wave")

    -- Advancing past t=0.5 fires timed event once.
    g:tick(0.5)
    T.expect(#events_hit):to_equal(1)
    T.expect(events_hit[1]):to_equal("mid@wave")

    -- Advancing past exit_time=0.9 returns wave -> idle.
    g:tick(0.45)
    T.expect(g:state()):to_equal("idle")

    -- Higher-priority wildcard transition activates sprint when both conditions match.
    g:set_bool("alert", true)
    g:set_float("speed", 3.5)
    g:tick(0.1)
    T.expect(g:state()):to_equal("sprint")

    -- Destroy stops playback and ignores later ticks.
    g:destroy()
    T.expect(stopped >= 1):to_equal(true)
    g:tick(0.5)
    T.expect(g:state()):to_equal(nil)

    AnimGraph.hooks = {}
end)

local function case(name: string, fn: () -> ())
    T.test("anim_graph " .. name, function()
        AnimGraph.hooks = {}
        T.fake("ENTITY::DOES_ENTITY_EXIST", "b", true)
        local ok, err = pcall(fn)
        AnimGraph._dispatch_unload("removed")
        AnimGraph.hooks = {}
        if not ok then
            error(err, 0)
        end
    end)
end

local function silent_hooks(): any
    return {
        play = function() return { status = "unavailable" } end,
        stop = function() return true end,
    }
end

case("attach, parameters, predicates and force_state reset elapsed seconds", function()
    AnimGraph.hooks = silent_hooks()
    local g = AnimGraph.new({
        default = "idle",
        states = { idle = { loop = true, duration = 0.1 }, wave = { rate = 2, duration = 2 } },
        transitions = {
            { from = "idle", to = "wave", when = function(params: any, seconds: number)
                return params.speed > 2 and params.ready and seconds >= 0.25
            end },
        },
    })
    T.equal(g:set_param("speed", 3), true)
    T.equal(g:set_param("ready", true), true)
    T.equal(g:get_param("ready"), true)
    T.equal(g:attach(7), true)
    g:step(0.125)
    T.equal(g:current_state(), "idle")
    T.near(g:state_time(), 0.125)
    g:step(0.125)
    T.equal(g:current_state(), "wave")
    T.equal(g:state_time(), 0)
    g:step(0.25)
    T.near(g:state_time(), 0.25)
    T.near(g:phase(), 0.25)
    T.equal(g:force_state("idle"), true)
    T.equal(g:state_time(), 0)
    T.equal(g:force_state("missing"), false)
    T.equal(g:current_state(), "idle")
    g:stop()
    T.equal(g:state_time(), 0)
    T.equal(g:current_state(), nil)
    T.equal(g:attach(7), true)
    g:destroy()
    T.equal(g:attach(7), false)
    T.equal(g:set_param("speed", 1), false)
end)

case("trigger gates AND predicates and exit time and only winning triggers are consumed", function()
    AnimGraph.hooks = silent_hooks()
    local g = AnimGraph.new({
        default = "idle",
        states = { idle = { duration = 1 }, low = {}, high = {} },
        transitions = {
            { from = "idle", to = "low", trigger = "low", priority = 1 },
            { from = "*", to = "high", trigger = "go", exit_time = 0.5, priority = 2,
                when = function(p: any) return p.ready end },
        },
    })
    g:set_param("ready", false)
    g:attach(7)
    g:trigger("go")
    g:step(0.25)
    T.equal(g:current_state(), "idle")
    g:step(0.25)
    T.equal(g:current_state(), "idle")
    T.equal(g:is_triggered("go"), true)
    g:set_param("ready", true)
    g:trigger("low")
    g:step(0)
    T.equal(g:current_state(), "high")
    T.equal(g:is_triggered("go"), false)
    T.equal(g:is_triggered("low"), true)
end)

case("equal priority uses specific from then declaration order", function()
    AnimGraph.hooks = silent_hooks()
    local g = AnimGraph.new({
        default = "idle", states = { idle = {}, a = {}, b = {}, c = {} },
        transitions = {
            { from = "*", to = "c" },
            { from = "idle", to = "a" },
            { from = "idle", to = "b" },
        },
    })
    g:attach(7)
    g:step(0)
    T.equal(g:current_state(), "a")
end)

case("exit_time alone auto transitions including a crossed loop window", function()
    AnimGraph.hooks = silent_hooks()
    for _, loop in ipairs({ false, true }) do
        local g = AnimGraph.new({
            default = "wave", states = { idle = {}, wave = { loop = loop, duration = 0.5 } },
            transitions = { { from = "wave", to = "idle", exit_time = 0.8 } },
        })
        g:attach(7)
        g:step(0.25)
        T.equal(g:current_state(), "wave")
        g:step(0.4) -- Loop lands before 0.8 but crossed the threshold.
        T.equal(g:current_state(), "idle")
        g:destroy()
    end
end)

case("clip descriptors pass exact playback flags and blend durations, stop converts rate", function()
    local played: any = nil
    local stopped: any = nil
    AnimGraph.hooks = {
        play = function(ped: any, dict: any, clip: any, opts: any)
            played = { ped, dict, clip, opts }
            return { status = "playing" }
        end,
        stop = function(_ped: any, dict: any, _clip: any, blend: any)
            if dict ~= nil then stopped = blend end
            return true
        end,
    }
    local g = AnimGraph.new({ states = {
        wave = { clip = { dict = "vise_anim_smoke", name = "wave_test" },
            rate = 0.5, loop = true, upper_body = true, secondary = true, blend_in = 0.2, blend_out = 0.5 },
    } })
    g:attach(7)
    T.equal(played[1], 7)
    T.equal(played[2], "vise_anim_smoke")
    T.equal(played[3], "wave_test")
    T.equal(played[4], { rate = 0.5, loop = true, upper_body = true, secondary = true, blend_in = 0.2, blend_out = 0.5, timeout = 5 })
    g:stop()
    T.near(stopped, 2)
end)

case("pose overrides clear on transition, detach, ped replacement and idempotent destroy", function()
    local poses: { [any]: any } = {}
    local cleared: { any } = {}
    local stops = 0
    local hooks = silent_hooks()
    hooks.pose_set = function(ped: any, bone: any, opts: any)
        poses[ped] = poses[ped] or {}
        poses[ped][bone] = opts
        return true
    end
    hooks.pose_clear = function(ped: any)
        poses[ped] = nil
        table.insert(cleared, ped)
        return true
    end
    hooks.stop = function() stops += 1 return true end
    AnimGraph.hooks = hooks
    local rot = { x = 0, y = 0, z = 0.2, w = 0.98 }
    local g = AnimGraph.new({ default = "wave", states = {
        wave = { dict = "smoke", clip = "wave_test", upper_body = true,
            pose_overrides = { skel_r_hand = { rot = rot, pos = { x = 0.1 }, weight = 0.6 } } },
        idle = {},
    } })
    rot.z = 0.9 -- Compiled pose data is independent from the definition.
    g:attach(7)
    T.near(poses[7].skel_r_hand.rot.z, 0.2)
    T.near(poses[7].skel_r_hand.weight, 0.6)
    g:force_state("idle")
    T.equal(poses[7], nil)
    g:force_state("wave")
    T.equal(g:set_ped(8), true)
    T.equal(poses[7], nil)
    T.truthy(poses[8])
    g:attach(nil)
    T.equal(poses[8], nil)
    T.equal(g:is_running(), false)
    g:attach(7)
    g:destroy()
    local count = #cleared
    local stop_count = stops
    g:destroy()
    g:step(1)
    T.equal(#cleared, count)
    T.equal(stops, stop_count)
    T.equal(poses[7], nil)
end)

case("pose composition preserves other active layers and later layers win", function()
    local poses: any = {}
    local hooks = silent_hooks()
    hooks.pose_set = function(_ped: any, bone: any, opts: any) poses[bone] = opts return true end
    hooks.pose_clear = function() poses = {} return true end
    AnimGraph.hooks = hooks
    local g = AnimGraph.new({ layers = {
        { name = "base", states = { idle = { pose_overrides = {
            skel_head = { rot = { w = 1 } }, skel_r_hand = { weight = 0.2, rot = { w = 1 } },
        } } } },
        { name = "upper", upper_body = true, default = "wave", states = {
            wave = { pose_overrides = { skel_r_hand = { weight = 0.8, rot = { w = 1 } } } }, idle = {},
        } },
    } })
    g:attach(7)
    T.truthy(poses.skel_head)
    T.near(poses.skel_r_hand.weight, 0.8)
    g:force_state("idle", "upper")
    T.truthy(poses.skel_head)
    T.near(poses.skel_r_hand.weight, 0.2)
end)

case("pose calls convert binary handles to exact u64 hex ids", function()
    local bytes = buffer.create(16)
    buffer.writeu32(bytes, 0, 0xabcdef01)
    buffer.writeu32(bytes, 4, 0x12345678)
    local set_ped, clear_ped = nil, nil
    local hooks = silent_hooks()
    hooks.pose_set = function(ped: any) set_ped = ped return true end
    hooks.pose_clear = function(ped: any) clear_ped = ped return true end
    AnimGraph.hooks = hooks
    local g = AnimGraph.new({ states = { a = { pose_overrides = {
        skel_r_hand = { rot = { w = 1 } },
    } } } })
    g:attach(buffer.tostring(bytes))
    T.equal(set_ped, "0x12345678abcdef01")
    g:destroy()
    T.equal(clear_ped, set_ped)
end)

case("ped loss stops playback and clears owned poses", function()
    local exists = true
    local clears, stops = 0, 0
    local hooks = silent_hooks()
    hooks.ped_exists = function() return exists end
    hooks.pose_set = function() return true end
    hooks.pose_clear = function() clears += 1 return true end
    hooks.stop = function() stops += 1 return true end
    AnimGraph.hooks = hooks
    local g = AnimGraph.new({ states = { wave = { dict = "smoke", clip = "wave_test",
        pose_overrides = { skel_r_hand = { rot = { w = 1 } } },
    } } })
    g:attach(7)
    exists = false
    g:step(0.1)
    T.equal(g:current_state(), nil)
    T.equal(clears, 1)
    T.truthy(stops > 0)
    local stopped = stops
    g:step(1)
    T.equal(stops, stopped)
    exists = true
    T.equal(g:attach(8), true)
end)

case("offline pose stubs and queued playback allow logical trigger transitions", function()
    local errors: { string } = {}
    local g = AnimGraph.new({ default = "a", states = {
        a = { clip = { dict = "absent_custom", name = "wave" }, pose_overrides = { skel_r_hand = { rot = { w = 1 } } } },
        b = {},
    }, transitions = {
        { from = "a", to = "b", exit_time = 0.25 },
        { from = "a", to = "b", trigger = "skip", priority = 1 },
    },
        on_error = function(_where: string, err: string) table.insert(errors, err) end,
    })
    T.equal(g:attach(7), true)
    g:step(0.25)
    g:trigger("skip")
    g:step(0)
    T.equal(g:current_state(), "b")
    g:force_state("a")
    T.fake("ENTITY::DOES_ENTITY_EXIST", "b", false)
    g:step(0.1)
    T.equal(g:current_state(), nil)
    g:destroy()
    T.equal(errors, {})
end)

case("queued clips wait for playback and infer custom duration from metadata", function()
    local playing = false
    local hooks = silent_hooks()
    hooks.play = function() return { status = "queued" } end
    hooks.is_playing = function() return playing end
    hooks.list_custom = function()
        return { { name = "smoke", clips = { { name = "wave", duration = 2 } } } }
    end
    AnimGraph.hooks = hooks
    local g = AnimGraph.new({ default = "wave", states = {
        wave = { clip = { dict = "smoke", name = "wave" } }, idle = {},
    }, transitions = { { from = "wave", to = "idle", exit_time = 0.5 } } })
    g:attach(7)
    g:step(1)
    g:step(1)
    T.equal(g:phase(), 0)
    T.equal(g:current_state(), "wave")
    playing = true
    g:step(0.5)
    T.near(g:phase(), 0.25)
    g:step(0.5)
    T.equal(g:current_state(), "idle")
end)

case("stopping a state without a clip leaves other playback alone", function()
    local stops = 0
    local hooks = silent_hooks()
    hooks.stop = function(_ped: any, dict: any, clip: any)
        T.truthy(dict ~= nil and clip ~= nil)
        stops += 1
        return true
    end
    AnimGraph.hooks = hooks
    local g = AnimGraph.new({ states = { idle = {} } })
    g:attach(7)
    g:stop()
    T.equal(stops, 0)
    g:attach(7)
    g:set_ped(8)
    g:destroy()
    T.equal(stops, 0)
end)

case("queued timeout falls back safely and legacy predicate getters consume triggers", function()
    local hooks = silent_hooks()
    hooks.play = function() return { status = "queued" } end
    hooks.is_playing = function() return false end
    AnimGraph.hooks = hooks
    local g = AnimGraph.new({ default = "a", states = {
        a = { dict = "absent", clip = "absent", duration = 1 }, b = {}, c = {},
    }, transitions = {
        { from = "a", to = "b", exit_time = 1 },
        { from = "b", to = "c", when = function(old_graph: any)
            return old_graph:get_bool("ready") and old_graph:is_triggered("go")
        end },
    } })
    g:set_param("ready", true)
    g:attach(7)
    for _ = 1, 4 do g:step(1) end
    T.equal(g:current_state(), "a")
    g:step(1)
    T.equal(g:current_state(), "b")
    g:trigger("go")
    g:step(0)
    T.equal(g:current_state(), "c")
    T.equal(g:is_triggered("go"), false)
end)

case("invalid dt, handles, parameters and malformed conditions fail safely", function()
    AnimGraph.hooks = silent_hooks()
    local g = AnimGraph.new({ default = "a", states = { a = {}, b = {} }, transitions = {
        { from = "a", to = "b", when = { { param = "ready" }, { wrong = "condition" } } :: any },
    }, on_error = function() end })
    T.equal(g:attach(0), false)
    T.equal(g:attach(""), false)
    T.equal(g:attach(string.rep("\0", 16)), false)
    g:attach(7)
    g:set_param("ready", true)
    T.equal(g:set_param("speed", 0 / 0), false)
    T.equal(g:set_param("speed", math.huge), false)
    T.equal(g:set_param("speed", "fast"), false)
    T.equal(g:set_param("", 1), false)
    g:step(-1)
    g:step(0 / 0)
    g:step(math.huge)
    T.equal(g:state_time(), 0)
    T.equal(g:current_state(), "a")
    g:step(100)
    T.equal(g:state_time(), 1)
end)

case("callback failures and reentry do not skip cleanup or exit twice", function()
    AnimGraph.hooks = silent_hooks()
    local exits, errors = 0, 0
    local g = AnimGraph.new({ default = "a", states = {
        a = { on_enter = function(graph: any)
            T.equal(graph:force_state("b"), false)
            T.equal(graph:attach(8), false)
            error("enter failure")
        end, on_exit = function(graph: any)
            exits += 1
            graph:destroy()
        end },
        b = {},
    }, on_error = function() errors += 1 end })
    T.equal(g:attach(7), true)
    T.equal(errors, 1)
    T.equal(g:force_state("b"), false)
    T.equal(exits, 1)
    T.equal(g:current_state(), nil)
    T.equal(g:attach(8), false)
end)

case("pose errors, malformed poses and unload always release ownership", function()
    local clears, errors = 0, 0
    local hooks = silent_hooks()
    hooks.pose_set = function() error("pose set failure") end
    hooks.pose_clear = function() clears += 1 return false end
    AnimGraph.hooks = hooks
    local g = AnimGraph.new({ states = { a = { pose_overrides = {
        skel_r_hand = { rot = { w = 1 } }, skel_head = { rot = { x = math.huge } },
    } } }, on_error = function() errors += 1 end })
    g:attach(7)
    T.equal(errors, 2) -- One invalid definition and one failed service call.
    AnimGraph._dispatch_unload("shutdown")
    T.equal(clears, 1)
    T.equal(g:current_state(), nil)
    T.equal(g:attach(7), false)
    T.equal(AnimGraph.live_count(), 0)
end)

case("scale passes through and smoothstep eases pose weight across blend_in", function()
    local played: any = nil
    local poses: any = {}
    local hooks = silent_hooks()
    hooks.play = function(_ped: any, _dict: any, _clip: any, opts: any)
        played = opts
        return { status = "playing" }
    end
    hooks.pose_set = function(_ped: any, bone: any, opts: any)
        poses[bone] = opts
        return true
    end
    hooks.pose_clear = function()
        poses = {}
        return true
    end
    AnimGraph.hooks = hooks
    local g = AnimGraph.new({ states = { wave = {
        dict = "vise_anim_smoke", clip = "wave_test", blend_in = 0.4, ease = "smoothstep",
        pose_overrides = {
            skel_head = { scale = 1.25 },
            skel_r_hand = { scale = { x = 1.5, y = 2, z = 0.5 }, weight = 0.8 },
        },
    } } })
    g:attach(7)
    T.equal(played.ease, "smoothstep")
    T.near(poses.skel_head.scale.x, 1.25)
    T.near(poses.skel_head.scale.y, 1.25)
    T.near(poses.skel_head.scale.z, 1.25)
    T.near(poses.skel_r_hand.scale.x, 1.5)
    T.near(poses.skel_r_hand.scale.y, 2)
    T.near(poses.skel_r_hand.scale.z, 0.5)
    T.near(poses.skel_r_hand.weight, 0)
    g:step(0.2)
    T.near(poses.skel_r_hand.weight, 0.4)
    g:step(0.2)
    T.near(poses.skel_r_hand.weight, 0.8)
    T.near(poses.skel_head.scale.z, 1.25)
end)

case("partial or non-finite scale is skipped and a 3-array scale is kept", function()
    local warnings = 0
    local poses: any = {}
    local hooks = silent_hooks()
    hooks.pose_set = function(_ped: any, bone: any, opts: any)
        poses[bone] = opts
        return true
    end
    AnimGraph.hooks = hooks
    local g = AnimGraph.new({
        states = { a = { pose_overrides = {
            skel_head = { scale = { 1.5, 2, 0.5 } },
            skel_spine = { scale = { x = 1 } },
            skel_neck = { scale = "big" },
        } } },
        on_error = function() warnings += 1 end,
    })
    g:attach(7)
    T.near(poses.skel_head.scale.y, 2)
    T.equal(poses.skel_spine, nil)
    T.equal(poses.skel_neck, nil)
    T.equal(warnings, 2)
    g:destroy()
end)

case("unknown ease falls back to linear and omits the play option", function()
    local played: any = nil
    local warnings = 0
    local hooks = silent_hooks()
    hooks.play = function(_ped: any, _dict: any, _clip: any, opts: any)
        played = opts
        return { status = "playing" }
    end
    AnimGraph.hooks = hooks
    local g = AnimGraph.new({
        states = { a = { dict = "d", clip = "c", ease = "bounce" } },
        on_error = function() warnings += 1 end,
    })
    g:attach(7)
    T.equal(played.ease, nil)
    T.equal(warnings, 1)
end)

case("cancel returns to the previous state once and leaves parameters", function()
    AnimGraph.hooks = silent_hooks()
    local g = AnimGraph.new({
        default = "idle",
        params = { energy = { type = "number", default = 1 } },
        states = { idle = {}, wave = {} },
        transitions = { { from = "idle", to = "wave", trigger = "go" } },
    })
    g:attach(7)
    T.equal(g:cancel(), false)
    g:set_param("energy", 3)
    g:trigger("go")
    g:step(0)
    T.equal(g:current_state(), "wave")
    T.equal(g:cancel(), true)
    T.equal(g:current_state(), "idle")
    T.equal(g:get_param("energy"), 3)
    T.equal(g:cancel(), false)
    T.equal(g:current_state(), "idle")
end)

case("restore rewinds snapshotted params and defaults without dropping later params", function()
    AnimGraph.hooks = silent_hooks()
    local g = AnimGraph.new({
        default = "idle",
        params = {
            energy = { type = "number", default = 1 },
            saluting = { type = "boolean", default = false },
            hold = { type = "trigger" },
        },
        states = { idle = {}, wave = {} },
        transitions = { { from = "idle", to = "wave", trigger = "go" } },
    })
    T.equal(g:restore(), false)
    g:attach(7)
    g:set_param("energy", 4)
    g:set_param("saluting", true)
    g:set_param("extra", 9)
    g:trigger("hold")
    g:trigger("later")
    g:trigger("go")
    g:step(0)
    T.equal(g:current_state(), "wave")
    T.equal(g:restore(), true)
    T.equal(g:current_state(), "idle")
    T.equal(g:get_param("energy"), 1)
    T.equal(g:get_param("saluting"), false)
    T.equal(g:is_triggered("hold"), false)
    T.equal(g:is_triggered("later"), true)
    T.equal(g:get_param("extra"), 9)
    T.equal(g:cancel(), false)
    T.equal(g:is_running(), true)
end)
