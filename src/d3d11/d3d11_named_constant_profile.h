#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace dxvk {
  // Immutable b0 layout only. No mapped pointers, values or read results.
  class D3D11NamedConstantProfile {
  public:
    struct Location {
      uint32_t offset = 0, size = 0;
      bool used = false;
    };
    // V857: the cbuffer 0 names SubmitDraw's game-state detectors read. Bit n of detectorMask() is set when the block
    // declares kDetectorNames[n], so a shader with none of a detector's names cannot feed that detector.
    enum DetectorName : uint32_t {
      SunColour, EnvColour, WorldSize, AmbientParams, DensityOffset, SunDirectionReal, LightDir,
      VolumeColour, VolumeDensity, VolumeFarClip, FogColour, FogDensity,
      LightDiffuse, LightFalloff, LightPosition, LightPower, LightView, DetectorNameCount
    };
    static constexpr const char* kDetectorNames[DetectorNameCount] = {
      "sunColour", "envColour", "worldSize", "ambientParams", "uDensityOffset", "sunDirectionReal", "uLightDir",
      "colour", "density", "farClip", "fogColour", "fogDensity",
      "diffuseColour", "falloff", "position", "power", "viewMatrix"
    };
    template<typename Variables>
    void initialize(const Variables& variables) {
      m_locations.clear();
      for (const auto& variable : variables)
        // Preserve the first declaration, including an unused one.
        m_locations.emplace(variable.name,
          Location { variable.offset, variable.size, variable.used });
      m_detectorMask = 0;
      for (uint32_t i = 0; i < DetectorNameCount; ++i)
        if (m_locations.count(std::string_view(kDetectorNames[i])))
          m_detectorMask |= 1u << i;
    }
    uint32_t detectorMask() const { return m_detectorMask; }
    const Location* find(const char* name) const {
      const auto found = m_locations.find(std::string_view(name));
      return found != m_locations.end() ? &found->second : nullptr;
    }
  private:
    // Views refer to the immutable reflection, retained by the owning cache entry.
    std::unordered_map<std::string_view, Location> m_locations;
    uint32_t m_detectorMask = 0;
  };
}
