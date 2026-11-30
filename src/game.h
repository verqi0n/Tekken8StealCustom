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
//     blocks 60..63                    the 40 shared slots (4 groups of 10)
//     +0x2927780                       editor working copy of one character block
//   Global save data (global singleton)
//     +0x1243C2 + 0x280 + group*20 + s owner character of each shared slot
//     +0x1243C2 + 0x28A + group*20 + s 1 when that shared slot has an owner
//   Battle setup (reached through the game-instance global, see game.cpp)
//     +0x10 + player * 0x84            character id of each player
//     +0x6E0 + player * 0x6760 + 0x20  customization slot used by each player
namespace game {

constexpr int kMaxCharacters = 64;
constexpr int kSlotsPerCharacter = 10;
constexpr int kSharedSlots = 40;
// Slot indices follow the game's convention: 0-9 = the character's own slots,
// 10-49 = shared slots (usable by any character).
constexpr int kTotalSlots = kSlotsPerCharacter + kSharedSlots;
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

// Raw pointers for other modules (nullptr when not available).
uint8_t* ManagerPtr();     // customization manager
uint8_t* GlobalSavePtr();  // global save data
constexpr size_t kMgrEditorBlockOffset = 0x2927780;  // manager -> editor working block

// Reads the two players of the match currently loaded (replay, versus, online...).
// Returns false when no match is loaded.
bool ReadMatchPlayers(MatchPlayer (&players)[2]);

inline bool IsSharedSlot(int index) { return index >= kSlotsPerCharacter; }

// `chara` is ignored for shared slots.
bool ReadSlot(int chara, int index, SlotData& out);
SlotInfo DescribeSlot(const SlotData& data);

// Character that owns a shared slot (index 10-49), or -1 when it is empty.
int SharedSlotOwner(int index);

// Overwrites a saved slot in memory with an outfit of `outfitChara`. For a character slot,
// `chara` must equal `outfitChara`; a shared slot becomes owned by `outfitChara`.
// When the customization editor currently has that block loaded, its working copy is
// updated too. `editorUpdated` reports that case.
bool WriteSlot(int chara, int index, int outfitChara, const SlotData& data, bool& editorUpdated,
               std::string& error);

// "Slot 4" or "Shared slot 12".
std::string SlotName(int index);

const char* CharacterName(int chara);
}  // namespace game
