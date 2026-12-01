#pragma once

// Makes every customization part available while a character is being customized.
//
// The game keeps one bit per unlockable thing in the global save data and reads it through two
// small functions: one answers "is it unlocked", the other gives the lock state (locked,
// unlocked, unlocked and not seen yet). The customization menus use them to hide the parts that
// stay hidden until earned, to draw the lock on the others and to refuse to equip them.
// Both are hooked. While the customization editor is open they answer "unlocked" for everything;
// the rest of the time they answer what the save data says. The save data itself is never
// changed, so the parts the player does not own are locked again on leaving the editor, and
// parts.h (which reads the bits directly) keeps telling which parts of an outfit are not owned.
namespace unlock {

// Installs the hooks. Must run after render::Install (which initializes MinHook).
bool Install();

// The hooks are installed and the option is enabled.
bool IsActive();
}  // namespace unlock
