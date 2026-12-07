#include "outbound.h"

#include <cstring>
#include <intrin.h>
#include <map>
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
// entry+0x10 and is not used; a null entry writes an empty object. Not everything it writes
// leaves the game, see g_jsonSenders.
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

// Session players: a global list (vector of pointers) the game searches by player id. Id 1 is
// the local player; the others are created for the players a received profile describes.
constexpr int kLocalPlayerId = 1;
constexpr size_t kPlayerId = 0x08;      // int32
constexpr size_t kPlayerSide = 0x18;    // int8, index of the player's entry in the battle setup
constexpr size_t kPlayerUserId = 0x60;  // std::string, the account id in decimal
constexpr size_t kMaxSessionPlayers = 64;
// Matchmaking request
constexpr size_t kRequestEntry = 0x28;  // pointer to the costume entry it serializes
// Profile blob
constexpr size_t kProfileChara = 0x00;        // int32
constexpr size_t kProfileCostumeType = 0x04;  // uint32, repeats the entry's costume type
constexpr size_t kProfileEntry = 0x100;
constexpr size_t kProfileUserId = 0x6868;  // NUL-terminated copy of the player's account id
constexpr size_t kProfileUserIdSize = 19;
// ApplyProfile context
constexpr size_t kContextPlayer = 0x10;  // session player the profile belongs to
constexpr size_t kContextSetup = 0x18;   // battle setup
// Battle setup
constexpr size_t kSetupFirstEntry = 0x6E0;
constexpr int kSetupEntryCount = 3;

// How long an identical log line of the same route is held back.
constexpr ULONGLONG kLogRepeatMs = 60000;

WriteJsonFn oWriteJson = nullptr;
RequestToJsonFn oRequestToJson = nullptr;
BuildProfileFn oBuildProfile = nullptr;
ApplyProfileFn oApplyProfile = nullptr;
ConstructEntryFn g_constructEntry = nullptr;
uint8_t** g_sessionPlayers = nullptr;  // the game's pointer to the session player list

// The callers of the JSON writer that send what it writes to the server, known by the address
// their call returns to. The writer has two more callers that must be left alone: the function
// the game's screens use to draw a session player (GetCharaCustomizeJson), where a replaced
// costume would show up on this PC, and one that writes the opponent's costume.
struct JsonSender {
    const char* route;
    const uint8_t* returnAddress;
};
JsonSender g_jsonSenders[] = {
    {"session player data", nullptr},  // player matches and online practice
    {"ghost data", nullptr},
    {"profile avatar", nullptr},
};
bool g_matchmaking = false;            // the matchmaking request hook is in
bool g_sessions = false;               // the three session hooks are in

struct LoggedLine {
    std::string text;
    ULONGLONG tick = 0;
};

std::mutex g_mutex;
Replacement g_last;
Entry g_keptEntry;    // the last outfit that was replaced on its way out, as the game held it
int g_keptChara = -1; // and the character that wears it
std::map<std::string, LoggedLine> g_logged;

// Logs a line unless the same route logged the same line a moment ago (some requests are sent
// over and over).
void LogOnce(const std::string& route, const std::string& line) {
    const ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> lock(g_mutex);
    LoggedLine& last = g_logged[route];
    if (last.text == line && now - last.tick < kLogRepeatMs) return;
    last.text = line;
    last.tick = now;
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
// replaced, with `out` holding the default costume to send instead. `knownChara` is the
// character that wears it when the caller can tell, or -1.
//
// A custom outfit is replaced when it has locked parts, and always when the player asked for
// that. Without the option, an outfit that cannot be checked is sent as it is.
bool ReplacementFor(const uint8_t* address, const char* route, Entry& out, int knownChara = -1) {
    out.resize(game::kEntrySize);
    if (!mem::SafeCopy(out.data(), address, game::kEntrySize) || !IsCustom(out)) return false;

    const uint8_t* slot = out.data() + game::kEntrySlot;
    const int chara = knownChara >= 0 && knownChara < game::kMaxCharacters
                          ? knownChara
                          : game::OutfitCharacter(address + game::kEntrySlot, slot);
    const std::string what = std::string("Outgoing custom outfit (") + route + ") of " +
                             (chara >= 0 ? game::CharacterName(chara) : std::string("an unknown character"));
    const bool always = config::ForceDefault();

    std::vector<parts::LockedPart> locked;
    const bool checked = chara >= 0 && parts::LockedInSlot(chara, slot, locked);
    if (!always) {
        if (chara < 0) {
            LogOnce(route, what + ": sent unchanged");
            return false;
        }
        if (!checked) {
            LogOnce(route, what + " could not be checked: sent unchanged");
            return false;
        }
        if (locked.empty()) {
            LogOnce(route, what + " has no locked parts: sent unchanged");
            return false;
        }
    }

    std::string line;
    if (locked.empty()) {
        line = what + (checked ? " has no locked parts" : " could not be checked") +
               ", sent as the default costume because every custom outfit is";
    } else {
        line = what + " has " + std::to_string(locked.size()) + " locked part(s), sent as the default costume: ";
        for (size_t i = 0; i < locked.size(); ++i) line += (i ? ", " : "") + locked[i].name;
    }
    LogOnce(route, line);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_keptEntry = out;
        g_keptChara = chara;
        g_last.valid = true;
        g_last.chara = chara;
        g_last.lockedParts = static_cast<int>(locked.size());
        g_last.tick = GetTickCount64();
    }
    MakeDefault(out);
    return true;
}

