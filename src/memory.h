#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// SEH-protected memory access and signature scanning. The game can free or move things at
// any time, so every read of game memory goes through these helpers.
namespace mem {
bool SafeCopy(void* dst, const void* src, size_t n);

template <typename T>
bool SafeRead(const void* addr, T& out) {
    if (reinterpret_cast<uintptr_t>(addr) < 0x10000) return false;
    return SafeCopy(&out, addr, sizeof(T));
}

// Reads a NUL-terminated string of at most `maxLen` bytes.
bool SafeReadCString(const char* addr, std::string& out, size_t maxLen = 512);

// Reads an MSVC std::string stored in game memory.
bool SafeReadStdString(const void* addr, std::string& out);

// Finds a byte pattern ("48 8B ?? ...") in the game's .text section.
uint8_t* FindPattern(const char* pattern);

// Resolves a rip-relative operand: `dispOffset` = offset of the disp32 inside the match,
// `instrEnd` = offset of the end of that instruction.
uint8_t* Rip(uint8_t* match, int dispOffset, int instrEnd);
}  // namespace mem
