#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <vector>

#include "../dxvk/rtx_render/rtx_kenshi_direct.h"
#include "../dxvk/rtx_render/rtx_kenshi_hills.h"

namespace dxvk::kenshi_culling {
  // Origin of the coordinates being culled. Set once the game is recognised.
  inline std::atomic<bool (*)(float*)> readOrigin { nullptr };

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
    std::uint64_t nearLanes = 0, farLanes = 0, shadowLanes = 0, hiddenLanes = 0, hillLanes = 0, firstPoses = 0;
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
  // While the direct scene draws the buildings, the game sends them, furniture, crates and birds
  // this far around the camera when they are out of view. Enough to notice what it takes away nearby.
  constexpr float kBuildingRadiusDirect = 1500.0f;
  // Of the small categories, a thing outdoors is shadow-checked from this size on (half its longest
  // side): windmill heads and blades, town gates, lamp posts. The direct scene leaves these to the game.
  constexpr float kShadowCasterHalf = 18.0f;
  constexpr std::uint32_t kShadowMapPass = 0x80000000u; // OGRE's LAYER_SHADOW_CASTER in the pass flags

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

  // Where the game's cameras stood in the latest culling passes, newest first. The camera a draw
  // gives us carries the rounding of that draw's own place; this is the exact one.
  struct GameCameras {
    static constexpr std::size_t kept = 8;
    std::mutex mutex;
    float places[kept][3] = {};
    std::size_t count = 0;
    void add(const float* place) {
      static thread_local float last[3] = {};
      if (std::memcmp(last, place, sizeof(last)) == 0) return;
      if (!std::isfinite(place[0]) || !std::isfinite(place[1]) || !std::isfinite(place[2])) return;
      std::memcpy(last, place, sizeof(last));
      std::lock_guard<std::mutex> lock(mutex);
      std::size_t at = 0;
      while (at < count && std::memcmp(places[at], place, sizeof(last)) != 0) ++at;
      if (at == count) { if (count < kept) ++count; else --at; }
      for (; at > 0; --at) std::memcpy(places[at], places[at - 1], sizeof(last));
      std::memcpy(places[0], place, sizeof(last));
    }
    bool find(const double* place, double limit, float* exact) {
      std::lock_guard<std::mutex> lock(mutex);
      for (std::size_t i = 0; i < count; ++i) {
        const double x = places[i][0] - place[0], y = places[i][1] - place[1], z = places[i][2] - place[2];
        if (x * x + y * y + z * z > limit * limit) continue;
        std::memcpy(exact, places[i], sizeof(places[i]));
        return true;
      }
      return false;
    }
  };
  inline GameCameras gameCameras;

  // Characters behind hills. The ground around the camera, null while it is not wanted or not read yet.
  inline std::shared_ptr<const kenshi_world::Hills> hills;
  inline std::atomic<bool> runtimeHills { false };
  constexpr float kHillsNearest = 1000.0f;  // nothing closer is left out
  constexpr float kHillsHeadroom = 20.0f;   // units added on top of an object
  constexpr std::uint64_t kHillsKeep = 500; // ms an object stays after it was last in view

  // A person is several Entities on one skeleton. The body calculates the bones; clothes and hair take them
  // over without checking that they exist, and only what is on the visible list is posed. A part listed
  // before its body was ever posed gets unfilled memory, and keeps it while the game is paused.
  struct Person {
    bool shares = false;           // one of several parts
    bool unposed = false;          // the body, and its bones were never calculated
    const float* place = nullptr;  // world matrix of the node all parts hang on, rows first
  };
  // The hook checks the layout once, see Extension::persons.
  inline Person personOf(const std::uint8_t* entity) {
    const auto pointer = [](const std::uint8_t* at) { return *reinterpret_cast<const std::uint8_t* const*>(at); };
    Person person;
    const std::uint8_t* frame = pointer(entity + 0x288); // of the last calculation, -1 before the first
    if (!entity[0x308] || !pointer(entity + 0x300) || !pointer(entity + 0x290) || !frame) return person;
    person.shares = true;
    person.unposed = !entity[0x2d8] && *reinterpret_cast<const std::int32_t*>(frame) == -1;
    if (const std::uint8_t* node = pointer(entity + 0x28))
      if (const std::uint8_t* matrices = pointer(node + 0x80))
        person.place = reinterpret_cast<const float*>(matrices) + std::size_t(node[0x38]) * 16;
    return person;
  }

