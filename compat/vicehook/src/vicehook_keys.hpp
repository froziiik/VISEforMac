#pragma once

/*
 * Hides polled keyboard input from the runner while VH_BLOCK_KEYBOARD (or
 * blockGameKey) is live. Only the runner's import slots are patched. Plugin
 * and VISE Menu imports keep calling user32 directly.
 */

namespace vise::compat {

using VhGameKeyHideFn = bool (*)(int vk) noexcept;
using VhGameKeyboardBlankFn = bool (*)() noexcept;

// True when the runner's GetAsyncKeyState import was patched.
bool install_game_keyboard_block(VhGameKeyHideFn hide, VhGameKeyboardBlankFn blank) noexcept;
bool refresh_game_keyboard_block() noexcept;
void uninstall_game_keyboard_block() noexcept;

} // namespace vise::compat
