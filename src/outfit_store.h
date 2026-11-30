#pragma once
#include <filesystem>
#include <string>
#include <vector>

#include "game.h"

// Outfits saved on disk as <DataDir>/outfits/<name>.t8outfit
struct Outfit {
    std::string name;  // file name without extension (UTF-8)
    std::filesystem::path path;
    int charaId = -1;
    std::filesystem::file_time_type modified;
};

namespace outfits {
void Init(const std::filesystem::path& dataDir);

// Re-reads the outfit folder. The list is sorted newest first.
const std::vector<Outfit>& List();
void Refresh();

bool Save(const std::string& name, int charaId, const game::SlotData& data, std::string& error);
bool Load(const Outfit& outfit, game::SlotData& data, std::string& error);
bool Rename(const Outfit& outfit, const std::string& newName, std::string& error);
bool Remove(const Outfit& outfit, std::string& error);

// Removes characters that are not allowed in file names.
std::string SanitizeName(const std::string& name);
bool Exists(const std::string& name);
std::filesystem::path Folder();
}  // namespace outfits
