#include "game.h"

#include <cstring>
#include <mutex>
#include <windows.h>

#include "log.h"
#include "memory.h"
#include "text.h"

namespace game {
namespace {
using mem::FindPattern;
using mem::Rip;
using mem::SafeCopy;
using mem::SafeRead;

// ---------------------------------------------------------------------------
// Offsets
// ---------------------------------------------------------------------------
constexpr size_t kMgrCharaBlocks = 0x30;
constexpr size_t kCharaBlockSize = 0x404D0;
constexpr size_t kCharaBlockHeader = 0x10;
constexpr size_t kMgrEditorBlock = 0x2927780;

// unordered_map<int, Holder*> as the game stores it: list head, then the element count.
constexpr size_t kMapSizeField = 0x08;
constexpr size_t kNodeKey = 0x10;
constexpr size_t kNodeValue = 0x18;

// Game-instance-like global -> map of holders; Holder+8 = battle setup.
constexpr size_t kBattleMap = 0x50;
constexpr size_t kBattleCurrentKey = 0x88;
constexpr size_t kHolderSetup = 0x08;

// Data registry (global) -> map of the game's data tables by table id; Holder+8 = loader,
// loader+0x118 = table. The character table is a vector of fixed-size records.
constexpr size_t kRegistryMap = 0x30;
constexpr uint32_t kTableCharacters = 2;
constexpr size_t kHolderLoader = 0x08;
constexpr size_t kLoaderTable = 0x118;
constexpr size_t kTableBegin = 0x20;
constexpr size_t kTableEnd = 0x28;
constexpr size_t kCharaRecordSize = 0x140;
constexpr size_t kCharaRecordId = 0x00;          // int32
constexpr size_t kCharaRecordSelectable = 0x55;  // bool: listed where the game offers characters
constexpr size_t kCharaRecordNameKey = 0xA0;     // std::string: text key of the display name
constexpr size_t kMaxCharaRecords = 1024;
constexpr ULONGLONG kCharaRefreshMs = 1000;

constexpr size_t kSetupCharaId = 0x10;
constexpr size_t kSetupPlayerInfoStride = 0x84;
constexpr size_t kSetupCustomize = 0x6E0 + kEntrySlot;
constexpr size_t kSetupCustomizeStride = kEntrySize;
constexpr int kSetupEntries = 3;

constexpr int kSharedFirstBlock = 60;
constexpr size_t kGlobalSharedTable = 0x1243C2;
constexpr size_t kSharedOwner = 0x280;
constexpr size_t kSharedValid = 0x28A;
constexpr size_t kSharedGroupStride = 20;

constexpr uint32_t kEmptyItem = 0x5CA40FBD;

// Fallback RVAs for the 2026-11-20 build, used only if the signatures fail.
constexpr uintptr_t kFallbackMgrRva = 0x9BDCD50;
constexpr uintptr_t kFallbackBattleRva = 0x9BDC458;
constexpr uintptr_t kFallbackGlobalSaveRva = 0x9BDC510;
constexpr uintptr_t kFallbackRegistryRva = 0x9BD9F18;

uint8_t** g_mgrGlobal = nullptr;     // CustomizeManager*
uint8_t** g_battleGlobal = nullptr;  // object owning the battle-setup map
uint8_t** g_globalSave = nullptr;    // global save data (owners of the shared slots)
uint8_t** g_registry = nullptr;      // registry of the game's data tables

std::mutex g_charaMutex;  // the overlay and the game's own threads both ask for names
std::vector<Character> g_characters;
ULONGLONG g_charaReadTick = 0;
bool g_charaLogged = false;

// ---------------------------------------------------------------------------
// Structure access
// ---------------------------------------------------------------------------
uint8_t* Manager() {
    uint8_t* mgr = nullptr;
    if (!g_mgrGlobal || !SafeRead(g_mgrGlobal, mgr)) return nullptr;
    return mgr;
}

// Maps a UI/game slot index to the manager block and the slot inside it.
bool Resolve(int chara, int index, int& block, int& slot) {
    if (index < 0 || index >= kTotalSlots) return false;
    if (IsSharedSlot(index)) {
        const int shared = index - kSlotsPerCharacter;
        block = kSharedFirstBlock + shared / kSlotsPerCharacter;
        slot = shared % kSlotsPerCharacter;
        return true;
    }
    if (chara < 0 || chara >= kSharedFirstBlock) return false;
    block = chara;
    slot = index;
    return true;
}

uint8_t* SavedSlot(uint8_t* mgr, int block, int slot) {
    return mgr + kMgrCharaBlocks + block * kCharaBlockSize + kCharaBlockHeader + slot * kSlotSize;
}

// Returns pointers to the owner/valid bytes of a shared slot.
bool SharedTableEntry(int index, uint8_t*& owner, uint8_t*& valid) {
    uint8_t* globalSave = nullptr;
    if (!g_globalSave || !SafeRead(g_globalSave, globalSave) || !globalSave) return false;
    const int shared = index - kSlotsPerCharacter;
    const size_t cell = (shared / kSlotsPerCharacter) * kSharedGroupStride + shared % kSlotsPerCharacter;
    owner = globalSave + kGlobalSharedTable + kSharedOwner + cell;
    valid = globalSave + kGlobalSharedTable + kSharedValid + cell;
    return true;
}

// Value stored under `key` in one of the game's int -> pointer maps, or nullptr.
uint8_t* MapFind(const uint8_t* map, uint32_t key) {
    uint64_t size = 0;
    uint8_t* head = nullptr;
    if (!SafeRead(map + kMapSizeField, size) || size == 0 || size > 1024) return nullptr;
    if (!SafeRead(map, head) || !head) return nullptr;

    uint8_t* node = nullptr;
    if (!SafeRead(head, node)) return nullptr;
    for (uint64_t i = 0; node && node != head && i <= size; ++i) {
        uint32_t nodeKey = 0;
        if (!SafeRead(node + kNodeKey, nodeKey)) return nullptr;
        if (nodeKey == key) {
            uint8_t* value = nullptr;
            return SafeRead(node + kNodeValue, value) ? value : nullptr;
        }
        if (!SafeRead(node, node)) return nullptr;
    }
    return nullptr;
}

uint8_t* BattleSetup() {
    uint8_t* owner = nullptr;
    if (!g_battleGlobal || !SafeRead(g_battleGlobal, owner) || !owner) return nullptr;

    uint32_t key = 0;
    if (!SafeRead(owner + kBattleCurrentKey, key)) return nullptr;
    uint8_t* holder = MapFind(owner + kBattleMap, key);
    uint8_t* setup = nullptr;
    if (!holder || !SafeRead(holder + kHolderSetup, setup)) return nullptr;
    return setup;
}

// Reads the game's character table: every character with its name in the game's language.
bool ReadCharacters(std::vector<Character>& out) {
    out.clear();
    uint8_t* registry = nullptr;
    if (!g_registry || !SafeRead(g_registry, registry) || !registry) return false;
    uint8_t* holder = MapFind(registry + kRegistryMap, kTableCharacters);
    uint8_t *loader = nullptr, *table = nullptr, *begin = nullptr, *end = nullptr;
    if (!holder || !SafeRead(holder + kHolderLoader, loader) || !loader) return false;
    if (!SafeRead(loader + kLoaderTable, table) || !table) return false;
    if (!SafeRead(table + kTableBegin, begin) || !SafeRead(table + kTableEnd, end) || !begin || end <= begin)
        return false;
    const size_t bytes = static_cast<size_t>(end - begin);
    if (bytes % kCharaRecordSize != 0 || bytes / kCharaRecordSize > kMaxCharaRecords) return false;

    for (const uint8_t* record = begin; record < end; record += kCharaRecordSize) {
        Character c;
        uint8_t selectable = 0;
        std::string key;
        if (!SafeRead(record + kCharaRecordId, c.id) || !SafeRead(record + kCharaRecordSelectable, selectable))
            return false;
        if (c.id < 0 || c.id >= kMaxCharacters) continue;
        // Records without a name (or read before the texts are loaded) are left out, so a
        // later read picks them up.
        if (!mem::SafeReadStdString(record + kCharaRecordNameKey, key) || !text::Lookup(key, c.name)) continue;
        c.selectable = selectable != 0 && c.id < kSharedFirstBlock;
        out.push_back(std::move(c));
    }
    return !out.empty();
}

// The cached character list, re-read from the game from time to time (the table is loaded
// some time after start-up, and the names change with the game language).
// Call with g_charaMutex held.
const std::vector<Character>& CachedCharacters() {
    const ULONGLONG now = GetTickCount64();
    if (g_charaReadTick != 0 && now - g_charaReadTick < kCharaRefreshMs) return g_characters;
    g_charaReadTick = now;

    std::vector<Character> fresh;
    if (!ReadCharacters(fresh)) return g_characters;  // keep what was read before
    g_characters = std::move(fresh);
    if (!g_charaLogged) {
        g_charaLogged = true;
        std::string line;
        for (const Character& c : g_characters) {
            line += (line.empty() ? "" : ", ") + std::to_string(c.id) + " " + c.name;
            if (!c.selectable) line += " (not selectable)";
        }
        LOG("Characters read from the game (%d): %s", static_cast<int>(g_characters.size()), line.c_str());
    }
    return g_characters;
}

int CountCustomParts(const uint8_t* slot) {
    int parts = 0;
    auto check = [&](size_t off) {
        uint32_t id;
        memcpy(&id, slot + off, 4);
        if (id != kEmptyItem && id != 0) ++parts;
    };
    for (int i = 0; i < 17; ++i) check(0x4 + i * 0x380);
    for (int i = 0; i < 2; ++i) check(0x3B84 + i * 0x3D0);
    check(0x4414);
    return parts;
}

// The stored item ids of a slot, in a fixed order.
constexpr int kMaxItems = 32;
struct ItemIds {
    uint32_t id[kMaxItems] = {};
    bool any = false;  // at least one item is set
};

bool ReadItemIds(const uint8_t* slot, ItemIds& out) {
    int n = 0;
    out.any = false;
    for (const ItemRange& range : kItemRanges) {
        for (int i = 0; i < range.count && n < kMaxItems; ++i, ++n) {
            if (!SafeRead(slot + range.first + i * range.stride, out.id[n])) return false;
            if (out.id[n] != 0 && out.id[n] != kEmptyItem) out.any = true;
        }
    }
    return true;
}

bool SameItems(const ItemIds& a, const uint8_t* slot) {
    ItemIds b;
    return ReadItemIds(slot, b) && memcmp(a.id, b.id, sizeof(a.id)) == 0;
}

int SetupCharacter(uint8_t* setup, int player) {
    int chara = -1;
    if (!SafeRead(setup + kSetupCharaId + player * kSetupPlayerInfoStride, chara)) return -1;
    return chara >= 0 && chara < kSharedFirstBlock ? chara : -1;
}
}  // namespace

bool Init() {
    if (IsReady()) return true;
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));

    // CustomizeManager destructor: lea rcx,[rbx+8]; call; lea rax,vtbl; mov [rbx],rax;
    // mov qword ptr [g_mgr],0; test dil,1; je; mov edx,0x29277A0
    if (uint8_t* m = FindPattern(
            "48 8D 4B 08 E8 ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 48 89 03 48 C7 05 ?? ?? ?? ?? 00 00 00 00 40 F6 C7 01 74 ?? BA A0 77 92 02")) {
        g_mgrGlobal = reinterpret_cast<uint8_t**>(Rip(m, 22, 30));
    } else {
        LOG("Manager signature not found, using fallback RVA");
        g_mgrGlobal = reinterpret_cast<uint8_t**>(base + kFallbackMgrRva);
    }

    // mov rcx,[g_battle]; test rcx,rcx; jz; call GetSetupHolder; test rax,rax; jz;
    // mov rcx,rax; call; movsx edx, byte ptr [r14+5]
    if (uint8_t* m = FindPattern(
            "48 8B 0D ?? ?? ?? ?? 48 85 C9 0F 84 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 85 C0 0F 84 ?? ?? ?? ?? 48 8B C8 E8 ?? ?? ?? ?? 41 0F BE 56 05")) {
        g_battleGlobal = reinterpret_cast<uint8_t**>(Rip(m, 3, 7));
    } else {
        LOG("Battle signature not found, using fallback RVA");
        g_battleGlobal = reinterpret_cast<uint8_t**>(base + kFallbackBattleRva);
    }

    // mov rsi,[g_globalSave]; test rsi,rsi; jz; mov eax,[rsp+20h]; add rsi,0x1243C2
    if (uint8_t* m = FindPattern("48 8B 35 ?? ?? ?? ?? 48 85 F6 0F 84 ?? ?? ?? ?? 8B 44 24 20 48 81 C6 C2 43 12 00")) {
        g_globalSave = reinterpret_cast<uint8_t**>(Rip(m, 3, 7));
    } else {
        LOG("Global save signature not found, using fallback RVA");
        g_globalSave = reinterpret_cast<uint8_t**>(base + kFallbackGlobalSaveRva);
    }

    // Name-key getter of the character table: mov rcx,[g_registry]; mov ebx,edx; mov edx,2;
    // call GetTable; test rax,rax; jz; mov edx,ebx; mov rcx,rax; call FindRecord; test rax,rax;
    // jz; add rax,0A0h
    if (uint8_t* m = FindPattern(
            "48 8B 0D ?? ?? ?? ?? 8B DA BA 02 00 00 00 E8 ?? ?? ?? ?? 48 85 C0 74 ?? 8B D3 48 8B C8 E8 ?? ?? ?? ?? 48 85 C0 74 ?? 48 05 A0 00 00 00")) {
        g_registry = reinterpret_cast<uint8_t**>(Rip(m, 3, 7));
    } else {
        LOG("Data registry signature not found, using fallback RVA");
        g_registry = reinterpret_cast<uint8_t**>(base + kFallbackRegistryRva);
    }
    text::Init();

    LOG("Globals: manager exe+0x%llX, battle exe+0x%llX, global save exe+0x%llX, data registry exe+0x%llX",
        static_cast<unsigned long long>(reinterpret_cast<uint8_t*>(g_mgrGlobal) - base),
        static_cast<unsigned long long>(reinterpret_cast<uint8_t*>(g_battleGlobal) - base),
        static_cast<unsigned long long>(reinterpret_cast<uint8_t*>(g_globalSave) - base),
        static_cast<unsigned long long>(reinterpret_cast<uint8_t*>(g_registry) - base));
    return IsReady();
}