// ---------------------------------------------------------------------------
// Costume as JSON
// ---------------------------------------------------------------------------
// The route of the sender whose call to the JSON writer returns to `returnAddress`, or nullptr
// when the caller keeps the JSON in the game.
const char* SenderRoute(const void* returnAddress) {
    for (const JsonSender& sender : g_jsonSenders) {
        if (sender.returnAddress && sender.returnAddress == returnAddress) return sender.route;
    }
    return nullptr;
}

bool __fastcall HkWriteJson(uint32_t costumeType, const uint8_t* entry, const uint8_t* banFlag, void* json) {
    const char* route = entry && g_sessions ? SenderRoute(_ReturnAddress()) : nullptr;
    if (route) {
        Entry replacement;
        if (ReplacementFor(entry, route, replacement))
            return oWriteJson(game::kCostumeDefault, replacement.data(), banFlag, json);
    }
    return oWriteJson(costumeType, entry, banFlag, json);
}

void* __fastcall HkRequestToJson(uint8_t* request, void* json) {
    uint8_t* entry = nullptr;
    if (!request || !mem::SafeRead(request + kRequestEntry, entry) || !entry)
        return oRequestToJson(request, json);

    Entry replacement;
    if (!ReplacementFor(entry, "matchmaking request", replacement)) return oRequestToJson(request, json);

    // The request only points at the entry: aim it at the default costume while it is
    // serialized, then put the pointer back.
    uint8_t* substitute = replacement.data();
    if (!mem::SafeCopy(request + kRequestEntry, &substitute, sizeof(substitute))) {
        LogOnce("matchmaking request", "The matchmaking request could not be changed: sent unchanged");
        return oRequestToJson(request, json);
    }
    void* result = oRequestToJson(request, json);
    mem::SafeCopy(request + kRequestEntry, &entry, sizeof(entry));
    return result;
}

// ---------------------------------------------------------------------------
// Match start message of a session
// ---------------------------------------------------------------------------
uint8_t** __fastcall HkBuildProfile(uint8_t** out, int playerId) {
    uint8_t** result = oBuildProfile(out, playerId);
    // The host also builds the profile of its opponent; that one is not ours to change.
    uint8_t* profile = nullptr;
    if (!g_sessions || playerId != kLocalPlayerId || !out || !mem::SafeRead(out, profile) || !profile) return result;

    LogOnce("session host", "Hosting a session match: building the match start message");
    int chara = -1;
    if (!mem::SafeRead(profile + kProfileChara, chara)) chara = -1;
    Entry replacement;
    if (ReplacementFor(profile + kProfileEntry, "match start message", replacement, chara)) {
        const uint32_t type = game::kCostumeDefault;
        mem::SafeCopy(profile + kProfileEntry, replacement.data(), game::kEntrySize);
        mem::SafeCopy(profile + kProfileCostumeType, &type, sizeof(type));
    }
    return result;
}

