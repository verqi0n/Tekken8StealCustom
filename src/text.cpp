#include "text.h"

#include <cstdint>

#include "memory.h"

namespace text {
namespace {
using mem::SafeRead;

uint8_t** g_textManager = nullptr;

// Text tables
constexpr size_t kTableMask = 0x38;
constexpr size_t kTableListHead = 0x10;
constexpr size_t kTableBuckets = 0x20;
constexpr size_t kNodePrev = 0x08;
constexpr size_t kNodeHash = 0x10;
constexpr size_t kNodeEntry = 0x18;
constexpr size_t kEntryValue = 0x10;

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
uint64_t Hash(const std::string& key) {
    uint32_t crc = 0x9B96346Cu;
    for (char ch : key) {
        int c = static_cast<signed char>(ch);
        if (c >= 'A' && c <= 'Z') c += 0x20;
        crc = (crc >> 8) ^ g_crcTable[(static_cast<uint32_t>(c) ^ crc) & 0xFF];
    }
    const uint64_t hi = g_crcTable[key.size() & 0xFF] ^ 0xCBF43926u;
    return (hi << 32) | static_cast<uint32_t>(~crc);
}
}  // namespace

bool Init() {
    if (g_textManager) return true;
    InitCrc();
    // Text manager getter: mov rax,[g_textManager]; ret (followed by padding and the next function)
    if (uint8_t* m = mem::FindPattern(
            "48 8B 05 ?? ?? ?? ?? C3 CC CC CC CC CC CC CC CC 40 53 48 83 EC 20 48 8B 09 48 8B DA E8")) {
        g_textManager = reinterpret_cast<uint8_t**>(mem::Rip(m, 3, 7));
    }
    return g_textManager != nullptr;
}

bool Lookup(const std::string& key, std::string& out) {
    if (key.empty() || !g_textManager) return false;
    const uint64_t hash = Hash(key);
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
}  // namespace text