bool IsReady() { return g_mgrGlobal && g_battleGlobal && g_globalSave && g_registry; }

uint8_t* ManagerPtr() { return Manager(); }

uint8_t* GlobalSavePtr() {
    uint8_t* globalSave = nullptr;
    if (!g_globalSave || !SafeRead(g_globalSave, globalSave)) return nullptr;
    return globalSave;
}

bool ReadMatchPlayers(MatchPlayer (&players)[2]) {
    uint8_t* setup = BattleSetup();
    if (!setup) return false;
    for (int i = 0; i < 2; ++i) {
        MatchPlayer& p = players[i];
        p.charaId = -1;
        p.slot.assign(kSlotSize, 0);
        int chara = -1;
        if (!SafeRead(setup + kSetupCharaId + i * kSetupPlayerInfoStride, chara)) return false;
        if (chara < 0 || chara >= kMaxCharacters) return false;
        if (!SafeCopy(p.slot.data(), setup + kSetupCustomize + i * kSetupCustomizeStride, kSlotSize)) return false;
        p.charaId = chara;
    }
    return true;
}

bool ReadSlot(int chara, int index, SlotData& out) {
    int block = 0, slot = 0;
    if (!Resolve(chara, index, block, slot)) return false;
    uint8_t* mgr = Manager();
    if (!mgr) return false;
    out.assign(kSlotSize, 0);
    if (!SafeCopy(out.data(), SavedSlot(mgr, block, slot), kSlotSize)) return false;
    // A shared slot without an owner is shown as empty by the game.
    if (IsSharedSlot(index) && SharedSlotOwner(index) < 0) out[kSlotUsedFlag] = 0;
    return true;
}

