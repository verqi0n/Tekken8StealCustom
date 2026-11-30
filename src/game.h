#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Access to TEKKEN 8's customization data in memory.
//
// Layout (Polaris-Win64-Shipping.exe, build of 2026-11-20):
//   CustomizeManager (global singleton, size 0x29277A0)
//     +0x30 + chara * 0x404D0          character block (64 characters)
//        +0x00                         16-byte block header
//        +0x10 + slot * 0x66E0         customization slot (10 per character)
//     +0x2927780                       editor working copy of one character block
//   Battle setup (reached through the game-instance global, see game.cpp)
//     +0x10 + player * 0x84            character id of each player
//     +0x6E0 + player * 0x6760 + 0x20  customization slot used by each player
namespace game {

constexpr int kMaxCharacters = 64;
constexpr int kSlotsPerCharacter = 10;
constexpr size_t kSlotSize = 0x66E0;
constexpr size_t kSlotUsedFlag = 0x66D0;  // byte, non-zero when the slot holds a custom outfit

using SlotData = std::vector<uint8_t>;

struct MatchPlayer {
    int charaId = -1;
    SlotData slot;
};

struct SlotInfo {
    bool used = false;
    int customParts = 0;  // number of non-empty item entries (rough "how much is customized")
};

// Resolves the global pointers. Safe to call more than once.
bool Init();
bool IsReady();

// Reads the two players of the match currently loaded (replay, versus, online...).
// Returns false when no match is loaded.
bool ReadMatchPlayers(MatchPlayer (&players)[2]);

bool ReadSlot(int chara, int slot, SlotData& out);
SlotInfo DescribeSlot(const SlotData& data);

// Overwrites a saved slot in memory. When the customization editor currently has this
// character loaded, its working copy is updated too. `editorUpdated` reports that case.
bool WriteSlot(int chara, int slot, const SlotData& data, bool& editorUpdated, std::string& error);

const char* CharacterName(int chara);
}  // namespace game
