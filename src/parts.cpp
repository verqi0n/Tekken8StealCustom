#include "parts.h"

#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <windows.h>

#include "game.h"
#include "log.h"
#include "memory.h"
#include "text.h"

namespace parts {
namespace {
using mem::SafeCopy;
using mem::SafeRead;

using DecodeFn = uint32_t(__fastcall*)(const uint32_t* storedId);
using FindItemFn = const uint8_t*(__fastcall*)(void* itemDb, int chara, uint32_t itemId);

DecodeFn g_decode = nullptr;
FindItemFn g_findItem = nullptr;
uint8_t** g_itemDb = nullptr;
uint8_t** g_editor = nullptr;
bool g_ready = false;

// Editor object
constexpr size_t kEditorChara = 0x20;
constexpr size_t kEditorSlot = 0x24;

// Item record
constexpr size_t kRecordInternalName = 0x08;  // std::string
constexpr size_t kRecordTextKey = 0x30;       // std::string
constexpr size_t kRecordUnlockId = 0x94;      // uint32

// Global save data: unlock bit array
constexpr size_t kUnlockTable = 0x1B68;
constexpr size_t kUnlockBits = 0x10;
constexpr uint32_t kUnlockBytes = 0x5B8D8;

struct CachedItem {
    bool found = false;
    uint32_t unlockId = 0;
    std::string name;
};
std::unordered_map<uint64_t, CachedItem> g_cache;
std::mutex g_cacheMutex;  // the overlay and the game's own threads both look parts up

// --- SEH wrappers around the game's lookup functions (pure reads) -----------
uint32_t CallDecode(const uint32_t* stored) {
    __try {
        return g_decode(stored);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

const uint8_t* CallFindItem(void* db, int chara, uint32_t item) {
    __try {
        return g_findItem(db, chara, item);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// --- Items ------------------------------------------------------------------
const CachedItem& Describe(void* db, int chara, uint32_t itemId) {
    const uint64_t key = (static_cast<uint64_t>(chara) << 32) | itemId;
    auto it = g_cache.find(key);
    if (it != g_cache.end()) return it->second;

    CachedItem item;
    if (const uint8_t* record = CallFindItem(db, chara, itemId)) {
        item.found = SafeRead(record + kRecordUnlockId, item.unlockId);
        std::string textKey;
        if (!mem::SafeReadStdString(record + kRecordTextKey, textKey) || !text::Lookup(textKey, item.name)) {
            mem::SafeReadStdString(record + kRecordInternalName, item.name);
        }
        if (item.name.empty()) item.name = "Item " + std::to_string(itemId);
    }
    return g_cache.emplace(key, std::move(item)).first->second;
}

bool IsUnlocked(uint8_t* globalSave, uint32_t unlockId) {
    if (unlockId == 0) return true;
    if ((unlockId >> 3) >= kUnlockBytes) return false;
    uint8_t bits = 0;
    if (!SafeRead(globalSave + kUnlockTable + kUnlockBits + (unlockId >> 3), bits)) return true;
    return (bits & (1u << (unlockId & 7))) != 0;
}
}  // namespace

bool Init() {
    // In the manager's "list used items" loop: mov rcx,rsi; call Decode; mov ebp,eax; test eax,eax;
    // jz; mov rdi,[itemDb]; test rdi,rdi; jz; lea eax,[r15+3Ch]; cmp r15d,3
    if (uint8_t* m = mem::FindPattern(
            "48 8B CE E8 ?? ?? ?? ?? 8B E8 85 C0 74 ?? 48 8B 3D ?? ?? ?? ?? 48 85 FF 74 ?? 41 8D 47 3C 41 83 FF 03")) {
        g_decode = reinterpret_cast<DecodeFn>(mem::Rip(m, 4, 8));
        g_itemDb = reinterpret_cast<uint8_t**>(mem::Rip(m, 17, 21));
    }
    // mov r8d,ebp; mov edx,eax; mov rcx,rdi; call FindItem; test rax,rax; jz; mov eax,[rax+94h]
    if (uint8_t* m = mem::FindPattern("44 8B C5 8B D0 48 8B CF E8 ?? ?? ?? ?? 48 85 C0 74 ?? 8B 80 94 00 00 00")) {
        g_findItem = reinterpret_cast<FindItemFn>(mem::Rip(m, 9, 13));
    }
    // Editor constructor: mov rax,[rsi+6E90h]; mov [rsi+6E98h],rax; mov [g_editor],rsi; mov rax,rsi
    if (uint8_t* m = mem::FindPattern("48 8B 86 90 6E 00 00 48 89 86 98 6E 00 00 48 89 35 ?? ?? ?? ?? 48 8B C6")) {
        g_editor = reinterpret_cast<uint8_t**>(mem::Rip(m, 17, 21));
    }
    const bool texts = text::Init();

    g_ready = g_decode && g_findItem && g_itemDb && g_editor && texts;
    LOG("Locked-parts support %s (decode %d, find %d, itemDb %d, editor %d, text %d)",
        g_ready ? "ready" : "unavailable", g_decode != nullptr, g_findItem != nullptr,
        g_itemDb != nullptr, g_editor != nullptr, texts);
    return g_ready;
}

bool EditorOpen() {
    // The global lives in the game's data section, which is always readable.
    return g_editor && *g_editor != nullptr;
}

const uint8_t* UnlockTable() {
    const uint8_t* globalSave = game::GlobalSavePtr();
    return globalSave ? globalSave + kUnlockTable : nullptr;
}

EditorStatus Query() {
    EditorStatus status;
    if (!g_ready) return status;

    uint8_t* editor = nullptr;
    if (!SafeRead(g_editor, editor) || !editor) {
        // Names are re-read next time (the game language may change meanwhile).
        std::lock_guard<std::mutex> lock(g_cacheMutex);
        g_cache.clear();
        return status;
    }
    int chara = -1, index = -1;
    if (!SafeRead(editor + kEditorChara, chara) || !SafeRead(editor + kEditorSlot, index)) return status;
    if (chara < 0 || chara >= 60 || index < 0 || index >= game::kTotalSlots) return status;
    status.active = true;
    status.chara = chara;
    status.slotIndex = index;

    uint8_t* mgr = game::ManagerPtr();
    uint8_t* block = nullptr;
    if (!mgr || !SafeRead(mgr + game::kMgrEditorBlockOffset, block) || !block) return status;

    // The editor block holds the character's (or the shared group's) 10 slots.
    const int slotInBlock = index % game::kSlotsPerCharacter;
    static uint8_t slot[game::kSlotSize];
    if (!SafeCopy(slot, block + 0x10 + slotInBlock * game::kSlotSize, game::kSlotSize)) return status;
    status.readOk = LockedInSlot(chara, slot, status.locked);
    return status;
}

bool LockedInSlot(int chara, const uint8_t* slot, std::vector<LockedPart>& locked) {
    locked.clear();
    if (!g_ready) return false;
    uint8_t* globalSave = game::GlobalSavePtr();
    void* db = nullptr;
    if (!globalSave || !SafeRead(g_itemDb, db) || !db) return false;

    std::lock_guard<std::mutex> lock(g_cacheMutex);
    std::unordered_set<uint32_t> seen;
    // Same walk as the game's "list all used items" function.
    for (const game::ItemRange& range : game::kItemRanges) {
        for (int i = 0; i < range.count; ++i) {
            const auto* stored = reinterpret_cast<const uint32_t*>(slot + range.first + i * range.stride);
            const uint32_t itemId = CallDecode(stored);
            if (itemId == 0 || !seen.insert(itemId).second) continue;
            const CachedItem& item = Describe(db, chara, itemId);
            if (!item.found || item.unlockId == 0) continue;
            if (IsUnlocked(globalSave, item.unlockId)) continue;
            locked.push_back({itemId, item.name});
        }
    }
    return true;
}
}  // namespace parts
