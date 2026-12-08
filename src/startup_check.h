#pragma once

// Passes the game's start-up checks of the customization data.
//
// When the game starts it checks the customization data it has just read, and reports the whole
// save data as damaged (offering only to recreate it) in two cases:
//   - a slot holds a part that is locked and of a kind that has to be earned. Default parts and
//     shop parts are not looked at;
//   - a shared slot and its owner, which is kept in the global save data, do not agree.
// Outfits made with every part available (unlock.h) or copied from another player can be like
// that. Both checks are hooked and answer "fine". The save files are left as they are, so the
// game still reports the damage when it is started without the mod.
namespace startup {

// Installs the hooks. Must run after render::Install (which initializes MinHook) and before the
// game reads its save data.
bool Install();

// Both hooks are installed.
bool IsActive();
}  // namespace startup
