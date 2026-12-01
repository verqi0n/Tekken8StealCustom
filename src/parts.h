#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Lock status of the parts worn in the customization editor.
//
// While a character is being customized the game keeps an editor object (global, created on
// entering the editor and destroyed on leaving it) holding the character id (+0x20) and the
// slot index being edited (+0x24, same 0-49 convention as game::ReadSlot). The live slot data
// is the slot of the manager's editor block. For each item the game's own functions give:
//   item id    = Decode(&slotEntry)                 (ids are stored obfuscated)
//   record     = FindItem(itemDb, chara, item id)   (+0x08 internal name, +0x30 text key,
//                                                    +0x94 unlock id)
//   locked     = unlock id != 0 && its bit in the unlock table is clear
// The bit is set for owned parts: default parts always have it, shop parts once bought,
// reward parts once earned. (The game's save-data check skips shop parts on purpose, so it
// cannot be used to tell whether a part is owned.)
// The display name comes from the game's text tables (current game language).
namespace parts {

struct LockedPart {
    uint32_t itemId = 0;
    std::string name;  // UTF-8, in the game's language
};

struct EditorStatus {
    bool active = false;  // the customization editor is open
    int chara = -1;
    int slotIndex = -1;   // 0-9 character slot, 10-49 shared slot
    bool readOk = false;  // the slot could be inspected
    std::vector<LockedPart> locked;
};

bool Init();
EditorStatus Query();

// The customization editor is open. Cheap; safe from any thread.
bool EditorOpen();

// The player's unlock table in the global save data (nullptr when not available).
const uint8_t* UnlockTable();

// Lists the locked parts of a customization slot (game::kSlotSize readable bytes) worn by
// `chara`. Returns false when the game's item data is not available. Safe from any thread.
bool LockedInSlot(int chara, const uint8_t* slot, std::vector<LockedPart>& locked);
}  // namespace parts
