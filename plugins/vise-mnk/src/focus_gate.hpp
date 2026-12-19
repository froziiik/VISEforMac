#pragma once

#include <cstdint>

namespace vise_mnk {

// WinUser.h RIDEV_* values. Literals keep this header free of Windows.h so the
// focus policy is unit-tested on every host, including Linux CI.
inline constexpr std::uint32_t kRawMouseInputSink = 0x00000100u;

// One poll-tick view of the inputs that decide sticky mouse-look and raw capture.
struct FocusGateInput {
    bool enabled = false;
    bool focused = false;
    bool physical_pad = false;
    bool menu_open = false;
    bool mouse_look_desired = false;
};

struct FocusGateDecision {
    // Disable and a physical pad drop the sticky flag. Alt-Tab does not.
    bool clear_mouse_look_desired = false;
    // True only while the sticky flag is still set and the game is in foreground gameplay.
    bool mouse_look_active = false;
    // ClipCursor follows mouse_look_active, so it is off whenever the window is unfocused.
    bool clip_cursor = false;
    // Register raw mouse only while focused, enabled, and no physical pad.
    bool raw_mouse_capture = false;
    // RIDEV_INPUTSINK when capturing (the message window is never the foreground hwnd).
    // Zero while unfocused or inactive: do not register INPUTSINK in that state.
    std::uint32_t raw_mouse_flags = 0u;
};

// Pure focus policy. Focus loss suppresses look and raw capture for that tick
// and leaves mouse_look_desired set so the next focused tick resumes it.
[[nodiscard]] constexpr FocusGateDecision decide_focus_gate(FocusGateInput in) noexcept {
    FocusGateDecision out{};
    out.clear_mouse_look_desired = (!in.enabled || in.physical_pad) && in.mouse_look_desired;
    const bool desired = out.clear_mouse_look_desired ? false : in.mouse_look_desired;
    out.mouse_look_active =
        in.enabled && !in.physical_pad && in.focused && !in.menu_open && desired;
    out.clip_cursor = out.mouse_look_active;
    out.raw_mouse_capture = in.enabled && !in.physical_pad && in.focused;
    out.raw_mouse_flags = out.raw_mouse_capture ? kRawMouseInputSink : 0u;
    return out;
}

// What the poll thread may do to the cursor and to Raw Input this tick.
// show_cursor and touch_f6_cursor_lock stay false: vise-mnk never calls
// ShowCursor and never handles the runner's F6 cursor-lock toggle.
// ClipCursor(nullptr) is allowed only as release_our_clip, and only when this
// plugin itself confined the cursor. A blanket ClipCursor(nullptr) on standby
// or shutdown unlocks a clip the runner installed.
struct MouseHookPolicy {
    bool register_raw_mouse = false;
    bool clip_cursor = false;
    bool show_cursor = false;
    bool release_our_clip = false;
    bool touch_f6_cursor_lock = false;
};

// native_runner_standby: auto-standby on a runner that already has native MnK
// (or the plugin is disabled). focus_wants_* come from decide_focus_gate.
// we_own_clip is true only after this plugin's ClipCursor(rect) succeeded.
[[nodiscard]] constexpr MouseHookPolicy decide_mouse_hook_policy(
    bool plugin_enabled,
    bool native_runner_standby,
    bool focus_wants_raw,
    bool focus_wants_clip,
    bool we_own_clip) noexcept {
    MouseHookPolicy out{};
    if (!plugin_enabled || native_runner_standby) {
        out.release_our_clip = we_own_clip;
        return out;
    }
    out.register_raw_mouse = focus_wants_raw;
    out.clip_cursor = focus_wants_clip;
    out.release_our_clip = we_own_clip && !focus_wants_clip;
    return out;
}

} // namespace vise_mnk
