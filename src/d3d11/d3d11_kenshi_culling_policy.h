#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace dxvk::kenshi_culling {
  // Candidate radius verified by the live class-wide test, in game units.
  constexpr float kOffscreenRadius = 1000.0f;
  constexpr std::size_t kMaxSlots = 16384;

  // Published by the D3D11 frame boundary; OGRE workers never read mutable UI
  // option storage. Zero bypasses the policy without modifying installed code.
  inline std::atomic<float> runtimeRadius { kOffscreenRadius };
  inline std::atomic<float> runtimeFeatureRadius { kOffscreenRadius };
  static_assert(std::atomic<float>::is_always_lock_free);
  inline float enabledRadius(bool enabled, float radius) {
    const float validRadius = std::isfinite(radius)
      ? std::clamp(radius, 100.0f, 10000.0f) : kOffscreenRadius;
    return enabled ? validRadius : 0.0f;
  }
  inline bool setRuntimeSettings(bool enabled, float radius, bool featuresEnabled, float featureRadius) {
    const float value = enabledRadius(enabled, radius);
    const float featureValue = enabledRadius(featuresEnabled, featureRadius);
    const bool changed = runtimeRadius.exchange(value, std::memory_order_relaxed) != value;
    const bool featuresChanged = runtimeFeatureRadius.exchange(featureValue, std::memory_order_relaxed) != featureValue;
    return changed || featuresChanged;
  }

  struct alignas(16) PackedAabb {
    float center[3][4];
    float half[3][4];
  };
  struct ObjectData {
    std::size_t index;
    void* parents;
    void** owners;
    void* localAabbs;
    PackedAabb* worldAabbs;
    void* localRadii;
    float* worldRadii;
    float* upperDistances;
    std::uint32_t* visibilityFlags;
    void* remainingPools[2];
  };
  static_assert(sizeof(PackedAabb) == 96);
  static_assert(sizeof(ObjectData) == 0x58);
  static_assert(offsetof(ObjectData, owners) == 0x10);
  static_assert(offsetof(ObjectData, worldAabbs) == 0x20);
  static_assert(offsetof(ObjectData, visibilityFlags) == 0x40);

  struct Counts {
    std::uint64_t nearLanes = 0, farLanes = 0, shadowLanes = 0;
    std::uint32_t moonMask = 0;
  };

  // V840: universal range, character/grass ranges and the sun-shadow check.
  // Published at the D3D11 frame boundary like the V681 radii; zero disables.
  inline std::atomic<float> runtimeUniversalRadius { 0.0f };
  inline std::atomic<float> runtimeCharacterRadius { 0.0f };
  inline std::atomic<float> runtimeGrassRadius { 0.0f };
  inline std::atomic<float> runtimeShadowDistance { 0.0f };
  // V841: forest pages (rigid and wind) on their own range, independent of Universal.
  inline std::atomic<float> runtimeVegetationRadius { 0.0f };
  // V845: an object is shadow-checked only up to this many times its own box height
  // (capped by the shadow distance); 0 turns the limit off.
  inline std::atomic<float> runtimeShadowHeightFactor { 0.0f };
  // Unit direction the sunlight travels (toward the ground). Valid only while
  // the sun stands at least ~2 degrees above the horizon; otherwise no sweep.
  inline std::atomic<float> runtimeLight[3] = { 0.0f, 0.0f, 0.0f };
  inline std::atomic<bool> runtimeLightValid { false };
  // A shadow is followed this far below the bottom of an object's box, in game
  // units, so a caster on a slope still reaches lower ground.
  constexpr float kShadowGroundMargin = 200.0f;
  constexpr float kMinSunHeight = 0.035f;  // sin(2 degrees)

  inline float clampedRadius(float radius, float limit) {
    return std::isfinite(radius) ? std::clamp(radius, 0.0f, limit) : 0.0f;
  }
  inline bool setExtendedSettings(bool universal, float universalRadius, float characterRadius,
      float grassRadius, bool shadow, float shadowDistance, float vegetationRadius,
      float shadowHeightFactor) {
    const float values[6] = {
      universal ? clampedRadius(universalRadius, 10000.0f) : 0.0f,
      universal ? clampedRadius(characterRadius, 10000.0f) : 0.0f,
      universal ? clampedRadius(grassRadius, 10000.0f) : 0.0f,
      shadow ? clampedRadius(shadowDistance, 30000.0f) : 0.0f,
      clampedRadius(vegetationRadius, 10000.0f),
      clampedRadius(shadowHeightFactor, 1000.0f) };
    std::atomic<float>* targets[6] = {
      &runtimeUniversalRadius, &runtimeCharacterRadius, &runtimeGrassRadius, &runtimeShadowDistance,
      &runtimeVegetationRadius, &runtimeShadowHeightFactor };
    bool changed = false;
    for (unsigned i = 0; i < 6; ++i)
      changed |= targets[i]->exchange(values[i], std::memory_order_relaxed) != values[i];
    return changed;
  }
  // towardSun: unit, world space, Y-up (the bridge's SkyX sunDirectionReal).
  inline void setShadowLight(bool valid, const float* towardSun) {
    const bool usable = valid && towardSun && std::isfinite(towardSun[0]) && std::isfinite(towardSun[1])
      && std::isfinite(towardSun[2]) && towardSun[1] >= kMinSunHeight;
    if (usable)
      for (unsigned axis = 0; axis < 3; ++axis)
        runtimeLight[axis].store(-towardSun[axis], std::memory_order_relaxed);
    runtimeLightValid.store(usable, std::memory_order_relaxed);
  }

  struct Extension {
    const void* windFeatureVtable = nullptr;
    float universalRadius = 0.0f, characterRadius = 0.0f, grassRadius = 0.0f;
    float shadowDistance = 0.0f;
    float vegetationRadius = -1.0f;  // < 0: forest pages follow the feature radius (pre-V841)
    float shadowHeightFactor = 0.0f;
    float light[3] = {};
    bool shadow = false;
  };
  inline Extension loadExtension(const void* windFeatureVtable) {
    Extension e;
    e.windFeatureVtable = windFeatureVtable;
    e.universalRadius = runtimeUniversalRadius.load(std::memory_order_relaxed);
    e.characterRadius = runtimeCharacterRadius.load(std::memory_order_relaxed);
    e.grassRadius = runtimeGrassRadius.load(std::memory_order_relaxed);
    e.shadowDistance = runtimeShadowDistance.load(std::memory_order_relaxed);
    e.vegetationRadius = runtimeVegetationRadius.load(std::memory_order_relaxed);
    e.shadowHeightFactor = runtimeShadowHeightFactor.load(std::memory_order_relaxed);
    e.shadow = e.shadowDistance > 0.0f && runtimeLightValid.load(std::memory_order_relaxed);
    for (unsigned axis = 0; axis < 3; ++axis)
      e.light[axis] = runtimeLight[axis].load(std::memory_order_relaxed);
    if (e.shadow && !(-e.light[1] >= kMinSunHeight))
      e.shadow = false;
    return e;
  }

  // GrassLoader pages are Entities named GrassLDR<n>; the name is short enough to
  // sit in the std::string's inline buffer (Mesh + 0x60, size + 0x70, capacity + 0x78).
  inline bool isGrassPage(const std::uint8_t* entity) {
    const auto* mesh = *reinterpret_cast<const std::uint8_t* const*>(entity + 0x178);
    if (!mesh) return false;
    const std::uint8_t* text = mesh + 0x60;
    const auto size = *reinterpret_cast<const std::uint64_t*>(text + 16);
    const auto capacity = *reinterpret_cast<const std::uint64_t*>(text + 24);
    return capacity < 16 && size >= 8 && size <= 15 && std::memcmp(text, "GrassLDR", 8) == 0;
  }

  // Nearest-point distance check against a radius; also refuses non-finite boxes.
  inline bool withinRadius(const PackedAabb& box, std::size_t lane, const float* camera, float radius) {
    double distanceSquared = 0.0;
    for (std::size_t axis = 0; axis < 3; ++axis) {
      const float center = box.center[axis][lane], half = box.half[axis][lane];
      if (!std::isfinite(center) || !std::isfinite(half) || half < 0.0f || !std::isfinite(camera[axis]))
        return false;
      const double gap = std::max(std::abs(double(center) - camera[axis]) - half, 0.0);
      distanceSquared += gap * gap;
    }
    return distanceSquared <= double(radius) * radius;
  }

  // No game-owned array is modified. Scratch grows only to a thread's high-water
  // mark. Nonselected outer lanes and distant lanes retain their original boxes.
  inline bool prepare(std::size_t count, const ObjectData& source, const float* camera,
      bool innerHwInstances, const void* hwCullMethod, ObjectData& copy,
      std::vector<PackedAabb>& scratch, Counts& counts, float radius = kOffscreenRadius,
      const void* staticFeatureEntityVtable = nullptr, float featureRadius = kOffscreenRadius,
      const void* rigidFeatureVtable = nullptr,
      const void* moon0 = nullptr, const void* moon1 = nullptr,
      const Extension* extension = nullptr) {
    if (count == 0 || count > kMaxSlots || !source.owners || !source.worldAabbs || !source.visibilityFlags)
      return false;
    bool changed = false;
    for (std::size_t i = 0; i < count; ++i) {
      const void* owner = source.owners[i];
      if (!owner || source.visibilityFlags[i] == 0)
        continue;
      float selectedRadius = radius;
      bool shadowEligible = true;
      std::uint32_t moonBit = 0;
      if (!innerHwInstances) {
        const auto* vtable = *reinterpret_cast<const void* const* const*>(owner);
        // Only the two verified native moon Entities, in their own queue. Their transforms follow the
        // camera; keep submitting current draws instead of freezing a last-seen Remix instance. No radius.
        if (staticFeatureEntityVtable && vtable == staticFeatureEntityVtable
            && static_cast<const std::uint8_t*>(owner)[0x30] == 6) {
          moonBit = (owner == moon0 ? 1u : 0u) | (owner == moon1 ? 2u : 0u);
        }
        if (!moonBit && vtable[0x48 / sizeof(void*)] != hwCullMethod) {
          // Exact verified classes: static Entity scenery and rigid Forests
          // batches. Wind batches and broad-mask grass Entities stay native.
          const auto category = source.visibilityFlags[i] & 0x1fffffffu;
          const bool entity = staticFeatureEntityVtable && vtable == staticFeatureEntityVtable;
          const bool rigid = rigidFeatureVtable && vtable == rigidFeatureVtable;
          const bool wind = extension && extension->windFeatureVtable && vtable == extension->windFeatureVtable;
          if (!entity && !rigid && !wind)
            continue;
          const auto* object = static_cast<const std::uint8_t*>(owner);
          const std::uint8_t queue = object[0x30];
          const auto* manager = *reinterpret_cast<const std::uint8_t* const*>(object + 0x128);
          if (!manager)
            continue;
          const bool isStatic = *reinterpret_cast<const std::uint32_t*>(manager + 0xa0) == 1;
          const bool forestPage = queue == 24 && isStatic && (rigid || wind);
          const bool feature = queue == 24 && isStatic && entity && (category == 0x80u || category == 0x20u);
          if (forestPage) {
            // V841: forests have their own Vegetation radius; without an extension
            // (pre-V841 callers) they keep following the feature radius.
            selectedRadius = extension && extension->vegetationRadius >= 0.0f
              ? extension->vegetationRadius : featureRadius;
          } else if (feature) {
            selectedRadius = featureRadius;
          } else if (!entity || !extension || (queue != 20 && queue != 24 && queue != 50)) {
            continue;
          } else if (isStatic && queue == 24 && category == 0x1fffffffu && isGrassPage(object)) {
            selectedRadius = extension->grassRadius;
            shadowEligible = false;  // a grass shadow never leaves its own page
          } else if (!isStatic && queue == 50
              && (category == 0x2u || category == 0x4u || category == 0x1fffffffu)) {
            selectedRadius = extension->characterRadius;
            shadowEligible = false;  // V845: characters are too small to matter at range
          } else {
            selectedRadius = extension->universalRadius;
            // V845: furniture, doors, interiors, lamps, turrets (0x1), items (0x8000)
            // and stray character-category parts carry nothing big enough for the
            // shadow check; broad-mask LOD/distant meshes and rocks keep it.
            shadowEligible = category != 0x1u && category != 0x2u && category != 0x4u && category != 0x8000u;
          }
        }
      }
      if (!moonBit && selectedRadius <= 0.0f)
        continue;
      const std::size_t pack = i / 4, lane = i % 4;
      bool sweep = false;
      if (!moonBit && !withinRadius(source.worldAabbs[pack], lane, camera, selectedRadius)) {
        if (shadowEligible && extension && extension->shadow) {
          // V845: shadow-check an object only up to shadowHeightFactor x its own box
          // height: one multiply and compare on a box this loop already reads.
          float limit = extension->shadowDistance;
          if (extension->shadowHeightFactor > 0.0f) {
            const float height = 2.0f * source.worldAabbs[pack].half[1][lane];
            limit = std::isfinite(height) ? std::min(limit, extension->shadowHeightFactor * height) : 0.0f;
          }
          sweep = limit > selectedRadius && withinRadius(source.worldAabbs[pack], lane, camera, limit);
        }
        if (!sweep) {
        ++counts.farLanes;
        continue;
      }
      }
      if (sweep) ++counts.shadowLanes;
      else if (!moonBit) ++counts.nearLanes;
      if (!changed) {
        const std::size_t packs = (count + 3) / 4;
        if (scratch.size() < packs)
          scratch.resize(packs);
        std::memcpy(scratch.data(), source.worldAabbs, packs * sizeof(PackedAabb));
        copy = source;
        copy.worldAabbs = scratch.data();
        changed = true;
      }
      if (sweep) {
        // Sweep the box along the sunlight far enough to descend its own height
        // plus a ground margin (finite: withinRadius validated the box).
        PackedAabb& box = scratch[pack];
        const float drop = -extension->light[1];
        const float length = std::min(extension->shadowDistance,
          (2.0f * box.half[1][lane] + kShadowGroundMargin) / drop);
        for (std::size_t axis = 0; axis < 3; ++axis) {
          const float offset = extension->light[axis] * length * 0.5f;
          box.center[axis][lane] += offset;
          box.half[axis][lane] += std::abs(offset);
        }
        continue;
      }
      for (std::size_t axis = 0; axis < 3; ++axis)
        scratch[pack].half[axis][lane] = std::numeric_limits<float>::infinity();
      counts.moonMask |= moonBit;
    }
    return changed;
  }
}
