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
}