// Account id of the local session player. False when it cannot be read.
bool LocalUserId(std::string& id) {
    uint8_t* list = nullptr;
    uint8_t** begin = nullptr;
    uint8_t** end = nullptr;
    if (!g_sessionPlayers || !mem::SafeRead(g_sessionPlayers, list) || !list || !mem::SafeRead(list, begin) ||
        !mem::SafeRead(list + sizeof(void*), end) || !begin || end < begin)
        return false;
    const size_t count = static_cast<size_t>(end - begin);
    if (count > kMaxSessionPlayers) return false;
    for (size_t i = 0; i < count; ++i) {
        uint8_t* player = nullptr;
        int playerId = 0;
        if (!mem::SafeRead(begin + i, player) || !player || !mem::SafeRead(player + kPlayerId, playerId)) continue;
        if (playerId == kLocalPlayerId) return mem::SafeReadStdString(player + kPlayerUserId, id) && !id.empty();
    }
    return false;
}

enum class Owner { Local, Other, Unknown };

// Whose profile a blob is: the game stores the account id of the player it describes.
Owner ProfileOwner(const uint8_t* profile) {
    char raw[kProfileUserIdSize + 1] = {};
    std::string local;
    if (!mem::SafeCopy(raw, profile + kProfileUserId, kProfileUserIdSize) || raw[0] == '\0' || !LocalUserId(local))
        return Owner::Unknown;
    return local == raw ? Owner::Local : Owner::Other;
}

// The setup entry that holds the outfit last replaced on its way out, when the player still
// wears it. Returns its index, or -1.
int FindWornOutfit(const uint8_t* setup, Entry& worn) {
    Entry kept;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        kept = g_keptEntry;
    }
    if (kept.size() != game::kEntrySize) return -1;
    worn.resize(game::kEntrySize);
    for (int i = 0; i < kSetupEntryCount; ++i) {
        const uint8_t* entry = setup + kSetupFirstEntry + i * game::kEntrySize;
        if (mem::SafeCopy(worn.data(), entry, game::kEntrySize) && IsCustom(worn) &&
            game::SameOutfitItems(worn.data() + game::kEntrySlot, kept.data() + game::kEntrySlot))
            return i;
    }
    return -1;
}

int8_t PlayerSide(const uint8_t* player) {
    int8_t side = -1;
    if (!mem::SafeRead(player + kPlayerSide, side) || side >= kSetupEntryCount) return -1;
    return side;
}

bool __fastcall HkApplyProfile(uint8_t* context, uint8_t* profile) {
    uint8_t* player = nullptr;
    uint8_t* setup = nullptr;
    if (!g_sessions || !context || !profile || !mem::SafeRead(context + kContextPlayer, player) || !player ||
        !mem::SafeRead(context + kContextSetup, setup) || !setup)
        return oApplyProfile(context, profile);

    LogOnce("session guest", "A session host sent its match start message");
    // Only a profile that describes the local player matters, and only while the outfit that
    // was replaced on its way out is still the one being worn (the player may have picked the
    // default costume since). When the game does not tell whose profile it is, it counts as
    // ours if it is about to overwrite that very outfit.
    Entry worn;
    const int wornIndex = FindWornOutfit(setup, worn);
    const Owner owner = wornIndex >= 0 ? ProfileOwner(profile) : Owner::Other;
    const bool ours = owner == Owner::Local || (owner == Owner::Unknown && wornIndex == PlayerSide(player));

    const bool result = oApplyProfile(context, profile);
    if (!ours || !result) return result;

    const int8_t side = PlayerSide(player);
    if (side < 0) return result;
    uint8_t* target = setup + kSetupFirstEntry + side * game::kEntrySize;
    uint32_t type = game::kCostumeCustom;
    if (!mem::SafeRead(target + game::kEntryCostumeType, type)) return result;
    if (type != game::kCostumeDefault) {
        LogOnce("received profile",
                "The host sent your costume with type " + std::to_string(type) + ": applied as it is");
        return result;
    }
    int chara = -1, keptChara = -1;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        keptChara = g_keptChara;
    }
    if (keptChara >= 0 && mem::SafeRead(profile + kProfileChara, chara) && chara != keptChara) {
        LogOnce("received profile", "The host sent your costume for another character: applied as it is");
        return result;
    }

    // The host answered with the default costume it was told about: keep showing the outfit.
    // Only the costume goes back; the rest of the entry stays as the game just wrote it.
    const bool ok = mem::SafeCopy(target + game::kEntryCostumeType, worn.data() + game::kEntryCostumeType,
                                  sizeof(uint32_t)) &&
                    mem::SafeCopy(target + game::kEntrySlot, worn.data() + game::kEntrySlot, game::kSlotSize);
    LogOnce("received profile",
            ok ? "The host sent back the default costume: the custom outfit stays in the local match data"
               : "The host sent back the default costume and the custom outfit could not be restored");
    return result;
}

