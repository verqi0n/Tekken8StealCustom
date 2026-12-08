#include <windows.h>

#include <filesystem>

#include "config.h"
#include "game.h"
#include "log.h"
#include "outbound.h"
#include "outfit_store.h"
#include "parts.h"
#include "render_hook.h"
#include "startup_check.h"
#include "unlock.h"

namespace {
HMODULE g_module = nullptr;

std::filesystem::path ModuleDir() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_module, path, MAX_PATH);
    return std::filesystem::path(path).parent_path();
}

// The game window appears once the engine is up; hooking before that is pointless.
void WaitForGameWindow() {
    while (!FindWindowW(L"UnrealWindow", nullptr)) Sleep(500);
}

DWORD WINAPI MainThread(LPVOID) {
    const auto dataDir = ModuleDir() / L"StealCustom";
    config::Init(dataDir);
    logx::Init(dataDir / L"StealCustom.log");
    LOG("StealCustom starting");
    outfits::Init(dataDir);

    WaitForGameWindow();
    if (!game::Init()) LOG("Game data could not be located");
    parts::Init();
    if (!render::Install()) LOG("Overlay could not be installed");
    // First of the game hooks: the game runs these checks once, right after reading its save data.
    startup::Install();
    outbound::Install();
    unlock::Install();
    return 0;
}
}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        DisableThreadLibraryCalls(module);
        if (HANDLE thread = CreateThread(nullptr, 0, &MainThread, nullptr, 0, nullptr)) CloseHandle(thread);
    }
    return TRUE;
}
