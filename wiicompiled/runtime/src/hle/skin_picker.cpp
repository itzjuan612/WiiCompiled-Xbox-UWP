// mkw100: see skin_picker.h.

#include "hle/skin_picker.h"

#include "hle/base_skins.h"

#include <aurora/imgui.h>
#include <imgui.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr int kPickerAnyVehicle = -1;

// The pictures shown so far. They stay for as long as the game runs: a head is 64 by 64 at most, and there are a few hundred.
struct PickerHead { ImTextureID picture{}; bool there = false; };
const PickerHead& PickerHeadOf(uint32_t character, uint32_t number) {
    static std::map<std::pair<uint32_t, uint32_t>, PickerHead> heads;  // the thread that draws the menu only
    const auto [found, isNew] = heads.try_emplace({character, number});
    if (isNew) {
        uint32_t width = 0, height = 0;
        std::vector<uint8_t> pixels;
        if (BaseSkins::HeadPixels(character, number, width, height, pixels)) found->second = {aurora_imgui_add_texture(width, height, pixels.data()), true};
    }
    return found->second;
}

const BaseSkins::Skin* PickerFind(int character, uint32_t number) {
    const std::vector<BaseSkins::Skin>& skins = BaseSkins::Skins();
    const auto found = std::find_if(skins.begin(), skins.end(), [&](const BaseSkins::Skin& s) { return int(s.character) == character && s.number == number; });
    return found == skins.end() ? nullptr : &*found;
}

} // namespace

uint64_t SkinPicker::Vehicles(int character, uint32_t skin) {
    const BaseSkins::Skin* const found = skin != 0 ? PickerFind(character, skin) : nullptr;
    return found != nullptr ? found->vehicles : ~uint64_t(0);
}

bool SkinPicker::Draw(int& character, int& vehicle, uint32_t& skin, float width, const char* (*nameOf)(int), bool (*fits)(int character, uint32_t one)) {
    const std::vector<BaseSkins::Skin>& skins = BaseSkins::Skins();
    if (skins.empty() && skin == 0) return false;  // no folder: nothing to choose
    const float em = ImGui::GetFontSize(), row = em * 2.2f, gap = ImGui::GetStyle().ItemInnerSpacing.x;
    float combo = width;
    if (skin != 0) {
        const float side = ImGui::GetFrameHeight();
        if (const PickerHead& head = PickerHeadOf(uint32_t(character), skin); head.there) {
            ImGui::Image(head.picture, ImVec2(side, side));
            ImGui::SameLine(0.0f, gap);
            combo = std::max(width - side - gap, em * 4.0f);
        }
    }
    ImGui::SetNextItemWidth(combo);
    const std::string now = skin == 0 ? std::string("Normal look") : "Skin " + BaseSkins::SkinName(uint32_t(character), skin);
    bool changed = false;
    if (!ImGui::BeginCombo("##look", now.c_str(), ImGuiComboFlags_HeightLargest)) return false;
    if (ImGui::Selectable("Normal look", skin == 0) && skin != 0) {
        skin = 0;
        changed = true;
    }
    std::vector<const BaseSkins::Skin*> shown;
    for (const BaseSkins::Skin& one : skins) if (fits(character, one.character)) shown.push_back(&one);
    ImGui::BeginChild("##skins", ImVec2(std::max(width, em * 16.0f), std::min(float(shown.size()) * (row + ImGui::GetStyle().ItemSpacing.y), em * 24.0f) + gap));
    ImGuiListClipper clipper;
    clipper.Begin(int(shown.size()), row + ImGui::GetStyle().ItemSpacing.y);
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const BaseSkins::Skin& one = *shown[size_t(i)];
            ImGui::PushID(i);
            const bool chosen = ImGui::Selectable("##skin", int(one.character) == character && one.number == skin, 0, ImVec2(0.0f, row));
            const ImVec2 from = ImGui::GetItemRectMin(), to = ImGui::GetItemRectMax();
            ImDrawList* const list = ImGui::GetWindowDrawList();
            if (const PickerHead& head = PickerHeadOf(one.character, one.number); head.there) {
                const float top = (from.y + to.y - row) * 0.5f;
                list->AddImage(head.picture, ImVec2(from.x, top), ImVec2(from.x + row, top + row));
            }
            const std::string text = std::string(nameOf(int(one.character))) + "  " + BaseSkins::SkinName(one.character, one.number);
            list->AddText(ImVec2(from.x + row + gap, (from.y + to.y - em) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), text.c_str());
            if (chosen) {
                character = int(one.character);
                skin = one.number;
                if (vehicle != kPickerAnyVehicle && !(one.vehicles >> vehicle & 1)) vehicle = kPickerAnyVehicle;
                changed = true;
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    if (changed) ImGui::CloseCurrentPopup();
    ImGui::EndCombo();
    return changed;
}
