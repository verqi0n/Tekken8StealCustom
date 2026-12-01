#include "unlock.h"

#include <cstdint>

#include <MinHook.h>

#include "config.h"
#include "log.h"
#include "memory.h"
#include "parts.h"

namespace unlock {
namespace {
// bool IsUnlocked(table, unlockId)
using IsUnlockedFn = bool(__fastcall*)(const uint8_t* table, uint32_t unlockId);
// int LockState(table, unlockId): 1 = locked, 0 = unlocked, 2 = unlocked and not seen yet
using LockStateFn = int(__fastcall*)(const uint8_t* table, uint32_t unlockId);

constexpr int kStateUnlocked = 0;
constexpr int kStateLocked = 1;

IsUnlockedFn oIsUnlocked = nullptr;
LockStateFn oLockState = nullptr;
bool g_installed = false;
bool g_wasOverriding = false;  // only for the log

// The answer is changed only for the player's own unlock table, and only inside the editor.
bool Overriding(const uint8_t* table) {
    if (!g_installed || !config::Get().unlockInEditor || !parts::EditorOpen()) {
        g_wasOverriding = false;
        return false;
    }
    if (!table || table != parts::UnlockTable()) return false;
    if (!g_wasOverriding) {
        g_wasOverriding = true;
        LOG("Customization editor open: every part is available until it is closed");
    }
    return true;
}

bool __fastcall HkIsUnlocked(const uint8_t* table, uint32_t unlockId) {
    if (oIsUnlocked(table, unlockId)) return true;
    return Overriding(table);
}

int __fastcall HkLockState(const uint8_t* table, uint32_t unlockId) {
    const int state = oLockState(table, unlockId);
    if (state == kStateLocked && Overriding(table)) return kStateUnlocked;
    return state;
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

    // IsUnlocked: mov r9,rcx; test edx,edx; jnz; mov al,1; ret; mov r8d,edx; shr r8d,3;
    // cmp r8d,5B8D8h; jb; xor al,al; ret; ...; test [r8+r9+10h],dl; setnz al; ret
    const bool isUnlocked = Hook("Unlock check",
                                 "4C 8B C9 85 D2 75 03 B0 01 C3 44 8B C2 41 C1 E8 03 41 81 F8 D8 B8 05 00 72 03 32 C0 C3 "
                                 "0F B6 CA BA 01 00 00 00 83 E1 07 D2 E2 43 84 54 08 10 0F 95 C0 C3",
                                 &HkIsUnlocked, reinterpret_cast<void**>(&oIsUnlocked));
    // LockState: mov [rsp+8],rbx; mov r8d,edx; mov r10d,edx; shr r8d,3; mov rbx,rcx; mov r9d,1;
    // test edx,edx; jz; cmp r8d,5B8D8h; jae
    const bool lockState = Hook("Lock state getter",
                                "48 89 5C 24 08 44 8B C2 44 8B D2 41 C1 E8 03 48 8B D9 41 B9 01 00 00 00 85 D2 74 22 "
                                "41 81 F8 D8 B8 05 00 73 47",
                                &HkLockState, reinterpret_cast<void**>(&oLockState));

    g_installed = isUnlocked && lockState;
    LOG("Every part available while customizing: %s",
        !g_installed ? "unavailable in this game version"
                     : config::Get().unlockInEditor ? "on" : "off (UnlockInEditor=0)");
    return g_installed;
}

bool IsActive() { return g_installed && config::Get().unlockInEditor; }
}  // namespace unlock
