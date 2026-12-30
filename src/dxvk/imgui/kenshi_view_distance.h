#pragma once
#include "rtx_render/rtx_imgui.h"
#include "rtx_render/rtx_kenshi_direct.h"
#include "rtx_render/rtx_kenshi_ranges.h"

// The view distance of the direct scene, the same in the main window and in the developer menu.
namespace dxvk::kenshi_menu {
  inline void showViewDistance() {
    using namespace kenshi_ranges;
    static RemixGui::ComboWithKey<int> combo {
      "View Distance##Kenshi",
      RemixGui::ComboWithKey<int>::ComboEntries { {
        { int(Ultra), "Ultra" },
        { int(High), "High" },
        { int(Medium), "Medium" },
        { int(Low), "Low" },
        { int(Custom), "Custom" },
      } }
    };
    combo.getKey(&KenshiOptions::kenshiViewDistanceObject());
    RemixGui::SetTooltipToLastWidgetOnHover(
      "How far plants, rocks, cliffs, buildings, grass and the ground are drawn. Low and Medium need\n"
      "less video memory. None of the presets shows less than the game's own settings would.\n"
      "Custom shows a slider for each of them.");
    if (kenshi_direct::unknownGame.load(std::memory_order_relaxed))
      ImGui::TextWrapped("This version of the game is not known, so its own view distance is used. Known are Steam 1.0.68 and 1.0.65 with RE_Kenshi.");
    if (KenshiOptions::kenshiViewDistance() != Custom) return;
    constexpr ImGuiSliderFlags flags = ImGuiSliderFlags_AlwaysClamp;
    ImGui::Indent();
    ImGui::TextDisabled("In game units, 10 are 1 metre. Ctrl+click to type.");
    RemixGui::SliderFloat("Ground", &KenshiOptions::kenshiDirectGroundRangeObject(), 0.0f, 300000.0f, "%.0f", flags);
    RemixGui::SetTooltipToLastWidgetOnHover(
      "The game shows the ground up to ten times its View Distance setting. 0 leaves it to the game.");
    RemixGui::SliderFloat("Terrain Features", &KenshiOptions::kenshiDirectFeatureRangeObject(), 0.0f, 300000.0f, "%.0f", flags);
    RemixGui::SetTooltipToLastWidgetOnHover("Cliffs, arches, big rocks and ruins placed by hand. Few objects even at long range.");
    RemixGui::SliderFloat("Buildings", &KenshiOptions::kenshiDirectBuildingRangeObject(), 0.0f, 60000.0f, "%.0f", flags);
    RemixGui::SetTooltipToLastWidgetOnHover(
      "Buildings and town walls. Signs, furniture and interiors appear at the game's own range.\n"
      "Past this range the game's simple stand-ins for far towns stay visible. 0 leaves buildings to the game.");
    RemixGui::SliderFloat("Rocks", &KenshiOptions::kenshiDirectRockRangeObject(), 0.0f, 300000.0f, "%.0f", flags);
    RemixGui::SetTooltipToLastWidgetOnHover("Rocks and debris scattered over the ground.");
    RemixGui::SliderFloat("Plants", &KenshiOptions::kenshiDirectVegetationRangeObject(), 0.0f, 60000.0f, "%.0f", flags);
    RemixGui::SetTooltipToLastWidgetOnHover("Trees, bushes and other plants.");
    RemixGui::SliderFloat("Grass", &KenshiOptions::kenshiDirectGrassRangeObject(), 0.0f, 15000.0f, "%.0f", flags);
    RemixGui::SetTooltipToLastWidgetOnHover(
      "3000 is as far as the game draws grass at its highest setting. Most of the cost comes from grass\n"
      "near the camera, so a shorter range saves little. 0 leaves grass to the game.");
    RemixGui::SliderFloat("Smallest Object", &KenshiOptions::kenshiDirectMinimumPixelsObject(), 0.5f, 50.0f, "%.1f pixels", flags | ImGuiSliderFlags_Logarithmic);
    RemixGui::SetTooltipToLastWidgetOnHover("Leave out objects that would cover fewer pixels on screen. Buildings are always kept.");
    ImGui::Unindent();
  }
}
