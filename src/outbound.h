#pragma once

// Keeps outfits with locked parts out of matchmaking.
//
// When a ranked, quick or lobby match is set up, the game sends the server a request with the
// player's costume (a "costume entry", see game.h) written as JSON: "costumeType" plus the item
// lists. The serializer of that request is hooked. When the entry is a custom outfit with parts
// the player has not unlocked, the request carries the character's default costume instead.
// The game's own match data is left alone.
//
// Other ways a costume leaves the game are not covered for now: the shared JSON writer used by
// session/online practice player data, ghost data and the profile avatar, and the profile blobs
// a session host sends when a match starts.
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