  // One per thread. Answers per place and size, so the parts of a character share one test,
  // and a still camera needs none at all.
  struct HillsTest {
    struct Answer { std::int32_t x, y, z, half; std::uint32_t view; bool hidden; std::uint64_t keep; };
    std::shared_ptr<const kenshi_world::Hills> hills;
    float eye[3] = {}, origin[3] = {};
    std::uint32_t view = 0;
    bool above = false;
    std::uint64_t now = 0;
    std::vector<Answer> answers;

    void begin(const std::shared_ptr<const kenshi_world::Hills>& ground, const float* camera, const float* gameOrigin, std::uint64_t time) {
      float at[3];
      for (int k = 0; k < 3; ++k) { origin[k] = gameOrigin[k]; at[k] = camera[k] + gameOrigin[k]; }
      now = time;
      if (answers.empty()) answers.resize(1024, Answer {});
      if (view && hills == ground && std::memcmp(at, eye, sizeof(at)) == 0) return;
      hills = ground;
      std::memcpy(eye, at, sizeof(at));
      above = eye[1] > hills->ground(eye[0], eye[2]);
      if (++view == 0) view = 1;
    }
    // With the person's place all parts get the same answer. The game gives each a box of the body's
    // size around its own centre, so the hair reached higher than the body and was shown without it.
    bool hides(const PackedAabb& box, std::size_t lane, const float* place = nullptr) {
      const float x = (place ? place[3] : box.center[0][lane]) + origin[0], z = (place ? place[11] : box.center[2][lane]) + origin[2];
      const float top = (place ? place[7] + 3.0f * box.half[1][lane] : box.center[1][lane] + box.half[1][lane]) + origin[1];
      const float wide = std::max(box.half[0][lane], box.half[2][lane]);
      const float dx = x - eye[0], dz = z - eye[2], away = std::sqrt(dx * dx + dz * dz);
      // Written so that anything that is no number ends here too. The sum, as max() can drop one.
      const float both = box.half[0][lane] + box.half[2][lane];
      if (!above || !(away - wide > kHillsNearest) || !(away < 100000.0f) || !(both >= 0.0f && both < 1000.0f) || !(std::abs(top) < 100000.0f)) return false;
      constexpr float grid = 16.0f;
      const Answer key { std::int32_t(std::floor(x / grid)), std::int32_t(std::ceil(top / grid)), std::int32_t(std::floor(z / grid)), std::int32_t(std::ceil(wide / grid)), view };
      Answer& a = answers[(std::uint32_t(key.x) * 73856093u ^ std::uint32_t(key.y) * 19349663u ^ std::uint32_t(key.z) * 83492791u ^ std::uint32_t(key.half) * 2654435761u) >> 7 & 1023u];
      const bool same = a.x == key.x && a.y == key.y && a.z == key.z && a.half == key.half;
      if (!same || a.view != view) {
        const std::uint64_t keep = same ? a.keep : 0;
        a = key;
        a.hidden = test((float(key.x) + 0.5f) * grid, float(key.y) * grid, (float(key.z) + 0.5f) * grid, (float(key.half) + 0.5f) * grid);
        a.keep = a.hidden ? keep : now + kHillsKeep;
      }
      return a.hidden && now >= a.keep;
    }
  private:
    bool test(float x, float top, float z, float half) const {
      if (top < hills->ground(x, z)) return false; // below the ground: not a case for this
      const float dx = x - eye[0], dz = z - eye[2], across = half / std::sqrt(dx * dx + dz * dz);
      for (const float s : { 0.0f, -across, across }) {
        const float point[3] = { x - dz * s, top + kHillsHeadroom, z + dx * s };
        if (!hills->between(eye, point)) return false;
      }
      return true;
    }
  };

  struct Extension {
    const void* windFeatureVtable = nullptr;
    float universalRadius = 0.0f, characterRadius = 0.0f, grassRadius = 0.0f;
    float shadowDistance = 0.0f;
    float vegetationRadius = -1.0f;  // < 0: forest pages follow the feature radius (pre-V841)
    float shadowHeightFactor = 0.0f;
    float light[3] = {};
    bool shadow = false;
    // What the direct scene draws itself need not be drawn by the game.
    const kenshi_direct::Hidden* hidden = nullptr;
    std::vector<std::uint32_t>* flags = nullptr;
    HillsTest* hills = nullptr;
    float origin[3] = {};
    bool hideScatter = false;
    bool persons = false;  // the layout read by personOf is confirmed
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

