#pragma once
#include <algorithm>
#include <array>

#include "rtx_kenshi_options.h"
#include "rtx_kenshi_world.h"

// How far the direct scene reaches: one of four presets, or the player's own ranges.
namespace dxvk::kenshi_ranges {
  enum Preset : int { Low, Medium, High, Ultra, Custom };

  struct Ranges {
    std::array<float, kenshi_world::FamilyCount> range; // plants, rocks, features, buildings, grass, ground
    float pixels; // smaller objects are left out
    bool least;   // but never what the game's own settings would show
    float shape;  // detailed ground, times what the game's terrain settings ask for; 0 = the player's setting
  };

  inline constexpr Ranges presets[] = {
    { { 10000.f, 12000.f,  60000.f, 12000.f,  3000.f, 100000.f }, 6.f, true, 1.f },
    { { 20000.f, 30000.f, 100000.f, 15000.f,  5000.f, 150000.f }, 4.f, true, 0.f },
    { { 35000.f, 60000.f, 150000.f, 20000.f, 10000.f, 200000.f }, 3.f, true, 0.f },
    { { 60000.f, 100000.f, 200000.f, 30000.f, 15000.f, 200000.f }, 3.f, true, 0.f },
  };

  inline Ranges inEffect() {
    const int preset = std::clamp(KenshiOptions::kenshiViewDistance(), int(Low), int(Custom));
    Ranges r = preset < Custom ? presets[preset] : Ranges { {
      KenshiOptions::kenshiDirectVegetationRange(), KenshiOptions::kenshiDirectRockRange(),
      KenshiOptions::kenshiDirectFeatureRange(), KenshiOptions::kenshiDirectBuildingRange(),
      KenshiOptions::kenshiDirectGrassRange(), KenshiOptions::kenshiDirectGroundRange() },
      KenshiOptions::kenshiDirectMinimumPixels(), false, 0.f };
    r.shape = std::clamp(r.shape > 0.f ? r.shape : KenshiOptions::kenshiGroundShapeDistance(), 1.f, 4.f);
    for (float& range : r.range) range = std::clamp(range, 0.f, 300000.f);
    r.range[kenshi_world::Grass] = std::min(r.range[kenshi_world::Grass], 15000.f);
    r.pixels = std::clamp(r.pixels, .5f, 50.f);
    if (KenshiOptions::kenshiMeasureBare())
      r.range[kenshi_world::Vegetation] = r.range[kenshi_world::Rocks] = r.range[kenshi_world::Grass] = 1.f;
    return r;
  }

  inline const char* name() {
    static const char* const names[] = { "Low", "Medium", "High", "Ultra", "Custom" };
    return names[std::clamp(KenshiOptions::kenshiViewDistance(), int(Low), int(Custom))];
  }
}
