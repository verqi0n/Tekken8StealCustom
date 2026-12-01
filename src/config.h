#pragma once
#include <filesystem>

struct Config {
    int toggleKey = 0x2D;  // VK_INSERT
    float uiScale = 0.0f;  // 0 = automatic (based on window height)
    bool showLockedParts = true;  // list locked parts while customizing a character
    bool unlockInEditor = true;  // every part can be equipped while customizing a character
    bool defaultWhenLocked = true;  // outfits with locked parts leave this PC as the default costume
};

namespace config {
// Folder that holds everything the mod writes: <plugins>/StealCustom
const std::filesystem::path& DataDir();
void Init(const std::filesystem::path& dataDir);
const Config& Get();
}
