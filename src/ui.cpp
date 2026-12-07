#include "ui.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <set>
#include <vector>
#include <string>

#include <imgui.h>

#include "config.h"
#include "game.h"
#include "log.h"
#include "outbound.h"
#include "outfit_store.h"
#include "parts.h"
#include "render_hook.h"
#include "unlock.h"

namespace ui {
namespace {

constexpr ULONGLONG kHintDurationMs = 10000;
constexpr ULONGLONG kMatchRefreshMs = 500;
constexpr ULONGLONG kNameGlyphsMs = 1000;

const ImVec4 kGreen(0.45f, 0.85f, 0.45f, 1.0f);
const ImVec4 kRed(0.95f, 0.45f, 0.40f, 1.0f);
const ImVec4 kAccent(1.0f, 0.70f, 0.25f, 1.0f);

bool g_visible = false;
bool g_keyWasDown = false;
ULONGLONG g_startTick = 0;
float g_scale = 1.0f;

// Current match
game::MatchPlayer g_players[2];
bool g_matchLoaded = false;
ULONGLONG g_lastMatchRead = 0;

// Saved outfits
int g_selected = -1;          // index into outfits::List()
int g_filterChara = -1;       // -1 = all
int g_lastSelected = -2;      // detects selection changes to follow the outfit's character

// Customization slots
int g_slotChara = -1;         // character whose own slots are listed
int g_targetSlot = 0;         // 0-9 = character slot, 10-49 = shared slot
game::SlotData g_slotCache[game::kTotalSlots];
int g_sharedOwner[game::kTotalSlots];
int g_slotCacheChara = -1;

// Popups
int g_savePlayer = -1;
char g_nameBuf[128] = {};
bool g_openSavePopup = false;
bool g_openRenamePopup = false;
bool g_openDeletePopup = false;
bool g_openApplyPopup = false;
std::string g_popupError;

// Locked parts panel
constexpr ULONGLONG kPartsRefreshMs = 300;
parts::EditorStatus g_editor;
ULONGLONG g_lastPartsQuery = 0;

// Status line
std::string g_status;
bool g_statusError = false;

void SetStatus(const std::string& text, bool error) {
    g_status = text;
    g_statusError = error;
    LOG("%s%s", error ? "Error: " : "", text.c_str());
}

std::string Timestamp() {
    std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H.%M.%S", &local);
    return buf;
}

std::string UniqueName(const std::string& base) {
    std::string name = outfits::SanitizeName(base);
    if (!outfits::Exists(name)) return name;
    for (int i = 2; i < 1000; ++i) {
        std::string candidate = name + " (" + std::to_string(i) + ")";
        if (!outfits::Exists(candidate)) return candidate;
    }
    return name;
}

const Outfit* SelectedOutfit() {
    const auto& list = outfits::List();
    if (g_selected < 0 || g_selected >= static_cast<int>(list.size())) return nullptr;
    return &list[g_selected];
}

void SelectByName(const std::string& name) {
    const auto& list = outfits::List();
    g_selected = -1;
    for (int i = 0; i < static_cast<int>(list.size()); ++i) {
        if (list[i].name == name) g_selected = i;
    }
}

void RefreshMatch(bool force) {
    const ULONGLONG now = GetTickCount64();
    if (!force && now - g_lastMatchRead < kMatchRefreshMs) return;
    g_lastMatchRead = now;
    g_matchLoaded = game::ReadMatchPlayers(g_players);
}

void RefreshSlots(int chara) {
    g_slotCacheChara = chara;
    for (int s = 0; s < game::kTotalSlots; ++s) {
        if (!game::ReadSlot(chara, s, g_slotCache[s])) g_slotCache[s].clear();
        g_sharedOwner[s] = game::IsSharedSlot(s) ? game::SharedSlotOwner(s) : -1;
    }
}

bool SlotUsed(int index) { return game::DescribeSlot(g_slotCache[index]).used; }

// Character whose outfit is stored in a slot (-1 when empty).
int SlotOwner(int index) {
    if (!SlotUsed(index)) return -1;
    return game::IsSharedSlot(index) ? g_sharedOwner[index] : g_slotChara;
}

std::string SlotLabel(int index) {
    std::string label = game::SlotName(index);
    if (g_slotCache[index].empty()) return label;
    if (!SlotUsed(index)) return label + "  (empty)";
    if (game::IsSharedSlot(index)) return label + "  (" + game::CharacterName(g_sharedOwner[index]) + ")";
    return label + "  (custom outfit)";
}

// Name used for files and messages: "Lili slot 4" or "Shared slot 12".
std::string SlotTitle(int index) {
    if (game::IsSharedSlot(index)) return game::SlotName(index);
    return std::string(game::CharacterName(g_slotChara)) + " slot " + std::to_string(index + 1);
}

bool BackupSlot(int index, std::string& savedName, std::string& error) {
    const int owner = SlotOwner(index);
    if (owner < 0) {
        error = "The slot is empty.";
        return false;
    }
    std::string base = "Backup - " + SlotTitle(index);
    if (game::IsSharedSlot(index)) base += std::string(" (") + game::CharacterName(owner) + ")";
    savedName = UniqueName(base + " - " + Timestamp());
    return outfits::Save(savedName, owner, g_slotCache[index], error);
}

bool IsGameFocused() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

void HelpMarker(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------
void DoSaveFromMatch() {
    RefreshMatch(true);
    if (!g_matchLoaded || g_savePlayer < 0) {
        g_popupError = "The match is no longer loaded.";
        return;
    }
    const game::MatchPlayer& p = g_players[g_savePlayer];
    std::string error;
    const std::string name = outfits::SanitizeName(g_nameBuf);
    if (outfits::Exists(name)) {
        g_popupError = "An outfit with that name already exists.";
        return;
    }
    if (!outfits::Save(name, p.charaId, p.slot, error)) {
        g_popupError = error;
        return;
    }
    SelectByName(name);
    SetStatus("Saved \"" + name + "\".", false);
    ImGui::CloseCurrentPopup();
}

void DoApply() {
    const Outfit* outfit = SelectedOutfit();
    if (!outfit) return;
    const int outfitChara = outfit->charaId;
    const int index = g_targetSlot;
    const std::string outfitName = outfit->name;

    game::SlotData data;
    std::string error;
    if (!outfits::Load(*outfit, data, error)) {
        SetStatus(error, true);
        return;
    }

    // Keep a copy of what is being replaced.
    RefreshSlots(g_slotChara);
    if (SlotUsed(index)) {
        std::string backupName;
        if (!BackupSlot(index, backupName, error)) {
            SetStatus("Could not back up the slot, nothing was changed: " + error, true);
            return;
        }
    }

    bool editorUpdated = false;
    if (!game::WriteSlot(g_slotChara, index, outfitChara, data, editorUpdated, error)) {
        SetStatus(error, true);
        return;
    }
    SelectByName(outfitName);
    RefreshSlots(g_slotChara);

    const std::string title = SlotTitle(index);
    std::string msg = title + " now uses \"" + outfitName + "\". To keep it after restarting the game, open "
                      "Customization, select " + title;
    if (game::IsSharedSlot(index)) msg += std::string(" with ") + game::CharacterName(outfitChara);
    msg += " and save it.";
    SetStatus(msg, false);
}

void DoBackup() {
    RefreshSlots(g_slotChara);
    std::string name, error;
    if (!BackupSlot(g_targetSlot, name, error)) {
        SetStatus("Backup failed: " + error, true);
        return;
    }
    SelectByName(name);
    SetStatus("Saved " + SlotTitle(g_targetSlot) + " as \"" + name + "\".", false);
}

// ---------------------------------------------------------------------------
// Sections
// ---------------------------------------------------------------------------
void DrawMatchSection() {
    ImGui::SeparatorText("Current match");
    RefreshMatch(false);
    if (!g_matchLoaded) {
        ImGui::TextDisabled("No match loaded. Open a replay to capture its outfits.");
        return;
    }

    if (ImGui::BeginTable("players", 3, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("player", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("chara", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("action", ImGuiTableColumnFlags_WidthFixed);
        for (int i = 0; i < 2; ++i) {
            const game::MatchPlayer& p = g_players[i];
            const game::SlotInfo info = game::DescribeSlot(p.slot);
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(kAccent, "P%d", i + 1);
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(game::CharacterName(p.charaId).c_str());
            ImGui::SameLine();
            ImGui::TextDisabled(info.used ? "custom outfit" : "default outfit");
            ImGui::TableNextColumn();
            if (ImGui::Button("Save outfit")) {
                g_savePlayer = i;
                const std::string suggestion =
                    UniqueName(std::string(game::CharacterName(p.charaId)) + " - P" + std::to_string(i + 1) + " " +
                               Timestamp());
                snprintf(g_nameBuf, sizeof(g_nameBuf), "%s", suggestion.c_str());
                g_popupError.clear();
                g_openSavePopup = true;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

void DrawOutfitList() {
    ImGui::SeparatorText("Saved outfits");
    const auto& list = outfits::List();

    // Character filter, built from the outfits that exist.
    std::set<int> charas;
    for (const auto& o : list) charas.insert(o.charaId);
    if (g_filterChara >= 0 && !charas.count(g_filterChara)) g_filterChara = -1;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    const std::string filterLabel = g_filterChara < 0 ? "All characters" : game::CharacterName(g_filterChara);
    if (ImGui::BeginCombo("##filter", filterLabel.c_str())) {
        if (ImGui::Selectable("All characters", g_filterChara < 0)) g_filterChara = -1;
        for (int c : charas) {
            if (ImGui::Selectable(game::CharacterName(c).c_str(), g_filterChara == c)) g_filterChara = c;
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Refresh")) {
        const Outfit* sel = SelectedOutfit();
        const std::string keep = sel ? sel->name : "";
        outfits::Refresh();
        SelectByName(keep);
    }
    ImGui::SameLine();
    if (ImGui::Button("Open folder")) {
        ShellExecuteW(nullptr, L"open", outfits::Folder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    const float listHeight = ImGui::GetTextLineHeightWithSpacing() * 8.5f;
    if (ImGui::BeginTable("outfits", 2,
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                              ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0, listHeight))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Character", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 7.0f);
        ImGui::TableHeadersRow();
        int shown = 0;
        for (int i = 0; i < static_cast<int>(list.size()); ++i) {
            const Outfit& o = list[i];
            if (g_filterChara >= 0 && o.charaId != g_filterChara) continue;
            ++shown;
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (ImGui::Selectable(o.name.c_str(), g_selected == i, ImGuiSelectableFlags_SpanAllColumns)) {
                g_selected = i;
            }
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(game::CharacterName(o.charaId).c_str());
            ImGui::PopID();
        }
        if (shown == 0) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("No outfits saved yet.");
        }
        ImGui::EndTable();
    }

    const Outfit* sel = SelectedOutfit();
    ImGui::BeginDisabled(!sel);
    if (ImGui::Button("Rename") && sel) {
        snprintf(g_nameBuf, sizeof(g_nameBuf), "%s", sel->name.c_str());
        g_popupError.clear();
        g_openRenamePopup = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete") && sel) {
        g_openDeletePopup = true;
    }
    ImGui::EndDisabled();
}

// The characters the game lists for selection, sorted by name, for the character picker.
// Empty until the game has loaded its character data.
std::vector<game::Character> PickableCharacters() {
    std::vector<game::Character> list = game::Characters();
    std::erase_if(list, [](const game::Character& c) { return !c.selectable; });
    std::sort(list.begin(), list.end(),
              [](const game::Character& a, const game::Character& b) { return a.name < b.name; });
    return list;
}

void DisabledTooltip(bool disabled, const char* text) {
    if (disabled && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", text);
}

void DrawSlotSection() {
    ImGui::SeparatorText("Customization slots");
    const Outfit* sel = SelectedOutfit();

    // Follow the selected outfit's character whenever the selection changes.
    if (g_selected != g_lastSelected) {
        g_lastSelected = g_selected;
        if (sel) g_slotChara = sel->charaId;
    }
    const std::vector<game::Character> pickable = PickableCharacters();
    if (g_slotChara < 0) {
        if (g_matchLoaded) {
            g_slotChara = g_players[0].charaId;
        } else if (!pickable.empty()) {
            g_slotChara = pickable.front().id;
        } else {
            ImGui::TextDisabled("The game has not loaded its character data yet.");
            return;
        }
    }
    if (g_slotCacheChara != g_slotChara) RefreshSlots(g_slotChara);

    const float labelWidth = ImGui::GetFontSize() * 5.5f;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Character");
    ImGui::SameLine(labelWidth);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    if (ImGui::BeginCombo("##chara", game::CharacterName(g_slotChara).c_str(), ImGuiComboFlags_HeightLarge)) {
        for (const game::Character& c : pickable) {
            if (ImGui::Selectable(c.name.c_str(), g_slotChara == c.id)) g_slotChara = c.id;
        }
        ImGui::EndCombo();
    }
    HelpMarker("Character slots only accept outfits of that character, because every character uses "
               "different customization items. Shared slots accept an outfit of any character.");

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Slot");
    ImGui::SameLine(labelWidth);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
    if (ImGui::BeginCombo("##slot", SlotLabel(g_targetSlot).c_str(), ImGuiComboFlags_HeightLargest)) {
        ImGui::SeparatorText((std::string(game::CharacterName(g_slotChara)) + " slots").c_str());
        for (int s = 0; s < game::kTotalSlots; ++s) {
            if (s == game::kSlotsPerCharacter) ImGui::SeparatorText("Shared slots");
            ImGui::PushID(s);
            if (ImGui::Selectable(SlotLabel(s).c_str(), g_targetSlot == s)) g_targetSlot = s;
            if (g_targetSlot == s && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }

    const bool canOverwrite = sel && (game::IsSharedSlot(g_targetSlot) || sel->charaId == g_slotChara);
    ImGui::SetCursorPosX(labelWidth);
    ImGui::BeginDisabled(!canOverwrite);
    if (ImGui::Button("Overwrite")) {
        RefreshSlots(g_slotChara);
        g_openApplyPopup = true;
    }
    ImGui::EndDisabled();
    std::string why = "Select a saved outfit first.";
    if (sel) {
        why = std::string("\"") + sel->name + "\" is a " + game::CharacterName(sel->charaId) + " outfit. Choose one of " +
              game::CharacterName(sel->charaId) + "'s slots or a shared slot.";
    }
    DisabledTooltip(!canOverwrite, why.c_str());
    if (canOverwrite) ImGui::SetItemTooltip("Write the selected outfit into this slot.");

    ImGui::SameLine();
    const bool canBackup = SlotUsed(g_targetSlot);
    ImGui::BeginDisabled(!canBackup);
    if (ImGui::Button("Backup")) DoBackup();
    ImGui::EndDisabled();
    DisabledTooltip(!canBackup, "This slot is empty.");
    if (canBackup) ImGui::SetItemTooltip("Save this slot as an outfit in the list above.");
}

void DrawMatchOutfitSection() {
    ImGui::SeparatorText("Outfits in online matches");
    ImGui::PushTextWrapPos(0.0f);
    if (!outbound::IsActive()) {
        ImGui::TextDisabled("Not available in this game version: outfits are sent to other players as they are.");
    } else {
        const bool matchmaking = outbound::CoversMatchmaking();
        const bool sessions = outbound::CoversSessions();
        bool always = config::ForceDefault();
        ImGui::Text("%s, other players get your character's default costume instead of %s. You keep seeing "
                    "your outfit.",
                    matchmaking && sessions ? "In online matches"
                                            : matchmaking ? "In ranked and quick matches" : "In player matches",
                    always ? "any custom outfit" : "an outfit with locked parts");
        if (!matchmaking)
            ImGui::TextDisabled("Ranked and quick matches are not covered in this game version.");
        if (!sessions) ImGui::TextDisabled("Player matches are not covered in this game version.");

        if (ImGui::Checkbox("Always send the default costume", &always)) {
            config::SetForceDefault(always);
            LOG("Default costume for every custom outfit: %s", always ? "on" : "off");
        }
        HelpMarker("For tournaments that do not allow custom outfits. Other players get the default costume "
                   "instead of any custom outfit, also when you own every part of it. Preset costumes are sent "
                   "as they are. The choice is kept the next time you start the game.");

        const outbound::Replacement last = outbound::Last();
        if (last.valid) {
            const ULONGLONG minutes = (GetTickCount64() - last.tick) / 60000;
            const std::string when = minutes == 0 ? "just now" : std::to_string(minutes) + " min ago";
            const std::string who = last.chara >= 0 ? game::CharacterName(last.chara) + " outfit" : "An outfit";
            if (last.lockedParts > 0) {
                ImGui::TextColored(kGreen, "Last sent as default: %s with %d locked part%s (%s)", who.c_str(),
                                   last.lockedParts, last.lockedParts == 1 ? "" : "s", when.c_str());
            } else {
                ImGui::TextColored(kGreen, "Last sent as default: %s (%s)", who.c_str(), when.c_str());
            }
        } else {
            ImGui::TextDisabled("Nothing was replaced in this session yet.");
        }
    }
    ImGui::PopTextWrapPos();
}

// ---------------------------------------------------------------------------
// Popups
// ---------------------------------------------------------------------------
void CenterNextPopup() {
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
}

bool NameInput() {
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 22.0f);
    return ImGui::InputText("##name", g_nameBuf, sizeof(g_nameBuf), ImGuiInputTextFlags_EnterReturnsTrue);
}

void PopupError() {
    if (!g_popupError.empty()) ImGui::TextColored(kRed, "%s", g_popupError.c_str());
}

void DrawPopups() {
    if (g_openSavePopup) ImGui::OpenPopup("Save outfit");
    if (g_openRenamePopup) ImGui::OpenPopup("Rename outfit");
    if (g_openDeletePopup) ImGui::OpenPopup("Delete outfit");
    if (g_openApplyPopup) ImGui::OpenPopup("Overwrite slot");
    g_openSavePopup = g_openRenamePopup = g_openDeletePopup = g_openApplyPopup = false;

    CenterNextPopup();
    if (ImGui::BeginPopupModal("Save outfit", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Name:");
        const bool enter = NameInput();
        PopupError();
        if (ImGui::Button("Save") || enter) DoSaveFromMatch();
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    CenterNextPopup();
    if (ImGui::BeginPopupModal("Rename outfit", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("New name:");
        const bool enter = NameInput();
        PopupError();
        if (ImGui::Button("Rename") || enter) {
            if (const Outfit* sel = SelectedOutfit()) {
                std::string error;
                const std::string newName = outfits::SanitizeName(g_nameBuf);
                if (outfits::Rename(*sel, newName, error)) {
                    SelectByName(newName);
                    ImGui::CloseCurrentPopup();
                } else {
                    g_popupError = error;
                }
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    CenterNextPopup();
    if (ImGui::BeginPopupModal("Delete outfit", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const Outfit* sel = SelectedOutfit();
        if (!sel) {
            ImGui::CloseCurrentPopup();
        } else {
            ImGui::Text("Delete \"%s\"?", sel->name.c_str());
            ImGui::TextDisabled("This only deletes the saved file, not any in-game slot.");
            if (ImGui::Button("Delete")) {
                std::string error;
                const std::string name = sel->name;
                if (outfits::Remove(*sel, error)) {
                    g_selected = -1;
                    SetStatus("Deleted \"" + name + "\".", false);
                } else {
                    SetStatus(error, true);
                }
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    CenterNextPopup();
    if (ImGui::BeginPopupModal("Overwrite slot", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const Outfit* sel = SelectedOutfit();
        if (!sel) {
            ImGui::CloseCurrentPopup();
        } else {
            const bool used = SlotUsed(g_targetSlot);
            ImGui::Text("Replace %s with \"%s\"?", SlotTitle(g_targetSlot).c_str(), sel->name.c_str());
            if (game::IsSharedSlot(g_targetSlot))
                ImGui::TextDisabled("The shared slot will hold a %s outfit.", game::CharacterName(sel->charaId).c_str());
            if (used)
                ImGui::TextDisabled("The current content of the slot is saved as a backup outfit first.");
            else
                ImGui::TextDisabled("The slot is currently empty.");
            if (ImGui::Button("Overwrite")) {
                DoApply();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void DrawHint() {
    const ULONGLONG elapsed = GetTickCount64() - g_startTick;
    if (g_visible || elapsed > kHintDurationMs) return;
    const float pad = 12.0f * g_scale;
    ImGui::SetNextWindowPos(ImVec2(pad, pad));
    ImGui::SetNextWindowBgAlpha(0.75f);
    ImGui::Begin("##hint", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings);
    char key[32] = "Insert";
    if (config::Get().toggleKey != VK_INSERT) {
        const UINT scan = MapVirtualKeyW(config::Get().toggleKey, MAPVK_VK_TO_VSC);
        GetKeyNameTextA(static_cast<LONG>(scan << 16), key, sizeof(key));
    }
    ImGui::Text("StealCustom loaded - press %s to open", key);
    ImGui::End();
}

// ---------------------------------------------------------------------------
// Locked parts panel (top-right, while customizing a character)
// ---------------------------------------------------------------------------
void RefreshLockedParts() {
    const ULONGLONG now = GetTickCount64();
    if (now - g_lastPartsQuery < kPartsRefreshMs) return;
    g_lastPartsQuery = now;
    g_editor = parts::Query();
    // Runs before the frame starts, so new characters are in the font atlas when drawing.
    for (const auto& part : g_editor.locked) render::RequestGlyphs(part.name);
}

// What other players get for an outfit that is replaced, or nullptr when none is.
const char* ReplacedNote() {
    if (outbound::CoversMatchmaking() && outbound::CoversSessions()) return "Other players will see the default costume.";
    if (outbound::CoversMatchmaking()) return "Ranked and quick matches will get the default costume.";
    if (outbound::CoversSessions()) return "Player matches will get the default costume.";
    return nullptr;
}

void DrawLockedParts() {
    if (!g_editor.active) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float pad = 16.0f * g_scale;
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - pad, vp->WorkPos.y + pad), ImGuiCond_Always,
                            ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.80f);
    ImGui::Begin("##lockedparts", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings);

    ImGui::TextColored(kAccent, unlock::IsActive() ? "Parts you do not own" : "Locked parts");
    ImGui::SameLine();
    std::string where = std::string(game::CharacterName(g_editor.chara)) + " - " + game::SlotName(g_editor.slotIndex);
    ImGui::TextDisabled("%s", where.c_str());
    ImGui::Separator();

    if (!g_editor.readOk) {
        ImGui::TextDisabled("Waiting for the slot data...");
    } else if (g_editor.locked.empty()) {
        ImGui::TextColored(kGreen, "You own every part of this outfit");
        if (config::ForceDefault() && ReplacedNote()) ImGui::TextDisabled("%s", ReplacedNote());
    } else {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetFontSize() * 22.0f);
        for (const auto& part : g_editor.locked) {
            ImGui::Bullet();
            ImGui::TextColored(kRed, "%s", part.name.c_str());
        }
        if (ReplacedNote()) ImGui::TextDisabled("%s", ReplacedNote());
        ImGui::PopTextWrapPos();
    }
    if (unlock::IsActive()) ImGui::TextDisabled("Every part can be equipped while customizing.");
    ImGui::End();
}
}  // namespace

void ApplyStyle(float scale) {
    g_scale = scale;
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.PopupRounding = 4.0f;
    style.WindowPadding = ImVec2(12, 12);
    style.FramePadding = ImVec2(8, 5);
    style.ItemSpacing = ImVec2(8, 7);
    style.Colors[ImGuiCol_WindowBg].w = 0.94f;
    style.Colors[ImGuiCol_Button] = ImVec4(0.55f, 0.32f, 0.10f, 0.85f);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.75f, 0.45f, 0.15f, 1.0f);
    style.Colors[ImGuiCol_ButtonActive] = ImVec4(0.90f, 0.55f, 0.20f, 1.0f);
    style.Colors[ImGuiCol_Header] = ImVec4(0.55f, 0.32f, 0.10f, 0.55f);
    style.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.75f, 0.45f, 0.15f, 0.80f);
    style.Colors[ImGuiCol_HeaderActive] = ImVec4(0.90f, 0.55f, 0.20f, 1.0f);
    style.ScaleAllSizes(scale);
    g_startTick = GetTickCount64();
}

void Tick() {
    const bool down = (GetAsyncKeyState(config::Get().toggleKey) & 0x8000) != 0;
    if (down && !g_keyWasDown && IsGameFocused()) {
        g_visible = !g_visible;
        if (g_visible) {
            outfits::Refresh();
            for (const auto& o : outfits::List()) render::RequestGlyphs(o.name);
            g_slotCacheChara = -1;
            RefreshMatch(true);
        }
    }
    g_keyWasDown = down;
    RefreshLockedParts();

    // Character names come from the game in its language. Runs before the frame starts, so
    // their characters are in the font atlas when drawing.
    static ULONGLONG lastNameGlyphs = 0;
    const ULONGLONG now = GetTickCount64();
    if ((g_visible || g_editor.active) && now - lastNameGlyphs >= kNameGlyphsMs) {
        lastNameGlyphs = now;
        for (const game::Character& c : game::Characters()) render::RequestGlyphs(c.name);
    }
}

bool IsVisible() { return g_visible; }

bool WantsRender() {
    return g_visible || g_editor.active || GetTickCount64() - g_startTick < kHintDurationMs;
}

void Draw() {
    DrawHint();
    DrawLockedParts();
    if (!g_visible) return;

    const float s = g_scale;
    ImGui::SetNextWindowSize(ImVec2(560 * s, 740 * s), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(60 * s, 60 * s), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("StealCustom", &g_visible, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }

    if (!game::IsReady()) {
        ImGui::TextColored(kRed, "Game data not found. This game version may not be supported.");
    }

    DrawMatchSection();
    ImGui::Spacing();
    DrawOutfitList();
    ImGui::Spacing();
    DrawSlotSection();
    ImGui::Spacing();
    DrawMatchOutfitSection();

    if (!g_status.empty()) {
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(g_statusError ? kRed : kGreen, "%s", g_status.c_str());
        ImGui::PopTextWrapPos();
    }

    DrawPopups();
    ImGui::End();
}
}  // namespace ui
