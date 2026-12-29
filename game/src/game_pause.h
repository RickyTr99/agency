#pragma once

#include <cstdint>
#include <functional>

namespace crackdown {

// Who holds the game: it runs again once nobody does.
enum class PauseReason : uint32_t { kBackground = 1, kMenu = 2 };

// The game stops at its next frame, and its sound with it.
void SetGamePaused(PauseReason reason, bool paused);
bool GamePaused();
bool GameRunning();  // A title runs, paused or not.

// Called on the game's own thread for each frame. Returns once the game may go on.
void WaitWhileGamePaused();

// Lets the game go on for good, so the title can end while it is held.
void EndGamePauses();

// Runs with true when the game stops and with false when it goes on. Empty while no title runs.
void SetGamePauseHandler(std::function<void(bool paused)> handler);

}  // namespace crackdown
