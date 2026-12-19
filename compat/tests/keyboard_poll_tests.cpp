#include <vise/compat/keyboard_poll.hpp>

#include <cstdio>
#include <initializer_list>

int main()
{
    using namespace std::chrono_literals;
    using State = vise::compat::KeyboardPollState;
    using Action = vise::compat::KeyboardPollAction;
    const auto at = State::Clock::time_point{} + 1s;
    int failures = 0;
    const auto check = [&](bool ok) { if (!ok) ++failures; };

    State letter{};
    // A window message has reached the bridge before Kerosene opens its guard.
    check(letter.update(at, true, true, true) == Action::none);
    check(letter.update(at + 10ms, false, true, false) == Action::none);
    // The guard now eats both releases and presses. Polling still reconciles them.
    check(letter.update(at + 30ms, false, true, false) == Action::release);
    check(letter.update(at + 40ms, true, false, false) == Action::none);
    check(letter.update(at + 65ms, true, false, false) == Action::press);
    check(letter.update(at + 80ms, true, true, false) == Action::none);
    check(letter.update(at + 465ms, true, true, false) == Action::repeat);
    check(letter.update(at + 480ms, true, true, false) == Action::none);
    check(letter.update(at + 500ms, true, true, false) == Action::repeat);
    check(letter.update(at + 510ms, false, true, false) == Action::release);

    // Backspace, Enter and Escape have independent state and remain usable
    // while the game is blocked; block flags never enter the handler's sampler.
    for (int vk : {8, 13, 27}) {
        (void)vk;
        State key{};
        check(key.update(at, true, false, false) == Action::none);
        check(key.update(at + 25ms, true, false, false) == Action::press);
        // A late duplicate message wins this frame and resets synthetic repeat.
        check(key.update(at + 30ms, true, true, true) == Action::none);
        check(key.update(at + 60ms, true, true, false) == Action::none);
        check(key.update(at + 70ms, false, false, true) == Action::none);
        check(key.update(at + 100ms, false, false, false) == Action::none);
    }
    // Focus loss / detach resets the state without leaving a held repeat behind.
    letter = {};
    check(letter.update(at + 2s, false, false, false) == Action::none);
    if (failures != 0)
        std::fprintf(stderr, "keyboard polling: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