  // Hand-placed landmarks are Entities that carry the name of their mesh file.
  inline bool isDrawnLandmark(const std::uint8_t* entity, const kenshi_world::Coverage& coverage) {
    const auto* mesh = *reinterpret_cast<const std::uint8_t* const*>(entity + 0x178);
    if (!mesh) return false;
    const std::uint8_t* text = mesh + 0x60;
    const auto size = *reinterpret_cast<const std::uint64_t*>(text + 16);
    const auto capacity = *reinterpret_cast<const std::uint64_t*>(text + 24);
    if (!size || size > 255 || capacity < size) return false;
    const char* name = capacity < 16 ? reinterpret_cast<const char*>(text) : *reinterpret_cast<const char* const*>(text);
    return name && coverage.landmark(name, std::size_t(size));
  }
  // A page joins the scattered objects of one square, for all their materials.
  inline bool isDrawnScatter(const PackedAabb& box, std::size_t lane, const Extension& e) {
    const float x = box.center[0][lane] + e.origin[0], z = box.center[2][lane] + e.origin[2];
    const float hx = box.half[0][lane], hz = box.half[2][lane];
    return e.hidden->coverage->scattered(x - hx, z - hz, x + hx, z + hz);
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
    bool changed = false, boxes = false, flags = false;
    for (std::size_t i = 0; i < count; ++i) {
      const void* owner = source.owners[i];
      if (!owner || source.visibilityFlags[i] == 0)
        continue;
      float selectedRadius = radius;
      bool shadowEligible = true;
      std::uint32_t moonBit = 0;
      bool firstPose = false;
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
          const bool character = entity && !isStatic && queue == 50
            && (category == 0x2u || category == 0x4u || category == 0x1fffffffu);
          const Person person = character && extension && extension->persons ? personOf(object) : Person();
          firstPose = person.unposed && std::isfinite(camera[0]) && std::isfinite(camera[1]) && std::isfinite(camera[2]);
          const bool behindHills = character && !firstPose && extension && extension->hills && extension->flags
            && extension->hills->hides(source.worldAabbs[i / 4], i % 4, person.place);
          if (behindHills || (extension && extension->hidden && extension->flags
              && (forestPage ? extension->hideScatter && isDrawnScatter(source.worldAabbs[i / 4], i % 4, *extension)
                : feature ? isDrawnLandmark(object, *extension->hidden->coverage)
                : extension->hidden->grass && entity && isStatic && queue == 24 && category == 0x1fffffffu && isGrassPage(object)))) {
            if (!changed) copy = source;
            if (!flags) {
              extension->flags->assign(source.visibilityFlags, source.visibilityFlags + (count + 3) / 4 * 4);
              copy.visibilityFlags = extension->flags->data();
            }
            changed = flags = true;
            copy.visibilityFlags[i] = 0;
            ++(behindHills ? counts.hillLanes : counts.hiddenLanes);
            continue;
          }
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
          } else if (character) {
            selectedRadius = extension->characterRadius;
            shadowEligible = false;  // V845: characters are too small to matter at range
          } else {
            selectedRadius = extension->universalRadius;
            // V845: furniture, doors, interiors, lamps, turrets (0x1), items (0x8000)
            // and stray character-category parts carry nothing big enough for the
            // shadow check; broad-mask LOD/distant meshes and rocks keep it.
            shadowEligible = category != 0x1u && category != 0x2u && category != 0x4u && category != 0x8000u;
            // Interiors are static parts of queue 50, their shadow stays in the house.
            if (category == 0x1u && !(isStatic && queue == 50)) {
              const PackedAabb& box = source.worldAabbs[i / 4];
              shadowEligible = std::max({ box.half[0][i % 4], box.half[1][i % 4], box.half[2][i % 4] }) >= kShadowCasterHalf;
          }
        }
      }
      }
      const bool always = moonBit || firstPose;
      if (!always && selectedRadius <= 0.0f)
        continue;
      const std::size_t pack = i / 4, lane = i % 4;
      bool sweep = false;
      if (!always && !withinRadius(source.worldAabbs[pack], lane, camera, selectedRadius)) {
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
      else if (!always) ++counts.nearLanes;
      if (!boxes) {
        const std::size_t packs = (count + 3) / 4;
        if (scratch.size() < packs)
          scratch.resize(packs);
        std::memcpy(scratch.data(), source.worldAabbs, packs * sizeof(PackedAabb));
        if (!changed) copy = source;
        copy.worldAabbs = scratch.data();
        changed = boxes = true;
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
      for (std::size_t axis = 0; axis < 3; ++axis) {
        scratch[pack].half[axis][lane] = std::numeric_limits<float>::infinity();
        if (firstPose) scratch[pack].center[axis][lane] = camera[axis]; // passes the distance test as well
      }
      counts.firstPoses += firstPose;
      counts.moonMask |= moonBit;
    }
    return changed;
  }
}
