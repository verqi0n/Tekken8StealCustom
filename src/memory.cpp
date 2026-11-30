#include "memory.h"

#include <cstring>
#include <vector>
#include <windows.h>

namespace mem {

bool SafeCopy(void* dst, const void* src, size_t n) {
    __try {
        memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadCString(const char* addr, std::string& out, size_t maxLen) {
    out.clear();
    if (reinterpret_cast<uintptr_t>(addr) < 0x10000) return false;
    for (size_t i = 0; i < maxLen; ++i) {
        char c;
        if (!SafeCopy(&c, addr + i, 1)) return false;
        if (c == '\0') return true;
        out += c;
    }
    return true;
}

bool SafeReadStdString(const void* addr, std::string& out) {
    out.clear();
    const auto* p = static_cast<const uint8_t*>(addr);
    uint64_t size = 0, capacity = 0;
    if (!SafeRead(p + 0x10, size) || !SafeRead(p + 0x18, capacity)) return false;
    if (size > 4096 || capacity < size) return false;
    const char* data = reinterpret_cast<const char*>(p);
    if (capacity >= 16 && !SafeRead(p, data)) return false;
    out.resize(size);
    return size == 0 || SafeCopy(out.data(), data, size);
}

namespace {
std::vector<int> ParsePattern(const char* text) {
    std::vector<int> bytes;  // -1 = wildcard
    for (const char* c = text; *c;) {
        if (*c == ' ') {
            ++c;
        } else if (*c == '?') {
            bytes.push_back(-1);
            while (*c == '?') ++c;
        } else {
            bytes.push_back(static_cast<int>(strtol(c, nullptr, 16)));
            c += 2;
        }
    }
    return bytes;
}
}  // namespace

uint8_t* FindPattern(const char* text) {
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    auto* sec = IMAGE_FIRST_SECTION(nt);
    const std::vector<int> p = ParsePattern(text);
    for (int s = 0; s < nt->FileHeader.NumberOfSections; ++s, ++sec) {
        if (memcmp(sec->Name, ".text", 5) != 0) continue;
        uint8_t* start = base + sec->VirtualAddress;
        const size_t size = sec->Misc.VirtualSize;
        for (size_t i = 0; i + p.size() <= size; ++i) {
            bool ok = true;
            for (size_t j = 0; j < p.size(); ++j) {
                if (p[j] >= 0 && start[i + j] != p[j]) {
                    ok = false;
                    break;
                }
            }
            if (ok) return start + i;
        }
    }
    return nullptr;
}

uint8_t* Rip(uint8_t* match, int dispOffset, int instrEnd) {
    const int32_t disp = *reinterpret_cast<int32_t*>(match + dispOffset);
    return match + instrEnd + disp;
}
}  // namespace mem
