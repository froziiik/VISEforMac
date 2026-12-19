#pragma once

#include <chrono>

namespace vise::compat {

enum class KeyboardPollAction { none, press, repeat, release };

// Reconcile physical input with messages per key. A temporary WndProc guard
// (Kerosene's text box) can stop messages at any time, including after a press.
// Messages win for a short grace period; they never disable polling permanently.
struct KeyboardPollState {
    using Clock = std::chrono::steady_clock;
    Clock::time_point first_seen{};
    Clock::time_point held_since{};
    Clock::time_point repeated_at{};
    Clock::time_point quiet_until{};

    KeyboardPollAction update(Clock::time_point now, bool down, bool was_down,
                              bool message_seen) noexcept
    {
        using namespace std::chrono_literals;
        if (message_seen) {
            *this = {};
            quiet_until = now + 25ms;
            return KeyboardPollAction::none;
        }
        if (now < quiet_until)
            return KeyboardPollAction::none;
        if (!down) {
            *this = {};
            return was_down ? KeyboardPollAction::release : KeyboardPollAction::none;
        }
        if (!was_down) {
            if (first_seen == Clock::time_point{}) {
                first_seen = now;
                return KeyboardPollAction::none;
            }
            if (now - first_seen < 25ms)
                return KeyboardPollAction::none;
            first_seen = {};
            held_since = now;
            repeated_at = {};
            return KeyboardPollAction::press;
        }
        if (held_since == Clock::time_point{})
            held_since = now;
        if (now - held_since >= 400ms &&
            (repeated_at == Clock::time_point{} || now - repeated_at >= 33ms)) {
            repeated_at = now;
            return KeyboardPollAction::repeat;
        }
        return KeyboardPollAction::none;
    }
};

} // namespace vise::compat
