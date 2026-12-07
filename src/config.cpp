#include "config.h"

#include <atomic>
#include <cstdio>
#include <string>
#include <windows.h>

namespace config {
namespace {
std::filesystem::path g_dataDir;
std::filesystem::path g_ini;
Config g_config;
std::atomic<bool> g_forceDefault{false};  // read by the game's threads, set by the window

const wchar_t* kDefaultIni =
    L"[StealCustom]\r\n"
    L"; Virtual-key code that shows/hides the window (0x2D = Insert, 0x70 = F1, 0x71 = F2...)\r\n"
    L"ToggleKey=0x2D\r\n"
    L"; Window scale. 0 = automatic (based on the game resolution)\r\n"
    L"UiScale=0\r\n"
    L"; 1 = other players get the default costume instead of any custom outfit, also when you own\r\n"
    L";     every part of it. Set with the checkbox in the window.\r\n"
    L"ForceDefault=0\r\n";
}  // namespace

const std::filesystem::path& DataDir() { return g_dataDir; }
const Config& Get() { return g_config; }

bool ForceDefault() { return g_forceDefault.load(std::memory_order_relaxed); }

void SetForceDefault(bool on) {
    g_forceDefault.store(on, std::memory_order_relaxed);
    if (!g_ini.empty()) WritePrivateProfileStringW(L"StealCustom", L"ForceDefault", on ? L"1" : L"0", g_ini.c_str());
}

void Init(const std::filesystem::path& dataDir) {
    g_dataDir = dataDir;
    std::error_code ec;
    std::filesystem::create_directories(dataDir, ec);

    g_ini = dataDir / L"StealCustom.ini";
    const auto& ini = g_ini;
    if (!std::filesystem::exists(ini, ec)) {
        FILE* f = nullptr;
        if (_wfopen_s(&f, ini.c_str(), L"wb") == 0 && f) {
            fputws(kDefaultIni, f);
            fclose(f);
        }
    }

    wchar_t buf[64];
    GetPrivateProfileStringW(L"StealCustom", L"ToggleKey", L"0x2D", buf, 64, ini.c_str());
    const int key = static_cast<int>(wcstol(buf, nullptr, 0));
    if (key > 0 && key < 256) g_config.toggleKey = key;

    GetPrivateProfileStringW(L"StealCustom", L"UiScale", L"0", buf, 64, ini.c_str());
    const float scale = static_cast<float>(_wtof(buf));
    if (scale >= 0.5f && scale <= 4.0f) g_config.uiScale = scale;

    g_forceDefault.store(GetPrivateProfileIntW(L"StealCustom", L"ForceDefault", 0, ini.c_str()) != 0);
}
}  // namespace config
