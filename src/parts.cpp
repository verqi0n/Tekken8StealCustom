#include "parts.h"

#include <unordered_map>
#include <unordered_set>
#include <windows.h>

#include "game.h"
#include "log.h"
#include "memory.h"

namespace parts {
namespace {
using mem::SafeCopy;
using mem::SafeRead;

using DecodeFn = uint32_t(__fastcall*)(const uint32_t* storedId);
using FindItemFn = const uint8_t*(__fastcall*)(void* itemDb, int chara, uint32_t itemId);
using IsLockableFn = bool(__fastcall*)(void* unused, uint32_t unlockId);

DecodeFn g_decode = nullptr;
FindItemFn g_findItem = nullptr;
IsLockableFn g_isLockable = nullptr;
uint8_t** g_itemDb = nullptr;
uint8_t** g_editor = nullptr;
uint8_t** g_textManager = nullptr;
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

// Text tables
constexpr size_t kTableMask = 0x38;
constexpr size_t kTableListHead = 0x10;
constexpr size_t kTableBuckets = 0x20;
constexpr size_t kNodePrev = 0x08;
constexpr size_t kNodeHash = 0x10;
constexpr size_t kNodeEntry = 0x18;
constexpr size_t kEntryValue = 0x10;

// Item entries of a slot (same walk as the game's "list all used items" function).
struct EntryRange {
    size_t first;
    size_t stride;
    int count;
};
constexpr EntryRange kEntries[] = {
    {0x0004, 0x380, 17}, {0x3B84, 0x3D0, 2}, {0x4324, 0x30, 5}, {0x4414, 0, 1}, {0x4468, 0x0C, 7},
};

struct CachedItem {
    bool found = false;
    uint32_t unlockId = 0;
    std::string name;
};
std::unordered_map<uint64_t, CachedItem> g_cache;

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

bool CallIsLockable(void* db, uint32_t unlockId) {
    __try {
        return g_isLockable(db, unlockId);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// --- Text tables ------------------------------------------------------------
uint32_t g_crcTable[256];

void InitCrc() {
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1) ? (c >> 1) ^ 0xEDB88320u : c >> 1;
        g_crcTable[i] = c;
    }
}

// Key hash used by the game's text tables: CRC32 of the lower-cased key with a custom seed,
// and the length folded into the upper half.
uint64_t TextHash(const std::string& key) {
    uint32_t crc = 0x9B96346Cu;
    for (char ch : key) {
        int c = static_cast<signed char>(ch);
        if (c >= 'A' && c <= 'Z') c += 0x20;
        crc = (crc >> 8) ^ g_crcTable[(static_cast<uint32_t>(c) ^ crc) & 0xFF];
    }
    const uint64_t hi = g_crcTable[key.size() & 0xFF] ^ 0xCBF43926u;
    return (hi << 32) | static_cast<uint32_t>(~crc);
}

bool LookupText(const std::string& key, std::string& out) {
    if (key.empty() || !g_textManager) return false;
    const uint64_t hash = TextHash(key);
    uint8_t *m = nullptr, *a = nullptr, *b = nullptr, *tables = nullptr;
    if (!SafeRead(g_textManager, m) || !SafeRead(m, a) || !SafeRead(a, b) || !SafeRead(b, tables)) return false;
    uint8_t *begin = nullptr, *end = nullptr;
    if (!SafeRead(tables, begin) || !SafeRead(tables + 8, end)) return false;
    if (end < begin || end - begin > 0x10000 * 16) return false;

    // Tables are searched from the last one, like the game does.
    for (uint8_t* it = end; it > begin; it -= 16) {
        uint8_t *holder = nullptr, *table = nullptr;
        if (!SafeRead(it - 8, holder) || !SafeRead(holder, table) || !table) continue;
        uint64_t mask = 0;
        uint8_t *head = nullptr, *buckets = nullptr;
        if (!SafeRead(table + kTableMask, mask) || !SafeRead(table + kTableListHead, head) ||
            !SafeRead(table + kTableBuckets, buckets))
            continue;
        uint8_t* bucket = buckets + (hash & mask) * 16;
        uint8_t *first = nullptr, *node = nullptr;
        if (!SafeRead(bucket, first) || !SafeRead(bucket + 8, node) || node == head) continue;
        for (int guard = 0; node && guard < 4096; ++guard) {
            uint64_t nodeHash = 0;
            if (!SafeRead(node + kNodeHash, nodeHash)) break;
            if (nodeHash == hash) {
                uint8_t* entry = nullptr;
                const char* value = nullptr;
                if (SafeRead(node + kNodeEntry, entry) && entry && SafeRead(entry + kEntryValue, value) && value &&
                    mem::SafeReadCString(value, out) && !out.empty())
                    return true;
                break;
            }
            if (node == first || !SafeRead(node + kNodePrev, node)) break;
        }
    }
    return false;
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
        if (!mem::SafeReadStdString(record + kRecordTextKey, textKey) || !LookupText(textKey, item.name)) {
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
    InitCrc();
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
    // Save-data unlock check: mov edx,ebp; mov rcx,r15; call IsLockable; test al,al; jz;
    // mov edx,ebp; mov rcx,r12; call IsUnlocked
    if (uint8_t* m = mem::FindPattern("8B D5 49 8B CF E8 ?? ?? ?? ?? 84 C0 74 ?? 8B D5 49 8B CC E8")) {
        g_isLockable = reinterpret_cast<IsLockableFn>(mem::Rip(m, 6, 10));
    }
    // Editor constructor: mov rax,[rsi+6E90h]; mov [rsi+6E98h],rax; mov [g_editor],rsi; mov rax,rsi
    if (uint8_t* m = mem::FindPattern("48 8B 86 90 6E 00 00 48 89 86 98 6E 00 00 48 89 35 ?? ?? ?? ?? 48 8B C6")) {
        g_editor = reinterpret_cast<uint8_t**>(mem::Rip(m, 17, 21));
    }
    // Text manager getter: mov rax,[g_textManager]; ret (followed by padding and the next function)
    if (uint8_t* m = mem::FindPattern(
            "48 8B 05 ?? ?? ?? ?? C3 CC CC CC CC CC CC CC CC 40 53 48 83 EC 20 48 8B 09 48 8B DA E8")) {
        g_textManager = reinterpret_cast<uint8_t**>(mem::Rip(m, 3, 7));
    }

    g_ready = g_decode && g_findItem && g_isLockable && g_itemDb && g_editor && g_textManager;
    LOG("Locked-parts support %s (decode %d, find %d, lockable %d, itemDb %d, editor %d, text %d)",
        g_ready ? "ready" : "unavailable", g_decode != nullptr, g_findItem != nullptr, g_isLockable != nullptr,
        g_itemDb != nullptr, g_editor != nullptr, g_textManager != nullptr);
    return g_ready;
}

EditorStatus Query() {
    EditorStatus status;
    if (!g_ready) return status;

    uint8_t* editor = nullptr;
    if (!SafeRead(g_editor, editor) || !editor) {
        g_cache.clear();  // names are re-read next time (the game language may change meanwhile)
        return status;
    }
    int chara = -1, index = -1;
    if (!SafeRead(editor + kEditorChara, chara) || !SafeRead(editor + kEditorSlot, index)) return status;
    if (chara < 0 || chara >= 60 || index < 0 || index >= game::kTotalSlots) return status;
    status.active = true;
    status.chara = chara;
    status.slotIndex = index;

    uint8_t* mgr = game::ManagerPtr();
    uint8_t* globalSave = game::GlobalSavePtr();
    uint8_t* block = nullptr;
    void* db = nullptr;
    if (!mgr || !globalSave || !SafeRead(mgr + game::kMgrEditorBlockOffset, block) || !block ||
        !SafeRead(g_itemDb, db) || !db)
        return status;

    // The editor block holds the character's (or the shared group's) 10 slots.
    const int slotInBlock = index % game::kSlotsPerCharacter;
    static uint8_t slot[game::kSlotSize];
    if (!SafeCopy(slot, block + 0x10 + slotInBlock * game::kSlotSize, game::kSlotSize)) return status;
    status.readOk = true;

    std::unordered_set<uint32_t> seen;
    for (const EntryRange& range : kEntries) {
        for (int i = 0; i < range.count; ++i) {
            const auto* stored = reinterpret_cast<const uint32_t*>(slot + range.first + i * range.stride);
            const uint32_t itemId = CallDecode(stored);
            if (itemId == 0 || !seen.insert(itemId).second) continue;
            const CachedItem& item = Describe(db, chara, itemId);
            if (!item.found || item.unlockId == 0) continue;
            if (IsUnlocked(globalSave, item.unlockId) || !CallIsLockable(db, item.unlockId)) continue;
            status.locked.push_back({itemId, item.name});
        }
    }
    return status;
}
}  // namespace parts
