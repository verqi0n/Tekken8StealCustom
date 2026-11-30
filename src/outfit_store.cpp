#include "outfit_store.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <windows.h>

#include "log.h"

namespace outfits {
namespace {
constexpr char kMagic[4] = {'T', '8', 'S', 'C'};
constexpr uint32_t kVersion = 1;
constexpr const wchar_t* kExtension = L".t8outfit";

#pragma pack(push, 1)
struct FileHeader {
    char magic[4];
    uint32_t version;
    int32_t charaId;
    uint32_t dataSize;
};
#pragma pack(pop)

std::filesystem::path g_folder;
std::vector<Outfit> g_list;

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::filesystem::path PathFor(const std::string& name) { return g_folder / (Widen(name) + kExtension); }

bool ReadHeader(const std::filesystem::path& path, FileHeader& h) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return false;
    const bool ok = fread(&h, sizeof(h), 1, f) == 1;
    fclose(f);
    return ok && memcmp(h.magic, kMagic, 4) == 0 && h.version == kVersion && h.dataSize == game::kSlotSize;
}
}  // namespace

void Init(const std::filesystem::path& dataDir) {
    g_folder = dataDir / L"outfits";
    std::error_code ec;
    std::filesystem::create_directories(g_folder, ec);
    Refresh();
}

std::filesystem::path Folder() { return g_folder; }

const std::vector<Outfit>& List() { return g_list; }

void Refresh() {
    g_list.clear();
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(g_folder, ec)) {
        if (!entry.is_regular_file() || entry.path().extension() != kExtension) continue;
        FileHeader h{};
        if (!ReadHeader(entry.path(), h)) continue;
        Outfit o;
        o.name = Narrow(entry.path().stem().wstring());
        o.path = entry.path();
        o.charaId = h.charaId;
        o.modified = entry.last_write_time(ec);
        g_list.push_back(std::move(o));
    }
    std::sort(g_list.begin(), g_list.end(), [](const Outfit& a, const Outfit& b) { return a.modified > b.modified; });
}

std::string SanitizeName(const std::string& name) {
    std::string out;
    for (char c : name) {
        if (strchr("<>:\"/\\|?*", c) || static_cast<unsigned char>(c) < 32) continue;
        out += c;
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    return out;
}

bool Exists(const std::string& name) {
    std::error_code ec;
    return std::filesystem::exists(PathFor(name), ec);
}

bool Save(const std::string& rawName, int charaId, const game::SlotData& data, std::string& error) {
    const std::string name = SanitizeName(rawName);
    if (name.empty()) {
        error = "Please enter a name.";
        return false;
    }
    if (data.size() != game::kSlotSize) {
        error = "Unexpected outfit size.";
        return false;
    }
    FileHeader h{};
    memcpy(h.magic, kMagic, 4);
    h.version = kVersion;
    h.charaId = charaId;
    h.dataSize = static_cast<uint32_t>(data.size());

    const auto path = PathFor(name);
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) {
        error = "Could not create the outfit file.";
        return false;
    }
    const bool ok = fwrite(&h, sizeof(h), 1, f) == 1 && fwrite(data.data(), 1, data.size(), f) == data.size();
    fclose(f);
    if (!ok) {
        error = "Could not write the outfit file.";
        return false;
    }
    LOG("Saved outfit '%s' (chara %d)", name.c_str(), charaId);
    Refresh();
    return true;
}

bool Load(const Outfit& outfit, game::SlotData& data, std::string& error) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, outfit.path.c_str(), L"rb") != 0 || !f) {
        error = "Could not open the outfit file.";
        return false;
    }
    FileHeader h{};
    bool ok = fread(&h, sizeof(h), 1, f) == 1 && memcmp(h.magic, kMagic, 4) == 0 && h.version == kVersion &&
              h.dataSize == game::kSlotSize;
    if (ok) {
        data.assign(h.dataSize, 0);
        ok = fread(data.data(), 1, data.size(), f) == data.size();
    }
    fclose(f);
    if (!ok) error = "The outfit file is damaged.";
    return ok;
}

bool Rename(const Outfit& outfit, const std::string& rawName, std::string& error) {
    const std::string name = SanitizeName(rawName);
    if (name.empty()) {
        error = "Please enter a name.";
        return false;
    }
    if (name == outfit.name) return true;
    if (Exists(name)) {
        error = "An outfit with that name already exists.";
        return false;
    }
    std::error_code ec;
    std::filesystem::rename(outfit.path, PathFor(name), ec);
    if (ec) {
        error = "Could not rename the file.";
        return false;
    }
    Refresh();
    return true;
}

bool Remove(const Outfit& outfit, std::string& error) {
    std::error_code ec;
    if (!std::filesystem::remove(outfit.path, ec) || ec) {
        error = "Could not delete the file.";
        return false;
    }
    LOG("Deleted outfit '%s'", outfit.name.c_str());
    Refresh();
    return true;
}
}  // namespace outfits