int SharedSlotOwner(int index) {
    if (!IsSharedSlot(index) || index >= kTotalSlots) return -1;
    uint8_t* ownerPtr = nullptr;
    uint8_t* validPtr = nullptr;
    uint8_t owner = 0, valid = 0;
    if (!SharedTableEntry(index, ownerPtr, validPtr) || !SafeRead(ownerPtr, owner) || !SafeRead(validPtr, valid))
        return -1;
    return valid ? owner : -1;
}

int OutfitCharacter(const uint8_t* slotAddress, const uint8_t* slot) {
    uint8_t* setup = BattleSetup();
    if (setup) {
        for (int i = 0; i < kSetupEntries; ++i) {
            if (slotAddress == setup + kSetupCustomize + i * kSetupCustomizeStride) return SetupCharacter(setup, i);
        }
    }

    // Not a slot of the live match: look for the same outfit by its items.
    ItemIds ids;
    if (!ReadItemIds(slot, ids) || !ids.any) return -1;
    if (setup) {
        for (int i = 0; i < kSetupEntries; ++i) {
            if (!SameItems(ids, setup + kSetupCustomize + i * kSetupCustomizeStride)) continue;
            const int chara = SetupCharacter(setup, i);
            if (chara >= 0) return chara;
        }
    }
    uint8_t* mgr = Manager();
    if (!mgr) return -1;
    for (int block = 0; block < kMaxCharacters; ++block) {
        for (int s = 0; s < kSlotsPerCharacter; ++s) {
            const uint8_t* saved = SavedSlot(mgr, block, s);
            uint8_t used = 0;
            if (!SafeRead(saved + kSlotUsedFlag, used) || !used || !SameItems(ids, saved)) continue;
            if (block < kSharedFirstBlock) return block;
            const int owner = SharedSlotOwner(kSlotsPerCharacter + (block - kSharedFirstBlock) * kSlotsPerCharacter + s);
            if (owner >= 0 && owner < kSharedFirstBlock) return owner;
        }
    }
    return -1;
}