// ---------------------------------------------------------------------------
// Installation
// ---------------------------------------------------------------------------
struct PendingHook {
    const char* name = "";
    uint8_t* target = nullptr;
};

// Finds a function and prepares its hook, without enabling it.
bool Prepare(const char* name, const char* pattern, void* detour, void** original, PendingHook& hook) {
    hook = {name, mem::FindPattern(pattern)};
    if (!hook.target) {
        LOG("%s not found", name);
        return false;
    }
    if (MH_CreateHook(hook.target, detour, original) != MH_OK) {
        LOG("%s could not be hooked", name);
        hook.target = nullptr;
        return false;
    }
    return true;
}

bool Enable(const PendingHook& hook) {
    if (hook.target && MH_EnableHook(hook.target) == MH_OK) return true;
    LOG("%s could not be enabled", hook.name);
    return false;
}

void Discard(const PendingHook& hook) {
    if (!hook.target) return;
    MH_DisableHook(hook.target);
    MH_RemoveHook(hook.target);
}

// Number of bytes a pattern describes.
size_t PatternLength(const char* pattern) {
    size_t length = 0;
    for (const char* c = pattern; *c;) {
        if (*c == ' ') {
            ++c;
            continue;
        }
        ++length;
        while (*c && *c != ' ') ++c;
    }
    return length;
}

