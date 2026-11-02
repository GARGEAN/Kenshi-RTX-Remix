#pragma once

// DX11_V849_KENSHI_LIGHT_PROFILES. Per-type tuning for the lights harvested from
// Kenshi's light volumes (DX11_V479), edited under Kenshi > Local Lights > Light
// Types and saved as rtx.dx11.kenshiLightProfiles.
//
// A type is the game-data LIGHT record a light was made from. The light shader
// carries that record verbatim, so kind (point/spot), colour and cone name it;
// radius is consulted only where one colour and cone exist at several radii (the
// fire family). `power` and direction never take part, so dimming and fixture
// rotation cannot change a light's type. See analysis/notes/kenshi-light-types.md.
//
// The implementation is rtx_kenshi_light_profiles.inl, compiled as part of
// rtx_light_manager.cpp.

#include "rtx/dx11/dx11_light_state.h"

#include <cstdint>
#include <string>
#include <vector>

namespace dxvk {
  namespace kenshi_light_profiles {
    struct Profile {
      float brightness = 1.0f;      // on top of Local Light Brightness and the game's own power
      float emitterRadius = 0.0f;   // game units; 0 follows rtx.lightConversionSphereLightFixedRadius
      float verticalOffset = 0.0f;  // game units along world up; negative is down
      bool verticalTube = false;    // a cylinder along world up instead of a sphere
      float tubeLength = 10.0f;     // game units, vertical tube only

      bool isDefault() const {
        return brightness == 1.0f && emitterRadius <= 0.0f && verticalOffset == 0.0f && !verticalTube;
      }
    };

    // Conversion thread, once per harvested light. Classifies the light, records it
    // for the panel and returns its type's profile. Returns false while Solo is
    // showing a different type, in which case the light must not be added.
    bool resolve(const Dx11LightDesc& light, uint32_t frame, Profile& profile);

    // Changes when a frame's lights first use a new shape or Solo setting. The light
    // manager then drops every Kenshi light that frame did not re-send, since those
    // were made under the old setting and would otherwise linger.
    uint32_t layoutGeneration();

    // UI thread.
    struct TypeInfo {
      std::string key, label;
      bool spot = false;
      bool seen = false;            // false: saved profile, not met this session
      uint32_t visible = 0;         // lights of this type in the latest frame
      float radiusMin = 0.0f, radiusMax = 0.0f, powerMin = 0.0f, powerMax = 0.0f;
      Profile profile;
    };

    std::vector<TypeInfo> types();
    void setProfile(const std::string& key, const Profile& profile);
    std::string solo();
    void setSolo(const std::string& key);
    void resetObserved();
  }
}