bool SameOutfitItems(const uint8_t* slotA, const uint8_t* slotB) {
    ItemIds ids;
    return ReadItemIds(slotA, ids) && ids.any && SameItems(ids, slotB);
}

std::string SlotName(int index) {
    if (IsSharedSlot(index)) return "Shared slot " + std::to_string(index - kSlotsPerCharacter + 1);
    return "Slot " + std::to_string(index + 1);
}

SlotInfo DescribeSlot(const SlotData& data) {
    SlotInfo info;
    if (data.size() != kSlotSize) return info;
    info.used = data[kSlotUsedFlag] != 0;
    info.customParts = CountCustomParts(data.data());
    return info;
}

bool WriteSlot(int chara, int index, int outfitChara, const SlotData& data, bool& editorUpdated,
               std::string& error) {
    editorUpdated = false;
    int block = 0, slot = 0;
    if (!Resolve(chara, index, block, slot) || outfitChara < 0 || outfitChara >= kSharedFirstBlock) {
        error = "Invalid character or slot.";
        return false;
    }
    if (!IsSharedSlot(index) && chara != outfitChara) {
        error = "This outfit belongs to another character.";
        return false;
    }
    uint8_t* ownerPtr = nullptr;
    uint8_t* validPtr = nullptr;
    if (IsSharedSlot(index) && !SharedTableEntry(index, ownerPtr, validPtr)) {
        error = "Shared slot data is not loaded yet.";
        return false;
    }
    if (data.size() != kSlotSize) {
        error = "The outfit file has an unexpected size.";
        return false;
    }
    uint8_t* mgr = Manager();
    if (!mgr) {
        error = "Customization data is not loaded yet.";
        return false;
    }

    uint8_t* blockPtr = mgr + kMgrCharaBlocks + block * kCharaBlockSize;
    uint8_t* dst = SavedSlot(mgr, block, slot);

    // Build the new slot: outfit content + the destination's own trailer
    // (the trailer of a captured slot holds runtime values, not outfit data).
    SlotData merged(kSlotSize);
    if (!SafeCopy(merged.data(), dst, kSlotSize)) {
        error = "Could not read the destination slot.";
        return false;
    }
    memcpy(merged.data(), data.data(), kSlotUsedFlag);
    merged[kSlotUsedFlag] = 1;

    // Is the editor working on this character right now? Its block is a full copy of the
    // character block taken when the editor opened, so compare header + the other slots.
    uint8_t* editor = nullptr;
    bool editorMatches = false;
    if (SafeRead(mgr + kMgrEditorBlock, editor) && editor) {
        static uint8_t savedBlock[kCharaBlockSize];
        static uint8_t editorBlock[kCharaBlockSize];
        static const uint8_t zeroHeader[kCharaBlockHeader] = {};
        if (SafeCopy(savedBlock, blockPtr, kCharaBlockSize) && SafeCopy(editorBlock, editor, kCharaBlockSize) &&
            memcmp(savedBlock, zeroHeader, kCharaBlockHeader) != 0 &&
            memcmp(savedBlock, editorBlock, kCharaBlockHeader) == 0) {
            int same = 0;
            for (int s = 0; s < kSlotsPerCharacter; ++s) {
                if (s == slot) continue;
                const size_t off = kCharaBlockHeader + s * kSlotSize;
                if (memcmp(savedBlock + off, editorBlock + off, kSlotSize) == 0) ++same;
            }
            editorMatches = same >= kSlotsPerCharacter - 2;
        }
    }

    if (!SafeCopy(dst, merged.data(), kSlotSize)) {
        error = "Writing the slot failed.";
        return false;
    }
    // The first header byte tells whether any slot of the block is in use (the game's own
    // slot copy maintains it the same way).
    const uint8_t one = 1;
    SafeCopy(blockPtr, &one, 1);
    if (IsSharedSlot(index)) {
        const uint8_t owner = static_cast<uint8_t>(outfitChara);
        SafeCopy(ownerPtr, &owner, 1);
        SafeCopy(validPtr, &one, 1);
    }
    if (editorMatches) {
        editorUpdated = SafeCopy(editor + kCharaBlockHeader + slot * kSlotSize, merged.data(), kSlotSize);
    }
    LOG("Wrote %s (block %d slot %d, outfit chara %d, editor copy %s)", SlotName(index).c_str(), block, slot,
        outfitChara, editorUpdated ? "updated" : "untouched");
    return true;
}

std::vector<Character> Characters() {
    std::lock_guard<std::mutex> lock(g_charaMutex);
    return CachedCharacters();
}

std::string CharacterName(int chara) {
    std::lock_guard<std::mutex> lock(g_charaMutex);
    for (const Character& c : CachedCharacters()) {
        if (c.id == chara) return c.name;
    }
    return "Character " + std::to_string(chara);
}
}  // namespace game
