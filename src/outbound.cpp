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

// bool WriteCostumeJson(costumeType, entry, banFlag, jsonValue). The type argument repeats
// entry+0x10 and is not used; a null entry writes an empty object.
using WriteJsonFn = bool(__fastcall*)(uint32_t costumeType, const uint8_t* entry, const uint8_t* banFlag, void* json);
// void* RequestToJson(request, json): virtual serializer of the matchmaking player-data request
// (API 0x131). It writes the costume itself, without going through WriteCostumeJson.
using RequestToJsonFn = void*(__fastcall*)(uint8_t* request, void* json);
// Profile** BuildProfile(Profile** out, playerId): allocates the profile blob of a session player.
using BuildProfileFn = uint8_t**(__fastcall*)(uint8_t** out, int playerId);
// bool ApplyProfile(context, profile): writes a received profile blob into the match data.
using ApplyProfileFn = bool(__fastcall*)(uint8_t* context, uint8_t* profile);
// Entry* ConstructEntry(entry): the game's constructor, gives a default costume entry.
using ConstructEntryFn = uint8_t*(__fastcall*)(uint8_t* entry);

// Session players are looked up by an id; 1 is the local player, 3 and 4 the remote ones.
constexpr int kLocalPlayerId = 1;
// Matchmaking request
constexpr size_t kRequestEntry = 0x28;  // pointer to the costume entry it serializes
// Profile blob
constexpr size_t kProfileCostumeType = 0x04;  // uint32, repeats the entry's costume type
constexpr size_t kProfileEntry = 0x100;
// ApplyProfile context
constexpr size_t kContextPlayer = 0x10;  // session player the profile belongs to
constexpr size_t kContextSetup = 0x18;   // battle setup
constexpr size_t kPlayerSide = 0x18;     // int8, index of the player's entry in the setup
constexpr size_t kSetupEntries = 0x6E0;
constexpr int kSetupEntryCount = 3;

WriteJsonFn oWriteJson = nullptr;
RequestToJsonFn oRequestToJson = nullptr;
BuildProfileFn oBuildProfile = nullptr;
ApplyProfileFn oApplyProfile = nullptr;
ConstructEntryFn g_constructEntry = nullptr;
bool g_installed = false;

std::mutex g_mutex;
Replacement g_last;
Entry g_keptEntry;  // the last outfit that was replaced on its way out, as the game held it
std::string g_lastLog;

// Logs a line unless it repeats the previous one (some requests are sent over and over).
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
        g_keptEntry = out;
        g_last.valid = true;
        g_last.chara = chara;
        g_last.lockedParts = static_cast<int>(locked.size());
        g_last.tick = GetTickCount64();
    }
    MakeDefault(out);
    return true;
}

bool Enabled() { return g_installed && config::Get().defaultWhenLocked; }

bool __fastcall HkWriteJson(uint32_t costumeType, const uint8_t* entry, const uint8_t* banFlag, void* json) {
    if (entry && Enabled()) {
        Entry replacement;
        if (ReplacementFor(entry, "server data", replacement))
            return oWriteJson(game::kCostumeDefault, replacement.data(), banFlag, json);
    }
    return oWriteJson(costumeType, entry, banFlag, json);
}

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

uint8_t** __fastcall HkBuildProfile(uint8_t** out, int playerId) {
    uint8_t** result = oBuildProfile(out, playerId);
    // The host also builds the profile of its opponent; that one is not ours to change.
    uint8_t* profile = nullptr;
    if (!Enabled() || playerId != kLocalPlayerId || !out || !mem::SafeRead(out, profile) || !profile) return result;

    Entry replacement;
    if (ReplacementFor(profile + kProfileEntry, "match start message", replacement)) {
        const uint32_t type = game::kCostumeDefault;
        mem::SafeCopy(profile + kProfileEntry, replacement.data(), game::kEntrySize);
        mem::SafeCopy(profile + kProfileCostumeType, &type, sizeof(type));
    }
    return result;
}

// The setup entry a received profile is about to be written to.
uint8_t* TargetEntry(const uint8_t* context) {
    uint8_t* player = nullptr;
    uint8_t* setup = nullptr;
    int8_t side = -1;
    if (!context || !mem::SafeRead(context + kContextPlayer, player) || !player ||
        !mem::SafeRead(context + kContextSetup, setup) || !setup || !mem::SafeRead(player + kPlayerSide, side))
        return nullptr;
    if (side < 0 || side >= kSetupEntryCount) return nullptr;
    return setup + kSetupEntries + side * game::kEntrySize;
}

