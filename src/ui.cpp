#include "ui.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <set>
#include <string>

#include <imgui.h>

#include "config.h"
#include "game.h"
#include "log.h"
#include "outfit_store.h"

namespace ui {
namespace {

constexpr ULONGLONG kHintDurationMs = 10000;
constexpr ULONGLONG kMatchRefreshMs = 500;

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
int g_targetSlot = 0;
game::SlotData g_slotCache[game::kSlotsPerCharacter];
int g_slotCacheChara = -1;

// Popups
int g_savePlayer = -1;
char g_nameBuf[128] = {};
bool g_openSavePopup = false;
bool g_openRenamePopup = false;
bool g_openDeletePopup = false;
bool g_openApplyPopup = false;
std::string g_popupError;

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
    for (int s = 0; s < game::kSlotsPerCharacter; ++s) {
        if (!game::ReadSlot(chara, s, g_slotCache[s])) g_slotCache[s].clear();
    }
}

std::string SlotLabel(int slot) {
    char buf[96];
    const game::SlotData& data = g_slotCache[slot];
    if (data.empty()) {
        snprintf(buf, sizeof(buf), "Slot %d", slot + 1);
    } else {
        const game::SlotInfo info = game::DescribeSlot(data);
        if (info.used)
            snprintf(buf, sizeof(buf), "Slot %d  (custom outfit)", slot + 1);
        else
            snprintf(buf, sizeof(buf), "Slot %d  (empty)", slot + 1);
    }
    return buf;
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
    const int chara = outfit->charaId;
    const int slot = g_targetSlot;
    const std::string outfitName = outfit->name;

    game::SlotData data;
    std::string error;
    if (!outfits::Load(*outfit, data, error)) {
        SetStatus(error, true);
        return;
    }

    // Keep a copy of what is being replaced.
    game::SlotData previous;
    if (game::ReadSlot(chara, slot, previous) && game::DescribeSlot(previous).used) {
        const std::string backupName =
            UniqueName("Backup - " + std::string(game::CharacterName(chara)) + " slot " + std::to_string(slot + 1) +
                       " - " + Timestamp());
        if (!outfits::Save(backupName, chara, previous, error)) {
            SetStatus("Could not back up the slot, nothing was changed: " + error, true);
            return;
        }
    }

    bool editorUpdated = false;
    if (!game::WriteSlot(chara, slot, data, editorUpdated, error)) {
        SetStatus(error, true);
        return;
    }
    SelectByName(outfitName);
    RefreshSlots(chara);

    char msg[256];
    snprintf(msg, sizeof(msg),
             "%s slot %d now uses \"%s\". To keep it after restarting the game, open Customization, "
             "select %s slot %d and save it.",
             game::CharacterName(chara), slot + 1, outfitName.c_str(), game::CharacterName(chara), slot + 1);
    SetStatus(msg, false);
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
            ImGui::TextUnformatted(game::CharacterName(p.charaId));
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
    if (ImGui::BeginCombo("##filter", g_filterChara < 0 ? "All characters" : game::CharacterName(g_filterChara))) {
        if (ImGui::Selectable("All characters", g_filterChara < 0)) g_filterChara = -1;
        for (int c : charas) {
            if (ImGui::Selectable(game::CharacterName(c), g_filterChara == c)) g_filterChara = c;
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
            ImGui::TextUnformatted(game::CharacterName(o.charaId));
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

void DrawApplySection() {
    ImGui::SeparatorText("Apply to a customization slot");
    const Outfit* sel = SelectedOutfit();
    if (!sel) {
        ImGui::TextDisabled("Select a saved outfit first.");
        return;
    }
    const int chara = sel->charaId;
    if (g_slotCacheChara != chara) RefreshSlots(chara);

    ImGui::AlignTextToFramePadding();
    ImGui::Text("Character: %s", game::CharacterName(chara));
    HelpMarker("Outfits can only be applied to the character they were captured from, because every "
               "character uses different customization items.");

    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
    if (ImGui::BeginCombo("##slot", SlotLabel(g_targetSlot).c_str())) {
        for (int s = 0; s < game::kSlotsPerCharacter; ++s) {
            if (ImGui::Selectable(SlotLabel(s).c_str(), g_targetSlot == s)) g_targetSlot = s;
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    char label[64];
    snprintf(label, sizeof(label), "Overwrite slot %d", g_targetSlot + 1);
    if (ImGui::Button(label)) {
        RefreshSlots(chara);
        g_openApplyPopup = true;
    }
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
            const int chara = sel->charaId;
            const bool used = game::DescribeSlot(g_slotCache[g_targetSlot]).used;
            ImGui::Text("Replace %s slot %d with \"%s\"?", game::CharacterName(chara), g_targetSlot + 1,
                        sel->name.c_str());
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
            g_slotCacheChara = -1;
            RefreshMatch(true);
        }
    }
    g_keyWasDown = down;
}

bool IsVisible() { return g_visible; }

bool WantsRender() { return g_visible || GetTickCount64() - g_startTick < kHintDurationMs; }

void Draw() {
    DrawHint();
    if (!g_visible) return;

    const float s = g_scale;
    ImGui::SetNextWindowSize(ImVec2(560 * s, 640 * s), ImGuiCond_FirstUseEver);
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
    DrawApplySection();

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
