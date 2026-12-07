#pragma once

// Keeps outfits with locked parts on this PC.
//
// A player's costume (a "costume entry", see game.h) leaves the game in two ways:
//   - as JSON ("costumeType" plus the item lists), in the player data the game sends to the
//     server when a match is set up and which the opponent's game loads. Ranked and quick
//     matches send it with a request that has a serializer of its own. Player matches (sessions)
//     and online practice send it through a JSON writer the game also uses for ghost data and
//     the profile avatar, and for JSON that stays in the game (its own screens draw the players
//     of a session from it). Only what the three senders write is changed.
//   - as a raw copy inside the "owner_profile"/"guest_profile" blobs of the message the host of
//     a session sends when a match starts. Everybody else in the session applies both blobs to
//     its own match data, including the player the second blob describes.
// All of them are hooked. When the entry is a custom outfit with parts the player has not
// unlocked, what leaves is the character's default costume instead. The game's own match data
// is left alone, so the local game keeps loading and showing the outfit; and when the host of
// a session answers "you wear the default costume", the outfit is put back in the local match
// data.
//
// With config::ForceDefault() the same happens to every custom outfit, locked parts or not.
// Preset costumes are never changed.
namespace outbound {

struct Replacement {
    bool valid = false;
    int chara = -1;       // -1 when the character could not be told
    int lockedParts = 0;  // 0 when it was replaced only because every custom outfit is
    unsigned long long tick = 0;  // GetTickCount64() when it happened
};

// Installs the hooks. Must run after render::Install (which initializes MinHook).
bool Install();

// Outfits are replaced somewhere: in matchmaking, in sessions or in both.
bool IsActive();

// They are replaced in ranked and quick matches (the matchmaking request).
bool CoversMatchmaking();

// They are replaced in player matches and online practice (the session player data and the
// match start message). These hooks only work together, so it is all of them or none.
bool CoversSessions();

// The last outfit that was sent as the default costume.
Replacement Last();
}  // namespace outbound