bool __fastcall HkApplyProfile(uint8_t* context, uint8_t* profile) {
    // Remember the entry when it is the outfit that was replaced on its way out.
    uint8_t* target = Enabled() ? TargetEntry(context) : nullptr;
    Entry before;
    if (target) {
        before.resize(game::kEntrySize);
        bool mine = mem::SafeCopy(before.data(), target, game::kEntrySize) && IsCustom(before);
        if (mine) {
            std::lock_guard<std::mutex> lock(g_mutex);
            mine = g_keptEntry.size() == game::kEntrySize &&
                   game::SameOutfitItems(before.data() + game::kEntrySlot, g_keptEntry.data() + game::kEntrySlot);
        }
        if (!mine) before.clear();
    }

    const bool result = oApplyProfile(context, profile);
    if (!target) return result;

    uint32_t type = game::kCostumeCustom;
    if (!mem::SafeRead(target + game::kEntryCostumeType, type)) return result;
    if (before.empty() || type != game::kCostumeDefault) {
        LogOnce("Received a profile with costume type " + std::to_string(type) + ": applied as it is");
        return result;
    }
    // The host answered with the default costume it was told about: keep showing the outfit.
    const bool ok = mem::SafeCopy(target, before.data(), game::kEntrySize);
    LogOnce(ok ? "The host sent back the default costume: the custom outfit stays in the local match data"
               : "The host sent back the default costume and the custom outfit could not be restored");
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

    // The four hooks only make sense together (sending the default costume without keeping the
    // outfit locally would also hide it from the player), so they do nothing unless all are in.
    // JSON writer: saves the registers, reserves 0x260 bytes, sets the stack cookie, then
    // mov rbx,r9; mov rdi,r8; mov r15,rdx; mov [rsp+40h],rdx; mov r13d,3
    const bool json = Hook("Costume JSON writer",
                           "48 89 5C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 A0 FE FF FF 48 81 EC 60 02 00 00 "
                           "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 50 01 00 00 49 8B D9 49 8B F8 4C 8B FA 48 89 54 24 40 "
                           "41 BD 03 00 00 00",
                           &HkWriteJson, reinterpret_cast<void**>(&oWriteJson));
    // Matchmaking request serializer: lea rbp,[rsp-60h]; sub rsp,160h; cookie; mov r14,rdx;
    // mov [rsp+60h],rdx; mov rdi,rcx; mov [rsp+58h],rcx; mov [rsp+20h],rdx
    const bool request = Hook("Matchmaking request serializer",
                              "48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 "
                              "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 50 4C 8B F2 48 89 54 24 60 48 8B F9 48 89 4C 24 58 "
                              "48 89 54 24 20 33",
                              &HkRequestToJson, reinterpret_cast<void**>(&oRequestToJson));
    // Profile builder: mov r14d,edx; mov rsi,rcx; mov dword [rsp+70h],1; mov ecx,6890h; call alloc
    const bool build = Hook("Profile builder",
                            "48 89 4C 24 08 53 55 56 57 41 56 48 83 EC 30 44 8B F2 48 8B F1 C7 44 24 70 01 00 00 00 "
                            "B9 90 68 00 00 E8",
                            &HkBuildProfile, reinterpret_cast<void**>(&oBuildProfile));
    // Profile applier: mov r14,rcx; mov r13,rdx; mov rcx,[rcx+10h]; test rcx,rcx; jz; call;
    // mov rdi,rax; lea rcx,[rax+140h]
    const bool apply = Hook("Profile applier",
                            "48 89 5C 24 18 48 89 6C 24 20 56 57 41 55 41 56 41 57 48 83 EC 60 48 8B 05 ?? ?? ?? ?? "
                            "48 33 C4 48 89 44 24 50 4C 8B F1 4C 8B EA 48 8B 49 10 48 85 C9 0F 84 ?? ?? ?? ?? "
                            "E8 ?? ?? ?? ?? 48 8B F8 48 8D 88 40 01 00 00",
                            &HkApplyProfile, reinterpret_cast<void**>(&oApplyProfile));

    g_installed = json && request && build && apply;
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
