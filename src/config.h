#pragma once
#include <filesystem>

struct Config {
    int toggleKey = 0x2D;  // VK_INSERT
    float uiScale = 0.0f;  // 0 = automatic (based on window height)
};

namespace config {
// Folder that holds everything the mod writes: <plugins>/StealCustom
const std::filesystem::path& DataDir();
void Init(const std::filesystem::path& dataDir);
const Config& Get();

// Every custom outfit leaves this PC as the default costume, whether its parts are unlocked or
// not (for tournaments that do not allow custom outfits). Off unless the player turns it on in
// the window; the choice is kept in StealCustom.ini. Safe from any thread.
bool ForceDefault();
void SetForceDefault(bool on);
}
