#pragma once

// Keeps outfits with locked parts on this PC.
//
// A player's costume (a "costume entry", see game.h) leaves the game in two ways:
//   - as JSON ("costumeType" plus the item lists): the player data sent to the server when a
//     match is set up, which the opponent's game loads, plus ghost data and the profile avatar.
//     One game function writes that JSON from an entry; the matchmaking request of the
//     ranked/quick/lobby sequences has a serializer of its own that writes the same JSON.
//   - as a raw copy inside the "owner_profile"/"guest_profile" blobs of the message the host of
//     a session sends when a match starts. The other side applies both blobs to its own match
//     data, including the one that describes itself.
// All of them are hooked. When the entry is a custom outfit with parts the player has not unlocked,
// what leaves is the character's default costume instead. The game's own match data is left
// alone, so the local game keeps loading and showing the custom outfit; and when a host sends
// back "you wear the default costume", the custom outfit is put back in the local match data.
namespace outbound {

struct Replacement {
    bool valid = false;
    int chara = -1;
    int lockedParts = 0;
    unsigned long long tick = 0;  // GetTickCount64() when it happened
};

// Installs the hooks. Must run after render::Install (which initializes MinHook).
bool Install();

// The hooks are installed and the option is enabled.
bool IsActive();

// The last outfit that was sent as the default costume.
Replacement Last();
}  // namespace outbound
