#include "config.h"

#include <cstdio>
#include <string>
#include <windows.h>

namespace config {
namespace {
std::filesystem::path g_dataDir;
Config g_config;

const wchar_t* kDefaultIni =
    L"[StealCustom]\r\n"
    L"; Virtual-key code that shows/hides the window (0x2D = Insert, 0x70 = F1, 0x71 = F2...)\r\n"
    L"ToggleKey=0x2D\r\n"
    L"; Window scale. 0 = automatic (based on the game resolution)\r\n"
    L"UiScale=0\r\n"
    L"; 1 = while customizing a character, list the parts that are still locked\r\n"
    L"ShowLockedParts=1\r\n"
    L"; 1 = while customizing a character, every part is shown and can be equipped. Outside the\r\n"
    L";     editor the parts you do not own are locked as usual\r\n"
    L"UnlockInEditor=1\r\n"
    L"; 1 = an outfit with locked parts reaches other players and the server as the character's\r\n"
    L";     default costume, while you keep seeing the custom outfit\r\n"
    L"DefaultWhenLocked=1\r\n";
}  // namespace

const std::filesystem::path& DataDir() { return g_dataDir; }
const Config& Get() { return g_config; }

void Init(const std::filesystem::path& dataDir) {
    g_dataDir = dataDir;
    std::error_code ec;
    std::filesystem::create_directories(dataDir, ec);

    const auto ini = dataDir / L"StealCustom.ini";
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

    g_config.showLockedParts = GetPrivateProfileIntW(L"StealCustom", L"ShowLockedParts", 1, ini.c_str()) != 0;
    g_config.unlockInEditor = GetPrivateProfileIntW(L"StealCustom", L"UnlockInEditor", 1, ini.c_str()) != 0;
    g_config.defaultWhenLocked = GetPrivateProfileIntW(L"StealCustom", L"DefaultWhenLocked", 1, ini.c_str()) != 0;
}
}  // namespace config
