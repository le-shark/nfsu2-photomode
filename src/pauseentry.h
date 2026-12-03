#pragma once
#include <cstdint>
// "Photo Mode" icon in the game's pause menu (pauseentry.cpp).

namespace photomode::pause {
bool Install();      // hooks only; call before hook::EnableAll. False = no icon (logged), photo mode still works
bool TakeRequest();  // true once after the icon was selected (the game is resuming the race)
// Back to the pause menu photo mode was opened from: the game's own pause-key handler for the port that paused.
// False while the game would refuse (pause key blocked, no player on that port); call again next frame.
bool ReopenPauseMenu();
// Test commands only (`pause`): the same handler for player 1, as the Esc key does. False while the game would refuse.
bool PauseGame();
// Test commands only (`action`): any in-game action id 0x7D..0xC2 for player 1 through the same handler.
bool PlayerAction(uint32_t id);
}  // namespace photomode::pause
