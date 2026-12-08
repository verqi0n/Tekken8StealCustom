#include "startup_check.h"

#include <cstdint>

#include <MinHook.h>

#include "log.h"
#include "memory.h"

namespace startup {
namespace {
// Both answer true when the data is fine, and only read: the sequence that calls them is what
// reports the damage.
using PartsCheckFn = bool(__fastcall*)(void* bootSequence);
using SharedCheckFn = bool(__fastcall*)(void* manager);

PartsCheckFn oPartsCheck = nullptr;
SharedCheckFn oSharedCheck = nullptr;
bool g_installed = false;

bool __fastcall HkPartsCheck(void* bootSequence) {
    if (!oPartsCheck(bootSequence)) {
        LOG("Start-up check: a slot holds a locked part. Passed; without the mod the game reports damaged save data");
    }
    return true;
}

bool __fastcall HkSharedCheck(void* manager) {
    if (!oSharedCheck(manager)) {
        LOG("Start-up check: a shared slot and its owner do not agree. Passed; without the mod the game reports "
            "damaged save data");
    }
    return true;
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

    // Check of the parts: mov [rsp+8],rbx ... push r15; sub rsp,50h; mov rax,[globalSave]; test rax,rax;
    // jz; mov r15,[registry]; test r15,r15; jz; lea r12,[rax+1B68h]; mov rcx,[manager]; test rcx,rcx; jz;
    // xorps xmm0,xmm0; movdqu [rsp+20h],xmm0
    const bool partsCheck =
        Hook("Start-up check of the parts",
             "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 54 41 56 41 57 48 83 EC 50 "
             "48 8B 05 ?? ?? ?? ?? 48 85 C0 0F 84 ?? ?? ?? ?? 4C 8B 3D ?? ?? ?? ?? 4D 85 FF 0F 84 ?? ?? ?? ?? "
             "4C 8D A0 68 1B 00 00 48 8B 0D ?? ?? ?? ?? 48 85 C9 0F 84 ?? ?? ?? ?? 0F 57 C0 F3 0F 7F 44 24 20",
             &HkPartsCheck, reinterpret_cast<void**>(&oPartsCheck));
    // Check of the shared slots: mov [rsp+8],rcx; push rbx ... push r15; sub rsp,48h; mov r8d,3Ch;
    // lea rax,[rcx+0F12100h]; xor edi,edi; mov [rsp+0A0h],r8d
    const bool sharedCheck =
        Hook("Start-up check of the shared slots",
             "48 89 4C 24 08 53 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 48 41 B8 3C 00 00 00 "
             "48 8D 81 00 21 F1 00 33 FF 44 89 84 24 A0 00 00 00",
             &HkSharedCheck, reinterpret_cast<void**>(&oSharedCheck));

    g_installed = partsCheck && sharedCheck;
    LOG("Start-up checks of the customization data passed: %s",
        g_installed ? "on" : "unavailable in this game version; an outfit with locked parts makes the game report "
                             "damaged save data");
    return g_installed;
}

bool IsActive() { return g_installed; }
}  // namespace startup
