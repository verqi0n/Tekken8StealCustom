#include "outbound.h"

#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include <windows.h>

#include <MinHook.h>

#include "config.h"
#include "game.h"
#include "log.h"
#include "memory.h"
#include "parts.h"

namespace outbound {
namespace {
using Entry = std::vector<uint8_t>;  // game::kEntrySize bytes

// void* RequestToJson(request, json): virtual serializer of the matchmaking player-data request
// (API 0x131). It writes the costume as JSON itself.
using RequestToJsonFn = void*(__fastcall*)(uint8_t* request, void* json);
// Entry* ConstructEntry(entry): the game's constructor, gives a default costume entry.
using ConstructEntryFn = uint8_t*(__fastcall*)(uint8_t* entry);

// Matchmaking request
constexpr size_t kRequestEntry = 0x28;  // pointer to the costume entry it serializes

RequestToJsonFn oRequestToJson = nullptr;
ConstructEntryFn g_constructEntry = nullptr;
bool g_installed = false;

std::mutex g_mutex;
Replacement g_last;
std::string g_lastLog;

// Logs a line unless it repeats the previous one (the request is sent over and over).
void LogOnce(const std::string& line) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (line == g_lastLog) return;
    g_lastLog = line;
    LOG("%s", line.c_str());
}

uint32_t CostumeType(const uint8_t* entry) {
    uint32_t type = 0;
    memcpy(&type, entry + game::kEntryCostumeType, sizeof(type));
    return type;
}

bool IsCustom(const Entry& entry) {
    return CostumeType(entry.data()) == game::kCostumeCustom && entry[game::kEntrySlot + game::kSlotUsedFlag] != 0;
}

bool CallConstructEntry(uint8_t* entry) {
    __try {
        g_constructEntry(entry);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Turns a copy of a custom entry into the default costume: what the game itself holds for a
// preset costume is a freshly constructed entry with the preset number as its type.
void MakeDefault(Entry& entry) {
    Entry fresh(game::kEntrySize, 0);
    if (g_constructEntry && CallConstructEntry(fresh.data())) entry = fresh;
    const uint32_t preset = game::kCostumeDefault;
    memcpy(entry.data() + game::kEntryCostumeType, &preset, sizeof(preset));
    entry[game::kEntrySlot + game::kSlotUsedFlag] = 0;
}

// Decides what leaves the game for the entry at `address`. Returns true when it must be
// replaced, with `out` holding the default costume to send instead.
bool ReplacementFor(const uint8_t* address, const char* route, Entry& out) {
    out.resize(game::kEntrySize);
    if (!mem::SafeCopy(out.data(), address, game::kEntrySize) || !IsCustom(out)) return false;

    const uint8_t* slot = out.data() + game::kEntrySlot;
    const std::string what = std::string("Outgoing custom outfit (") + route + ")";
    const int chara = game::OutfitCharacter(address + game::kEntrySlot, slot);
    if (chara < 0) {
        LogOnce(what + " of an unknown character: sent unchanged");
        return false;
    }
    std::vector<parts::LockedPart> locked;
    if (!parts::LockedInSlot(chara, slot, locked)) {
        LogOnce(what + " of " + game::CharacterName(chara) + " could not be checked: sent unchanged");
        return false;
    }
    if (locked.empty()) {
        LogOnce(what + " of " + game::CharacterName(chara) + " has no locked parts: sent unchanged");
        return false;
    }

    std::string line = what + " of " + game::CharacterName(chara) + " has " + std::to_string(locked.size()) +
                       " locked part(s), sent as the default costume: ";
    for (size_t i = 0; i < locked.size(); ++i) line += (i ? ", " : "") + locked[i].name;
    LogOnce(line);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_last.valid = true;
        g_last.chara = chara;
        g_last.lockedParts = static_cast<int>(locked.size());
        g_last.tick = GetTickCount64();
    }
    MakeDefault(out);
    return true;
}

bool Enabled() { return g_installed && config::Get().defaultWhenLocked; }

void* __fastcall HkRequestToJson(uint8_t* request, void* json) {
    uint8_t* entry = nullptr;
    if (!Enabled() || !request || !mem::SafeRead(request + kRequestEntry, entry) || !entry)
        return oRequestToJson(request, json);

    Entry replacement;
    if (!ReplacementFor(entry, "matchmaking request", replacement)) return oRequestToJson(request, json);

    // The request only points at the entry: aim it at the default costume while it is
    // serialized, then put the pointer back.
    uint8_t* substitute = replacement.data();
    if (!mem::SafeCopy(request + kRequestEntry, &substitute, sizeof(substitute))) {
        LogOnce("The matchmaking request could not be changed: sent unchanged");
        return oRequestToJson(request, json);
    }
    void* result = oRequestToJson(request, json);
    mem::SafeCopy(request + kRequestEntry, &entry, sizeof(entry));
    return result;
}

bool Hook(const char* name, const char* pattern, void* detour, void** original) {
    uint8_t* target = mem::FindPattern(pattern);
    if (!target) {
        LOG("%s not found", name);
        return false;
    }
    if (MH_CreateHook(target, detour, original) != MH_OK || MH_EnableHook(target) != MH_OK) {
        LOG("%s could not be hooked", name);
        return false;
    }
    return true;
}
}  // namespace

bool Install() {
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        LOG("MinHook initialization failed");
        return false;
    }

    // Entry constructor: mov byte [rcx],0; add rcx,20h; call; lea rcx,[rbx+20h]; mov dword [rbx+10h],0;
    // call; mov dword [rbx+6700h],0
    if (uint8_t* m = mem::FindPattern("40 53 48 83 EC 20 48 8B D9 C6 01 00 48 83 C1 20 E8 ?? ?? ?? ?? 48 8D 4B 20 C7 43 10 "
                                      "00 00 00 00 E8 ?? ?? ?? ?? C7 83 00 67 00 00 00 00 00 00")) {
        g_constructEntry = reinterpret_cast<ConstructEntryFn>(m);
    } else {
        LOG("Costume entry constructor not found (the default costume is built by hand)");
    }

    // Matchmaking request serializer: lea rbp,[rsp-60h]; sub rsp,160h; cookie; mov r14,rdx;
    // mov [rsp+60h],rdx; mov rdi,rcx; mov [rsp+58h],rcx; mov [rsp+20h],rdx
    const bool request = Hook("Matchmaking request serializer",
                              "48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 "
                              "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 50 4C 8B F2 48 89 54 24 60 48 8B F9 48 89 4C 24 58 "
                              "48 89 54 24 20 33",
                              &HkRequestToJson, reinterpret_cast<void**>(&oRequestToJson));
    g_installed = request;
    LOG("Default costume for outfits with locked parts: %s",
        !g_installed ? "unavailable in this game version"
                     : config::Get().defaultWhenLocked ? "on" : "off (DefaultWhenLocked=0)");
    return g_installed;
}

bool IsActive() { return Enabled(); }

Replacement Last() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_last;
}
}  // namespace outbound