// Where a call returns to. `pattern` ends with the call (E8 and its four operand bytes), which
// must go to `callee`. Returns nullptr when the call is not found.
const uint8_t* ReturnAddressOfCall(const char* pattern, const uint8_t* callee) {
    uint8_t* match = mem::FindPattern(pattern);
    if (!match || !callee) return nullptr;
    const int length = static_cast<int>(PatternLength(pattern));
    return mem::Rip(match, length - 4, length) == callee ? match + length : nullptr;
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

    // Session player list, as the profile builder reads it: mov [rsi],rdi; mov dword [rsp+70h],3;
    // mov rcx,[g_sessionPlayers]; test rcx,rcx; jz; mov edx,r14d; call FindPlayer
    if (uint8_t* m = mem::FindPattern("48 89 3E C7 44 24 70 03 00 00 00 48 8B 0D ?? ?? ?? ?? 48 85 C9 0F 84 ?? ?? ?? ?? "
                                      "41 8B D6 E8")) {
        g_sessionPlayers = reinterpret_cast<uint8_t**>(mem::Rip(m, 14, 18));
    } else {
        LOG("Session player list not found (received profiles are matched by the outfit they overwrite)");
    }

    // Matchmaking request serializer: lea rbp,[rsp-60h]; sub rsp,160h; cookie; mov r14,rdx;
    // mov [rsp+60h],rdx; mov rdi,rcx; mov [rsp+58h],rcx; mov [rsp+20h],rdx
    PendingHook request;
    g_matchmaking = Prepare("Matchmaking request serializer",
                            "48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 A0 48 81 EC 60 01 00 00 "
                            "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 50 4C 8B F2 48 89 54 24 60 48 8B F9 48 89 4C 24 58 "
                            "48 89 54 24 20 33",
                            &HkRequestToJson, reinterpret_cast<void**>(&oRequestToJson), request) &&
                    Enable(request);

    // The session hooks only make sense together: sending the default costume without keeping
    // the outfit locally would also hide it from the player, and the other way round the outfit
    // would still leave by the route that is not covered. So it is all three or none.
    // JSON writer: saves the registers, reserves 0x260 bytes, sets the stack cookie, then
    // mov rbx,r9; mov rdi,r8; mov r15,rdx; mov [rsp+40h],rdx; mov r13d,3
    PendingHook json, build, apply;
    const bool jsonOk = Prepare("Costume JSON writer",
                                "48 89 5C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 A0 FE FF FF 48 81 EC 60 02 00 00 "
                                "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 50 01 00 00 49 8B D9 49 8B F8 4C 8B FA 48 89 54 24 40 "
                                "41 BD 03 00 00 00",
                                &HkWriteJson, reinterpret_cast<void**>(&oWriteJson), json);
    // Profile builder: mov r14d,edx; mov rsi,rcx; mov dword [rsp+70h],1; mov ecx,6890h; call alloc
    const bool buildOk = Prepare("Profile builder",
                                 "48 89 4C 24 08 53 55 56 57 41 56 48 83 EC 30 44 8B F2 48 8B F1 C7 44 24 70 01 00 00 00 "
                                 "B9 90 68 00 00 E8",
                                 &HkBuildProfile, reinterpret_cast<void**>(&oBuildProfile), build);
    // Profile applier: mov r14,rcx; mov r13,rdx; mov rcx,[rcx+10h]; test rcx,rcx; jz; call;
    // mov rdi,rax; lea rcx,[rax+140h]
    const bool applyOk = Prepare("Profile applier",
                                 "48 89 5C 24 18 48 89 6C 24 20 56 57 41 55 41 56 41 57 48 83 EC 60 48 8B 05 ?? ?? ?? ?? "
                                 "48 33 C4 48 89 44 24 50 4C 8B F1 4C 8B EA 48 8B 49 10 48 85 C9 0F 84 ?? ?? ?? ?? "
                                 "E8 ?? ?? ?? ?? 48 8B F8 48 8D 88 40 01 00 00",
                                 &HkApplyProfile, reinterpret_cast<void**>(&oApplyProfile), apply);

    // The calls to the JSON writer whose result is sent to the server.
    // Session player data: mov rdx,[r13+20h]; test rdx,rdx; jz; mov ecx,[rdx+10h]; jmp; xor ecx,ecx;
    // mov byte [rsp+20h],0; lea r9,[rbp+40h]; lea r8,[rsp+20h]; call
    g_jsonSenders[0].returnAddress =
        ReturnAddressOfCall("49 8B 55 20 48 85 D2 74 05 8B 4A 10 EB 02 33 C9 C6 44 24 20 00 4C 8D 4D 40 4C 8D 44 24 20 "
                            "E8 ?? ?? ?? ??",
                            json.target);
    // Ghost data: lea r8,[r15+0A50h]; lea rdx,[r15+0A60h]; lea r9,[rbp+130h]; mov ecx,[r15+0A70h]; call
    g_jsonSenders[1].returnAddress =
        ReturnAddressOfCall("4D 8D 87 50 0A 00 00 49 8D 97 60 0A 00 00 4C 8D 8D 30 01 00 00 41 8B 8F 70 0A 00 00 "
                            "E8 ?? ?? ?? ??",
                            json.target);
    // Profile avatar: xor edx,edx; mov rcx,rbx; call GetEntry; lea r8,[r13+11Dh]; lea r9,[rbp+20h];
    // mov rdx,rax; mov ecx,edi; call
    g_jsonSenders[2].returnAddress =
        ReturnAddressOfCall("33 D2 48 8B CB E8 ?? ?? ?? ?? 4D 8D 85 1D 01 00 00 4C 8D 4D 20 48 8B D0 8B CF E8 ?? ?? ?? ??",
                            json.target);
    for (const JsonSender& sender : g_jsonSenders) {
        if (jsonOk && !sender.returnAddress) LOG("Costume JSON of the %s not found: sent as it is", sender.route);
    }
    // Without the session player data the other two session hooks would act on their own.
    const bool sendersOk = g_jsonSenders[0].returnAddress != nullptr;

    g_sessions = jsonOk && sendersOk && buildOk && applyOk && Enable(json) && Enable(build) && Enable(apply);
    if (!g_sessions) {
        Discard(json);
        Discard(build);
        Discard(apply);
    }

    LOG("Default costume for outfits with locked parts: ranked and quick matches %s, player matches %s",
        g_matchmaking ? "on" : "unavailable in this game version",
        g_sessions ? "on" : "unavailable in this game version");
    LOG("Default costume for every custom outfit: %s", config::ForceDefault() ? "on" : "off");
    return IsActive();
}

bool IsActive() { return g_matchmaking || g_sessions; }

bool CoversMatchmaking() { return g_matchmaking; }

bool CoversSessions() { return g_sessions; }

Replacement Last() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_last;
}
}  // namespace outbound
