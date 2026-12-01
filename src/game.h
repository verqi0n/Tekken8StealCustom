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
//     +0x6E0 + player * 0x6760         costume entry of each player (3 entries)
//        +0x10                         costume type: 0-49 = preset costume, 50 = custom outfit
//        +0x20                         customization slot (used when the type is 50)
//   Data registry (global singleton) -> character table (table id 2), one record per character
//     +0x00                            character id
//     +0x55                            1 when the game lists the character for selection
//     +0xA0                            text key of the character's name (see text.h)
namespace game {

constexpr int kMaxCharacters = 64;
constexpr int kSlotsPerCharacter = 10;
constexpr int kSharedSlots = 40;
// Slot indices follow the game's convention: 0-9 = the character's own slots,
// 10-49 = shared slots (usable by any character).
constexpr int kTotalSlots = kSlotsPerCharacter + kSharedSlots;
constexpr size_t kSlotSize = 0x66E0;
constexpr size_t kSlotUsedFlag = 0x66D0;  // byte, non-zero when the slot holds a custom outfit

// A player's costume as the match uses it: the costume type plus a customization slot.
constexpr size_t kEntrySize = 0x6760;
constexpr size_t kEntryCostumeType = 0x10;  // uint32
constexpr size_t kEntrySlot = 0x20;
constexpr uint32_t kCostumeDefault = 0;     // the character's first preset costume
constexpr uint32_t kCostumeCustom = 50;

// Where the item ids of a slot are stored (the ids are obfuscated, see parts.h).
struct ItemRange {
    size_t first;
    size_t stride;
    int count;
};
inline constexpr ItemRange kItemRanges[] = {
    {0x0004, 0x380, 17}, {0x3B84, 0x3D0, 2}, {0x4324, 0x30, 5}, {0x4414, 0, 1}, {0x4468, 0x0C, 7},
};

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

// Character that wears an outfit, or -1 when it cannot be told. `slotAddress` is where the
// game holds the slot and `slot` a readable copy of its kSlotSize bytes. The character is that
// of the match player whose slot it is; failing that, of the saved slot holding the same items.
int OutfitCharacter(const uint8_t* slotAddress, const uint8_t* slot);

// True when two slots (readable memory) hold the same items and at least one item.
bool SameOutfitItems(const uint8_t* slotA, const uint8_t* slotB);

// "Slot 4" or "Shared slot 12".
std::string SlotName(int index);

// A character of the game's character table.
struct Character {
    int id = -1;
    std::string name;         // UTF-8, in the game's language
    bool selectable = false;  // the game lists it for selection
};

// The characters the game knows, in the game's order. Empty until the game has loaded its
// data. Read from game memory and refreshed about once a second. Safe from any thread.
std::vector<Character> Characters();

// Name of a character in the game's language; "Character 14" while it cannot be read.
std::string CharacterName(int chara);
}  // namespace game
