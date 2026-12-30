#include "../../util/util_kenshi_telemetry.h"
/*
* Copyright (c) 2021-2026, NVIDIA CORPORATION. All rights reserved.
*
* Permission is hereby granted, free of charge, to any person obtaining a
* copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation
* the rights to use, copy, modify, merge, publish, distribute, sublicense,
* and/or sell copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice shall be included in
* all copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
* THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
* LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
* FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
* DEALINGS IN THE SOFTWARE.
*/
#include <vector>
#include <limits>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <cmath>
#include <cassert>

#include "rtx_light_manager.h"
#include "rtx_context.h"
#include "rtx_options.h"
#include "rtx_utils.h"

#include "../d3d11/d3d11_state.h"
#include "rtx/pass/common_binding_indices.h"
#include "rtx/pass/raytrace_args.h"
#include "rtx/utility/shared_constants.h"
#include "math.h"
#include "rtx_lights.h"
#include "rtx_intersection_test.h"
#include "rtx_kenshi_options.h"
#include "rtx_kenshi_light_profiles.h"

/*  Light Manager (blurb)
* 
* There are 3 main types of lights we are heuristically detecting:
* 
*   A) Long-lived, static lights
*     - Typically used for scene/level lighting
*     - Many used to light up a level
*     - Many are "fill" lighting, to show/guide the player
* 
*   B) Short-lived, static lights
*     - Typically, FX lights
*     - e.g. gun muzzle flash
* 
*   C) Dynamic lights
*     - Lights that are moving with some object
*     - e.g. car lights, flash light
* 
*   For all lights, hardware limitations in the fixed-function era meant only a  handful of 
*   these lights can be enabled at any given time (max was 8 lights total back in the day).
*   
*   Many games will try to optimize and prioritize for these 8 available lights (and in many
*   cases use less for performance reasons).  That means, lights can be observed turning on
*   and off as the player moves through a level, to balance the more important (which in raster
*   means, closest) lights.
* 
*   How do we classify each light?
* 
*     A) Long-lived lights are those which haven't moved for 'getNumFramesToPutLightsToSleep' frames.
* 
*     B) A short-lived light is one which has not been seen for 'numFramesToKeepLights' frames, and before it can be put to sleep.
* 
*     C) Any light which moves, is defined as a dynamic light.
*/

namespace dxvk {

  // Note: This must be done as currently every other light index is valid, so this invalid index is the only one that can be used
  // to represent something such as a new light index.
  static_assert(LIGHT_INDEX_INVALID == kNewLightIdx, "New light index must match invalid light sentinel value");

  // V842 Kenshi light anti-culling (V841 retracted: its "farthest light = distance
  // cut" rule kept a lightning flash that ended after a pause).
  //
  // V765 assumed Kenshi sends a light exactly while its whole volume (falloff.w)
  // meets the view, so a missing light whose volume still met the view was "switched
  // off" and dropped. Run 4904 says otherwise for lamps: they vanished as soon as the
  // lamp left the screen. Do not assume the boundary - MEASURE it. Every light the
  // game sends this frame gives `outside / radius` for its centre against the view
  // (<= 0 inside); the largest value seen is how far outside Kenshi still sends a
  // light. A light lost at or beyond that boundary was culled; one lost well inside it
  // was switched off.
  //
  // A culled light is kept while its path-traced reach (radius x kReachScale) still
  // meets the view, if it is a lamp-sized light whose position, radius and cone have
  // not changed for kStableFrames (brightness may flicker). Lightning-sized lights and
  // changing lights keep the V765/stock lifetime. TU state: never a class member.
  namespace kenshi_light_ac {
    constexpr uint32_t kStableFrames = 120;
    constexpr float kReachScale = 4.0f;
    constexpr float kMaxRadius = 5000.0f;      // lamps are far smaller; lightning spans the scene
    constexpr float kBoundaryMargin = 0.1f;    // in radii
    constexpr uint32_t kMinBoundarySamples = 200;
    constexpr size_t kMaxRetained = 256;
    constexpr uint32_t kMaxDecisionLogs = 400;
    // V843: positions and cones are reconstructed per frame and jitter slightly, so
    // V842's exact-hash signature almost never counted a lamp as steady (run 13604:
    // steady=0 on nearly every loss). Compare against an anchor with tolerances.
    constexpr float kMoveTolerance = 1.0f;          // game units
    constexpr float kDirectionTolerance = 0.9995f;  // cos ~1.8 degrees
    constexpr float kConeTolerance = 0.01f;
    constexpr float kRadiusTolerance = 0.01f;       // relative
    struct State {
      uint32_t stableFrames = 0, lastSeen = 0;
      uint32_t lossOf = ~0u;   // frameLastTouched of the loss episode classified
      bool culled = false;
      bool valid = false, shaped = false;
      Vector3 anchor, direction;
      float cosCone = 0.0f, radius = 0.0f;
    };
    std::unordered_map<XXH64_hash_t, State> states;
    std::unordered_set<XXH64_hash_t> retained;
    float boundary = -1.0e30f;                 // learned; persists across scene clears
    uint32_t boundarySamples = 0;
    uint32_t retainedMax = 0, retainedCulled = 0, lostCulled = 0, lostSwitchedOff = 0, decisionLogs = 0;

    void reset() {
      states.clear();
      retained.clear();
    }

    // Brightness is excluded so flickering fires stay eligible. A light that moves
    // more than kMoveTolerance, turns, or changes cone or radius starts over.
    void observe(XXH64_hash_t key, const RtLight& light, const Vector3& position, float kenshiRadius, uint32_t frame) {
      bool shaped = false;
      Vector3 direction(0.0f, 0.0f, 0.0f);
      float cosCone = 0.0f;
      if (light.getType() == RtLightType::Sphere && light.getSphereLight().getShaping().getEnabled()) {
        shaped = true;
        direction = light.getSphereLight().getShaping().getDirection();
        cosCone = light.getSphereLight().getShaping().getCosConeAngle();
      }
      State& state = states[key];
      const bool same = state.valid && shaped == state.shaped
        && length(position - state.anchor) <= kMoveTolerance
        && std::abs(kenshiRadius - state.radius) <= kRadiusTolerance * std::max(state.radius, 1.0f)
        && (!shaped || (dot(direction, state.direction) >= kDirectionTolerance
                        && std::abs(cosCone - state.cosCone) <= kConeTolerance));
      if (same) {
        if (state.lastSeen != frame) ++state.stableFrames;
      } else {
        state.valid = true;
        state.shaped = shaped;
        state.anchor = position;
        state.direction = direction;
        state.cosCone = cosCone;
        state.radius = kenshiRadius;
        state.stableFrames = 0;
      }
      state.lastSeen = frame;
    }

    // addLight's similar-light path re-keys a light whose position hash moved; carry
    // its history with it.
    void rekey(XXH64_hash_t from, XXH64_hash_t to) {
      const auto it = states.find(from);
      if (it == states.end() || from == to) return;
      State moved = it->second;
      states.erase(it);
      states[to] = moved;
    }

    bool stable(XXH64_hash_t key) {
      const auto it = states.find(key);
      return it != states.end() && it->second.stableFrames >= kStableFrames;
    }

    // Signed distance of the centre outside the view's side and near planes (the
    // frustum's planes point inward and are normalised), in units of the radius.
    float outsideRatio(cFrustum& frustum, const Vector3& center, float radius) {
      float outside = -std::numeric_limits<float>::infinity();
      for (uint32_t plane = PLANE_LEFT; plane <= PLANE_NEAR; ++plane) {
        const float4& p = frustum.GetPlane(plane);
        outside = std::max(outside, -(p.x * center.x + p.y * center.y + p.z * center.z + p.w));
      }
      return outside / radius;
    }
  }

  LightManager::LightManager(DxvkDevice* device)
    : CommonDeviceObject(device) {
  }

  LightManager::~LightManager() {
  }

  void LightManager::clear() {
    if (!m_lightDebugUILock.owns_lock()) {
      m_lightDebugUILock.lock();
    }
    m_lights.clear();
    kenshi_light_ac::reset();
    m_linearizedLights.clear();
    m_lightDebugUILock.unlock();
  }

  void LightManager::clearFromUIThread() {
    // This needs to wait for `m_lightDebugUILock` to be unlocked, so it doesn't
    // cause crashes.
    std::lock_guard<std::mutex> lock(m_lightUIMutex);
    m_lights.clear();
    m_linearizedLights.clear();

    // Note: Fallback light reset here so that changes to its settings will take effect, does not need to be part
    // of usual light clearing logic though.
    m_fallbackLight.reset();
  }

  void LightManager::garbageCollectionInternal() {
    const uint32_t currentFrame = m_device->getCurrentFrameId();
    const uint32_t framesToKeep = RtxOptions::numFramesToKeepLights();
    const uint32_t framesToSleep = RtxOptions::getNumFramesToPutLightsToSleep();

    for (auto it = m_lights.begin(); it != m_lights.end();) {
      const RtLight& light = it->second;
      if (light.isMarkedForGarbageCollection()) {
        kenshi_light_ac::states.erase(it->first);
        it = m_lights.erase(it);
        continue;
      }
      // V841: a stable Kenshi light the sweep chose to keep this frame.
      if (kenshi_light_ac::retained.count(it->first)) {
        ++it;
        continue;
      }
      const uint32_t frameLastTouched = light.getFrameLastTouched();
      if (!RtxOptions::AntiCulling::isLightAntiCullingEnabled() || // It's always True if anti-culling is disabled
          (light.getIsInsideFrustum() ||
           frameLastTouched + RtxOptions::AntiCulling::Light::numFramesToExtendLightLifetime() <= currentFrame)) {
        if (light.isDynamic || suppressLightKeeping()) {
          if (light.getFrameLastTouched() < currentFrame) {
            kenshi_light_ac::states.erase(it->first);
            it = m_lights.erase(it);
            continue;
          }
        } else if ((light.isStaticCount < framesToSleep) && (frameLastTouched + framesToKeep) <= currentFrame) {
          kenshi_light_ac::states.erase(it->first);
          it = m_lights.erase(it);
          continue;
        }
      }
      ++it;
    }

    for (auto it = m_externallyTrackedLights.begin(); it != m_externallyTrackedLights.end();) {
      RtLight& light = it->second;
      if (light.isMarkedForGarbageCollection()) {
        it = m_externallyTrackedLights.erase(it);
      } else {
        ++it;
      }
    }
  }

  void LightManager::garbageCollection(RtCamera& camera) {
    if (!m_lightDebugUILock.owns_lock()) {
      m_lightDebugUILock.lock();
    }
    if (RtxOptions::AntiCulling::isLightAntiCullingEnabled()) {
      cFrustum& cameraLightAntiCullingFrustum = camera.getLightAntiCullingFrustum();
      for (auto& [lightHash, rtLight] : getLightTable()) {
        bool isLightInsideFrustum = true;

        // We have 3 situations for a light Anti-Culling:
        // 1. Game Light: We only need to check sphere light (directional light will not be culled)
        // 2. Light replaces original light: Same as 1, we only need to care about light that the ORIGINAL type is sphere
        // 3. Light replaces mesh: Do the same as Object Anti-Culling for the original mesh
        switch (rtLight.getLightAntiCullingType()) {
        case RtLightAntiCullingType::GameLight:
          isLightInsideFrustum = sphereIntersectsFrustum(
            cameraLightAntiCullingFrustum, rtLight.getSphereLightReplacementOriginalPosition(), rtLight.getSphereLightReplacementOriginalRadius());
          break;
        case RtLightAntiCullingType::MeshReplacement:
          // Do Object-Anti-Culling if current light replaces original mesh
          if (RtxOptions::needsMeshBoundingBox()) {
            const AxisAlignedBoundingBox& boundingBox = rtLight.getMeshReplacementBoundingBox();
            const Matrix4 objectToView = camera.getWorldToView(false) * rtLight.getMeshReplacementTransform();
            isLightInsideFrustum = boundingBoxIntersectsFrustumSAT((RtCamera&)camera, boundingBox.minPos, boundingBox.maxPos, objectToView, false);
          }
          break;
        case RtLightAntiCullingType::Ignore:
          break;
        }

        if (isLightInsideFrustum) {
          rtLight.markAsInsideFrustum();
        } else {
          rtLight.markAsOutsideFrustum();
        }
      }
    }

    kenshiLightSweep(camera);

    garbageCollectionInternal();
    m_lightDebugUILock.unlock();
  }

  // Kenshi's local lights come from the game's deferred light-volume draws, so "not submitted this
  // frame" is ambiguous (culled or switched off); stock Remix holds every light for
  // numFramesToKeepLights (100) frames. Here the cases separate: Kenshi draws a light volume exactly when
  // it intersects the view, so a held light whose own volume still reaches the view but was not
  // submitted was switched off. This tests the light's reach, not whether its position is on screen,
  // which covers a distant lightning flash. A light whose volume does not reach the view is left to the
  // stock timer (off-screen lights still matter for indirect lighting).
  // Checked, not assumed: every light the game did submit must test as reaching the view; `violations`
  // counts the ones that do not, and a non-zero count means the drop decision cannot be trusted.
  namespace {
    uint32_t s_klgFrames = 0;
    uint32_t s_klgSeen = 0;
    uint32_t s_klgViolations = 0;
    uint32_t s_klgStale = 0;
    uint32_t s_klgStaleAgeMax = 0;
    uint32_t s_klgDropped = 0;
    uint32_t s_kenshiProfileLayout = 0;
  }

  // Kenshi's own light list says which lights exist and are on, so nothing about their lifetime is inferred: what
  // a complete set leaves out is gone in that frame, before the similar-light matching below can keep it.
  namespace {
    bool s_kenshiLightsComplete = false;
    uint32_t s_kenshiLightsFrame = ~0u;
  }

  void LightManager::beginKenshiLights(bool complete) {
    s_kenshiLightsComplete = complete;
    s_kenshiLightsFrame = m_device->getCurrentFrameId();
  }

  void LightManager::kenshiLightSweep(RtCamera& camera) {
    ScopedCpuProfileZone();

    if (s_kenshiLightsComplete && m_device->getCurrentFrameId() - s_kenshiLightsFrame < 100u) {
      s_kenshiProfileLayout = kenshi_light_profiles::layoutGeneration();
      kenshi_light_ac::retained.clear();
      kenshi_light_ac::states.clear();
      return;
    }

    // DX11_V849_KENSHI_LIGHT_PROFILES. A Light Types shape or Solo change made this
    // frame's Kenshi lights under new identities, or left a type out. Drop every
    // Kenshi light this frame did not send: an old sphere would otherwise stand
    // behind its new tube, or a hidden type stay lit off-screen, for as long as V843
    // keeps culled lamps. Lamps out of view return when Kenshi next sends them.
    const uint32_t profileLayout = kenshi_light_profiles::layoutGeneration();
    if (profileLayout != s_kenshiProfileLayout) {
      s_kenshiProfileLayout = profileLayout;
      const uint32_t frame = m_device->getCurrentFrameId();
      for (auto it = m_lights.begin(); it != m_lights.end();) {
        const RtLight& light = it->second;
        if (light.getLightAntiCullingType() == RtLightAntiCullingType::GameLight
         && light.getSphereLightReplacementOriginalRadius() > 0.0f
         && light.getFrameLastTouched() != frame) {
          kenshi_light_ac::states.erase(it->first);
          it = m_lights.erase(it);
        } else {
          ++it;
        }
      }
    }

    const bool drop = KenshiOptions::kenshiLightDropWhenVisible();
    const bool stats = (kenshi_telemetry::enabled() && KenshiOptions::kenshiLightGcStats());
    const bool keep = KenshiOptions::kenshiLightAntiCulling();

    kenshi_light_ac::retained.clear();
    if (!drop && !stats && !keep) {
      return;
    }

    const uint32_t currentFrame = m_device->getCurrentFrameId();
    const uint32_t grace = std::max(KenshiOptions::kenshiLightDropGraceFrames(), 1u);
    const float margin = std::max(KenshiOptions::kenshiLightCullMargin(), 1.0f);

    cFrustum& frustum = camera.getLightAntiCullingFrustum();

    // V842: learn how far outside the view Kenshi still sends a light. Camera cuts
    // are skipped: lights sent for the previous camera would inflate the boundary.
    if (keep && !camera.isCameraCut()) {
      for (const auto& [key, light] : m_lights) {
        if (light.getFrameLastTouched() != currentFrame
         || light.getLightAntiCullingType() != RtLightAntiCullingType::GameLight
         || !(light.getSphereLightReplacementOriginalRadius() > 0.0f))
          continue;
        const float ratio = kenshi_light_ac::outsideRatio(frustum,
          light.getSphereLightReplacementOriginalPosition(), light.getSphereLightReplacementOriginalRadius());
        if (std::isfinite(ratio)) {
          kenshi_light_ac::boundary = std::max(kenshi_light_ac::boundary, std::min(ratio, 2.0f));
          ++kenshi_light_ac::boundarySamples;
        }
      }
    }

    for (auto it = m_lights.begin(); it != m_lights.end();) {
      RtLight& light = it->second;

      // Only lights carrying Kenshi's own volume radius take part. The fork's
      // sun and moons, effect lights and anything owned by a replacement keep
      // their existing lifecycle untouched.
      if (light.getLightAntiCullingType() != RtLightAntiCullingType::GameLight ||
          !(light.getSphereLightReplacementOriginalRadius() > 0.0f)) {
        ++it;
        continue;
      }

      const bool reachesView = sphereIntersectsFrustum(
        frustum,
        light.getSphereLightReplacementOriginalPosition(),
        light.getSphereLightReplacementOriginalRadius() * margin);

      if (light.getFrameLastTouched() == currentFrame) {
        if (stats) ++s_klgSeen;
        if (stats && !reachesView) {
          ++s_klgViolations;
        }
        ++it;
        continue;
      }

      const uint32_t age = currentFrame - light.getFrameLastTouched();
      if (stats) {
        ++s_klgStale;
        s_klgStaleAgeMax = std::max(s_klgStaleAgeMax, age);
      }

      // V842: classify the loss once per episode, then keep a culled lamp while its
      // path-traced reach meets the view. See kenshi_light_ac.
      if (keep && kenshi_light_ac::boundarySamples >= kenshi_light_ac::kMinBoundarySamples) {
        const Vector3 position = light.getSphereLightReplacementOriginalPosition();
        const float radius = light.getSphereLightReplacementOriginalRadius();
        auto& state = kenshi_light_ac::states[it->first];
        const bool lampSized = radius <= kenshi_light_ac::kMaxRadius;
        const bool steady = state.stableFrames >= kenshi_light_ac::kStableFrames;
        if (state.lossOf != light.getFrameLastTouched()) {
          state.lossOf = light.getFrameLastTouched();
          const float ratio = kenshi_light_ac::outsideRatio(frustum, position, radius);
          state.culled = ratio >= kenshi_light_ac::boundary - kenshi_light_ac::kBoundaryMargin;
          ++(state.culled ? kenshi_light_ac::lostCulled : kenshi_light_ac::lostSwitchedOff);
          if (stats && kenshi_light_ac::decisionLogs < kenshi_light_ac::kMaxDecisionLogs) {
            ++kenshi_light_ac::decisionLogs;
            KENSHI_DIAGNOSTIC_INFO(str::format("[KenshiLightAC V842] loss frame=", currentFrame,
              " radius=", radius, " distance=", length(position - camera.getPosition(false)),
              " outsideRatio=", ratio, " boundary=", kenshi_light_ac::boundary,
              " culled=", state.culled ? 1u : 0u, " steady=", steady ? 1u : 0u, " lampSized=", lampSized ? 1u : 0u,
              " -> ", !lampSized ? "lightning-sized: drop"
                    : state.culled && steady ? "keep while reach meets view"
                    : state.culled ? "culled: stock timer" : "switched off"));
          }
        }
        // V843: a light the size of a lightning flash spans the scene; once Kenshi
        // stops sending it, it is gone, culled or not. Never let it linger.
        if (!lampSized) {
          if (age >= grace) {
            if (stats) ++s_klgDropped;
            kenshi_light_ac::states.erase(it->first);
            it = m_lights.erase(it);
            continue;
          }
          ++it;
          continue;
        }
        // V843: Kenshi culls at its measured boundary (run 13604: 0.999 radii), so a
        // lamp lost there was culled, not switched off - V765's drop (radius x 1.25)
        // removed exactly these. Steady ones are kept while their reach meets the
        // view; the rest fall to the stock anti-culling timers.
        if (state.culled) {
          if (steady && kenshi_light_ac::retained.size() < kenshi_light_ac::kMaxRetained
              && sphereIntersectsFrustum(frustum, position, radius * kenshi_light_ac::kReachScale)) {
            kenshi_light_ac::retained.insert(it->first);
            if (stats) ++kenshi_light_ac::retainedCulled;
          }
          ++it;
          continue;
        }
      }

      if (drop && reachesView && age >= grace) {
        if (stats) ++s_klgDropped;
        kenshi_light_ac::states.erase(it->first);
        it = m_lights.erase(it);
        continue;
      }

      ++it;
    }

    if (stats) ++s_klgFrames;
    kenshi_light_ac::retainedMax = std::max<uint32_t>(kenshi_light_ac::retainedMax,
      uint32_t(kenshi_light_ac::retained.size()));
    // Lights renamed by similar-light matching leave their old state behind.
    if ((currentFrame & 1023u) == 0u) {
      for (auto it = kenshi_light_ac::states.begin(); it != kenshi_light_ac::states.end();) {
        if (currentFrame - it->second.lastSeen > 4096u && !m_lights.count(it->first)) it = kenshi_light_ac::states.erase(it);
        else ++it;
      }
    }

    const uint32_t interval = KenshiOptions::kenshiLightGcStatsInterval();
    if (stats && interval > 0u && s_klgFrames >= interval) {
      KENSHI_DIAGNOSTIC_INFO(str::format(
        "[KenshiLightGC V765] frames=", s_klgFrames,
        " table=", m_lights.size(),
        " active=", m_currentActiveLightCount,
        " seen=", s_klgSeen,
        " violations=", s_klgViolations,
        " stale=", s_klgStale,
        " staleAgeMax=", s_klgStaleAgeMax,
        " dropped=", s_klgDropped,
        " noSleep=", KenshiOptions::kenshiLightNoSleep() ? 1u : 0u,
        " drop=", drop ? 1u : 0u,
        " grace=", grace,
        " margin=", margin,
        " keep=", keep ? 1u : 0u,
        " boundary=", kenshi_light_ac::boundary,
        " boundarySamples=", kenshi_light_ac::boundarySamples,
        " lostCulled=", kenshi_light_ac::lostCulled,
        " lostSwitchedOff=", kenshi_light_ac::lostSwitchedOff,
        " retainedMax=", kenshi_light_ac::retainedMax,
        " retainedFrames=", kenshi_light_ac::retainedCulled));
      kenshi_light_ac::retainedMax = kenshi_light_ac::retainedCulled = 0;
      kenshi_light_ac::lostCulled = kenshi_light_ac::lostSwitchedOff = 0;

      s_klgFrames = 0;
      s_klgSeen = 0;
      s_klgViolations = 0;
      s_klgStale = 0;
      s_klgStaleAgeMax = 0;
      s_klgDropped = 0;
    }
  }

  void LightManager::dynamicLightMatching() {
    ScopedCpuProfileZone();
    const uint32_t currentFrame = m_device->getCurrentFrameId();
    if (s_kenshiLightsFrame == currentFrame) {
      if (!m_lightDebugUILock.owns_lock())
        m_lightDebugUILock.lock();
      for (auto it = m_lights.begin(); it != m_lights.end();) {
        const RtLight& light = it->second;
        const bool gone = light.getLightAntiCullingType() == RtLightAntiCullingType::GameLight
          && light.getSphereLightReplacementOriginalRadius() > 0.0f && light.getFrameLastTouched() != currentFrame;
        it = gone ? m_lights.erase(it) : std::next(it);
      }
    }
    // Try match up any stragglers now we have the full light list this frame.
    for (auto it = m_lights.cbegin(); it != m_lights.cend(); ) {
      const RtLight& light = it->second;
      // Only looking for instances of dynamic lights that have been updated on the previous frame
      if (light.getFrameLastTouched() + 1 != m_device->getCurrentFrameId()) {
        ++it;
        continue;
      }
      // Only interested in updating lights that have been around a while, this implicitly avoids searching for new lights that have been updated.
      if (light.getBufferIdx() == kNewLightIdx) {
        ++it;
        continue;
      }

      float currentSimilarity = -1.f;
      // Note: Using an iterator for the found similar light is safe here because the m_lights map will not change between where
      // it is found and where it is accessed.
      std::optional<decltype(m_lights)::iterator> similarLight;
      for (auto similarLightIterator = m_lights.begin(); similarLightIterator != m_lights.end(); ++similarLightIterator) {
        const RtLight& newLight = similarLightIterator->second;
        // Skip comparing to old lights, this check implicitly avoids comparing the exact same light.
        if (newLight.getBufferIdx() != kNewLightIdx)
          continue;

        const float similarity = isSimilar(light, newLight, RtxOptions::uniqueObjectDistance());
        // Update the cached light if it's similar.
        if (similarity > currentSimilarity) {
          similarLight = similarLightIterator;
          currentSimilarity = similarity;
        }
      }

      if (currentSimilarity >= 0 && similarLight.has_value()) {
        // This is a dynamic light!
        RtLight& dynamicLight = (*similarLight)->second;
        dynamicLight.isDynamic = true;

        // This is the same light, so update our new light
        updateLight(light, dynamicLight);

        // Remove the previous frames version
        it = m_lights.erase(it);
      } else {
        ++it;
      }
    }
  }

  void LightManager::prepareSceneData(Rc<DxvkContext> ctx, CameraManager const& cameraManager) {
    ScopedCpuProfileZone();
    // Note: Early outing in this function (via returns) should be done carefully (or not at all ideally) as it may skip important
    // logic such as swapping the current/previous frame light buffer, updating light count information or allocating/updating the
    // light buffer which may cause issues in some cases (or rather already has, which is why this warning exists).

    // Create or remove a fallback light depending on if any lights are present in the game and the fallback light mode

    const auto mode = fallbackLightMode();

    const bool noLightsPresent = m_lights.empty() && m_externallyTrackedLights.empty() && m_externalActiveLightList.empty();

    if (
      mode == FallbackLightMode::Always ||
      (mode == FallbackLightMode::NoLightsPresent && noLightsPresent)
    ) {
      auto const& mainCamera = cameraManager.getMainCamera();
      const auto oldFallbackLightPresent = m_fallbackLight.has_value();

      const auto type = fallbackLightType();

      if (type == FallbackLightType::Distant) {
        // Note: Distant light does not need to be dynamic, do not recreate every frame.
        if (!oldFallbackLightPresent || s_fallbackLightDirty) {
          // Create the Distant Fallback Light
          const auto oldDirectionalLightBufferIndex = oldFallbackLightPresent ? m_fallbackLight->getBufferIdx() : 0;

          s_fallbackLightDirty = false;
          m_fallbackLight.emplace(RtDistantLight(
            // Note: Distant light direction must be normalized, but a non-normalized direction is provided as an option.
            normalize(fallbackLightDirection()),
            fallbackLightAngle() * kDegreesToRadians / 2.0f,
            fallbackLightRadiance()
          ));

          if (oldFallbackLightPresent) {
            // Note: Carry buffer index over from previous frame if the fallback light was present on the last frame.
            m_fallbackLight->setBufferIdx(oldDirectionalLightBufferIndex);
          }
        }
      } else if (type == FallbackLightType::Sphere) {
        // Create the Sphere Fallback Light

        // sphere light is always recreated every frame, so we can reset the dirty flag
        s_fallbackLightDirty = false;

        const auto oldSphereLightBufferIndex = oldFallbackLightPresent ? m_fallbackLight->getBufferIdx() : 0;

        const auto enableFallback = enableFallbackLightShaping();

        const bool shapingEnabled = enableFallback;
        Vector3 primaryAxis = Vector3(0.0f, 0.0f, 1.0f);
        float cosConeAngle = 0.0f;
        float coneSoftness = 0.0f;
        float focusExponent = 0.0f;

        if (enableFallback) {
          if (enableFallbackLightViewPrimaryAxis()) {
            primaryAxis = mainCamera.getDirection();
          } else {
            // Note: Must normalize the fallback light's primary axis as it is specified by options or ImGui and has
            // no hard requirement to be normalized.
            primaryAxis = safeNormalize(fallbackLightPrimaryAxis(), Vector3(0.0f, 0.0f, 1.0f));
          }

          cosConeAngle = std::cos(fallbackLightConeAngle() * kDegreesToRadians);
          coneSoftness = fallbackLightConeSoftness();
          focusExponent = fallbackLightFocusExponent();
        }

        // Note: Will be recreated every frame due to the need to be dynamic. Not super effecient but this is only
        // a one-off use case for debugging so performance is not super important here.
        m_fallbackLight.emplace(RtSphereLight(
          mainCamera.getPosition() + fallbackLightPositionOffset(),
          fallbackLightRadiance(),
          fallbackLightRadius(),
          RtLightShaping(shapingEnabled, primaryAxis, cosConeAngle, coneSoftness, focusExponent)
        ));

        // Update light dynamic properties

        // Note: Sphere fallback lights are dynamic due to following the camera position.
        m_fallbackLight->isDynamic = true;

        if (oldFallbackLightPresent) {
          // Note: Carry buffer index over from previous frame if the fallback light was present on the last frame.
          m_fallbackLight->setBufferIdx(oldSphereLightBufferIndex);
        }
      }
    } else if (
      (mode == FallbackLightMode::Never) ||
      (mode == FallbackLightMode::NoLightsPresent && !noLightsPresent)
    ) {
      if (m_fallbackLight.has_value()) {
        m_fallbackLight.reset();
      }
    }

    // Light buffer
    const uint32_t previousLightActiveCount = m_currentActiveLightCount;
    m_currentActiveLightCount = 0;

    std::swap(m_lightBuffer, m_previousLightBuffer);

    // Linearize the light list
    // Note: This is done rather than just iterating over the light list twice mostly so that the fallback light
    // can be processed like all other lights without complex logic at the cost of potentially more computational
    // cost, but it might actually work out in favor of performance since unordered map traversal done redundantly
    // may be more expensive than simple vector traversal on the linearized list.
    
    m_linearizedLights.clear();

    if (m_fallbackLight) {
      m_linearizedLights.emplace_back(&*m_fallbackLight);
    }

    for (auto&& pair : m_lights) {
      RtLight& light = pair.second;

      m_linearizedLights.emplace_back(&light);
    }

    for (auto&& pair : m_externallyTrackedLights) {
      m_linearizedLights.emplace_back(&pair.second);
    }

    for (auto& handle : m_externalActiveLightList) {
      auto found = m_externalLights.find(handle);
      if (found != m_externalLights.end()) {
        m_linearizedLights.emplace_back(&found->second);
     }
    }

    // Count the active light of each type

    m_lightTypeRanges.fill(LightRange {});
    for (auto&& linearizedLight : m_linearizedLights) {
      const RtLight& light = *linearizedLight;

      if (light.getColorAndIntensity().w <= 0) {
        continue;
      }

      ++m_lightTypeRanges[static_cast<uint32_t>(light.getType())].count;
      ++m_currentActiveLightCount;

      // Note: Highest light index reserved for the invalid index sentinel.
      if (m_currentActiveLightCount == LIGHT_INDEX_INVALID) {
        ONCE(Logger::info(str::format("[RTX-Compatibility-Info] Raytracing support more than 65535 lights currently, skipping some lights for now.")));
        break;
      }
    }

    // Arrange the ligth ranges of each types sequentially in the buffer, reset the counts

    uint offset = 0;
    for (uint lightType = 0; lightType < lightTypeCount; ++lightType) {
      LightRange& range = m_lightTypeRanges[lightType];
      range.offset = offset;
      offset += range.count;
      range.count = 0;
    }

    assert(offset == m_currentActiveLightCount);
    uint32_t lightsWritten = 0;

    const size_t lightsGPUSize = m_currentActiveLightCount * kLightGPUSize;
    const uint32_t lightMappingBufferEntries = m_currentActiveLightCount + previousLightActiveCount;

    // Resize persistent data buffers
    // Note: std::vector::shrink_to_fit may potentially be useful to call on these buffers in the future if the new desired size is much smaller
    // than the reserved capacity if support for many more lights than 2^16 is desired to allow reclaiming of some memory. For now though this
    // is not an issue and the buffers are allowed to keep whatever capacity they have allocated between calls for the sake of performance.

    m_lightsGPUData.resize(lightsGPUSize);
    memset(m_lightsGPUData.data(), 0xff, sizeof(char)* m_lightsGPUData.size());
    m_lightMappingData.resize(lightMappingBufferEntries);

    // Clear all slots to new light
    memset(m_lightMappingData.data(), kNewLightIdx, sizeof(uint16_t) * m_lightMappingData.size());

    // Write the light data into the previously allocated ranges
    for (auto&& linearizedLight : m_linearizedLights) {
      RtLight& light = *linearizedLight;

      if (light.getColorAndIntensity().w > 0 && lightsWritten < m_currentActiveLightCount) {
        // Find the buffer location for this light
        LightRange& range = m_lightTypeRanges[static_cast<uint32_t>(light.getType())];
        uint32_t newBufferIdx = range.offset + range.count;
        ++range.count;

        // RTXDI needs a mapping from previous light idx to current (to deal with light list reordering)
        if (light.getBufferIdx() != kNewLightIdx)
          m_lightMappingData[m_currentActiveLightCount + light.getBufferIdx()] = (uint16_t)newBufferIdx;

        // Also a mapping from current light idx to previous (for unbiased resampling)
        m_lightMappingData[newBufferIdx] = light.getBufferIdx();

        // Prepare data for GPU
        size_t dataOffset = newBufferIdx * kLightGPUSize;
        assert(dataOffset < lightsGPUSize);
        light.writeGPUData(m_lightsGPUData.data(), dataOffset);
        // V826: tag only Kenshi's injected sun, leaving other distant lights alone.
        if (light.getType() == RtLightType::Distant && light.atmosphereCloudShadowed
         && RtxOptions::kenshiSunDrive() && RtxOptions::skyMode() == SkyMode::SkyboxRasterization) {
          uint32_t flags;
          std::memcpy(&flags, m_lightsGPUData.data() + dataOffset - sizeof(flags), sizeof(flags));
          flags |= LIGHT_FLAG_KENSHI_BIOME_SUN;
          std::memcpy(m_lightsGPUData.data() + dataOffset - sizeof(flags), &flags, sizeof(flags));
        }

        // Update the position in buffer for next frame
        light.setBufferIdx(newBufferIdx);

        // Guard against overflowing the light buffer, in case the light counting loop above terminated early
        ++lightsWritten;
      } else {
        // This light is either disabled or didn't fit into the buffer, so set its buffer index to invalid.
        light.setBufferIdx(kNewLightIdx);
      }
    }

    // Allocate the light buffer and copy its contents from host to device memory
    DxvkBufferCreateInfo info;
    info.usage = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
    info.access = VK_ACCESS_TRANSFER_WRITE_BIT;
    info.size = align(lightsGPUSize, kBufferAlignment);

    // Note: Only allocating the light buffer here, not the previous light buffer as on the first frame it is fine for it to be null as
    // no previous frame light indices can possibly exist (and thus nothing in the shader should be trying to access it). On the next frame
    // after the light buffer and previous light buffer are swapped, this code will allocate another buffer and the process will continue
    // fine swapping back and forth from that point onwards.
    if (info.size > 0 && (m_lightBuffer == nullptr || info.size > m_lightBuffer->info().size)) {
      m_lightBuffer = m_device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXBuffer, "Light Buffer");
    }

    info.size = align(lightMappingBufferEntries * sizeof(uint16_t), kBufferAlignment);
    if (info.size > 0 && (m_lightMappingBuffer == nullptr || info.size > m_lightMappingBuffer->info().size)) {
      m_lightMappingBuffer = m_device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXBuffer, "Light Mapping Buffer");
    }
    
    if (!m_lightsGPUData.empty()) {
      ctx->writeToBuffer(m_lightBuffer, 0, m_lightsGPUData.size(), m_lightsGPUData.data());
    }

    if (!m_lightMappingData.empty()) {
      ctx->writeToBuffer(m_lightMappingBuffer, 0, m_lightMappingData.size() * sizeof(uint16_t), m_lightMappingData.data());
    }

    // If there are no lights with >0 intensity, then clear the list...
    if (m_currentActiveLightCount == 0)
      clear();

    // Generate a GPU dome light if necessary
    DomeLight activeDomeLight;
    if (getActiveDomeLight(activeDomeLight)) {
      // Ensures a texture stays in VidMem
      SceneManager& sceneManager = device()->getCommon()->getSceneManager();
      sceneManager.trackTexture(activeDomeLight.texture, m_gpuDomeLightArgs.textureIndex, true, false);

      m_gpuDomeLightArgs.active = true;
      m_gpuDomeLightArgs.radiance = activeDomeLight.radiance;
      m_gpuDomeLightArgs.worldToLightTransform = activeDomeLight.worldToLight;
    } else {
      m_gpuDomeLightArgs.active = false;
      m_gpuDomeLightArgs.radiance = Vector3(0.0f);
      m_gpuDomeLightArgs.textureIndex = BINDING_INDEX_INVALID;
    }

    // Reset external active light list.
    m_externalActiveDomeLight = nullptr;
    m_externalActiveLightList.clear();
  }

  static const float kNotSimilar = -1.f;
  float LightManager::isSimilar(const RtLight& a, const RtLight& b, float distanceThreshold) {
    static const float kCosAngleSimilarityThreshold = cos(5.f * kPi / 180.f);

    // Basic similarity check.
    const bool sameType = a.getType() == b.getType();

    if (!sameType)
      return kNotSimilar;

    if (a.getType() == RtLightType::Distant) {
      // Distant lights should be compared against their direction
      const float cosAngle = dot(a.getDirection(), b.getDirection());
      const bool similarDirection = cosAngle >= kCosAngleSimilarityThreshold;

      return similarDirection ? cosAngle : kNotSimilar;
    } else {
      // This is just an epsilon, at which distance should we collapse similar lights into a single light.
      const float distNormalized = length(a.getPosition() - b.getPosition()) / distanceThreshold;
      const bool similarPosition = distNormalized <= 1.f;

      if (a.getType() == RtLightType::Sphere) {
        const RtLightShaping& aShaping = a.getSphereLight().getShaping();
        const RtLightShaping& bShaping = b.getSphereLight().getShaping();
        if (aShaping.getEnabled() != bShaping.getEnabled()) {
          return kNotSimilar;
        }

        if (aShaping.getEnabled() && bShaping.getEnabled()) {
          const float cosAxis = dot(aShaping.getDirection(), bShaping.getDirection());
          if (cosAxis < kCosAngleSimilarityThreshold) {
            return kNotSimilar;
          }
          const float coneAngleDelta = std::abs(aShaping.getCosConeAngle() - bShaping.getCosConeAngle());
          if (coneAngleDelta > 0.01f) {
            return kNotSimilar;
          }
          float coneSoftnessDelta = std::abs(aShaping.getConeSoftness() - bShaping.getConeSoftness());
          if (coneSoftnessDelta > 0.01f) {
            return kNotSimilar;
          }
        }
      }

      return similarPosition ? (1.f - distNormalized) : kNotSimilar;
    }
  }

  void LightManager::updateLight(const RtLight& in, RtLight& out) {
    // This is somewhat of a blank slate currently to allow for future improvement.
    out.isStaticCount = 0; // This light is not static anymore.
    out.setBufferIdx(in.getBufferIdx());  // We remapped this light.
  }

  RtLight* LightManager::addLight(const RtLight& rtLight, const DrawCallState& drawCallState, const RtLightAntiCullingType antiCullingType) {
    if (drawCallState.getCategoryFlags().test(InstanceCategories::IgnoreLights))
      return nullptr;

    // Mesh->Lights Replacement
    if (antiCullingType == RtLightAntiCullingType::MeshReplacement) {
      rtLight.cacheMeshReplacementAntiCullingProperties(
        drawCallState.getTransformData().objectToWorld, drawCallState.getGeometryData().boundingBox);
    }

    return addLight(rtLight, antiCullingType);
  }

  void LightManager::addGameLight(const Dx11LightType type, const RtLight& rtLight, const float kenshiCullRadius,
                                  const Vector3& kenshiOrigin) {
    switch (type) {
    case DX11_LIGHT_DIRECTIONAL:
      if (ignoreGameDirectionalLights())
        return;
      break;

    case DX11_LIGHT_POINT:
      if (ignoreGamePointLights())
        return;
      break;

    case DX11_LIGHT_SPOT:
      if (ignoreGameSpotLights())
        return;
      break;
    default:
      assert(false && "Invalid option passed to addGameLight");
      break;
    }

    // DX11_V765_KENSHI_LIGHT_GC. A Kenshi harvest carries the game's own volume
    // radius; park it in the anti-culling union so kenshiLightSweep can ask
    // whether the game would still be drawing this light. The union only
    // survives RtLight::copyFrom under the GameLight type, hence GameLight here
    // for spots as well as points - which is also the truer answer for stock
    // light anti-culling, since that path otherwise tests the fixed 4.0 sphere
    // radius rather than the light's actual reach.
    //
    // DX11_V849: tubes too - the union holds a position and a radius whatever the
    // light's shape - and that position is the game's own, so a profile's offset
    // never moves where lifetime, culling or V842's measured boundary look.
    const bool carryKenshiRadius = kenshiCullRadius > 0.0f;

    RtLight* added = nullptr;

    if (carryKenshiRadius) {
      rtLight.cacheLightReplacementAntiCullingProperties(kenshiOrigin, kenshiCullRadius);
      const bool identified = s_kenshiLightsComplete && s_kenshiLightsFrame == m_device->getCurrentFrameId();
      added = addLight(rtLight, RtLightAntiCullingType::GameLight, identified);
      if (added != nullptr && identified)
        added->isStaticCount = 0;
      else if (added != nullptr)
        kenshi_light_ac::observe(rtLight.getTransformedHash(), rtLight, kenshiOrigin, kenshiCullRadius,
          m_device->getCurrentFrameId());
    } else if (RtxOptions::AntiCulling::isLightAntiCullingEnabled() && type == DX11_LIGHT_POINT) {
      // Cache the sphere light data into replacement properties so we can unify the game light and light replacement into a single case in LightManager::garbageCollection
      rtLight.cacheLightReplacementAntiCullingProperties(rtLight.getSphereLight());

      added = addLight(rtLight, RtLightAntiCullingType::GameLight);
    } else {
      added = addLight(rtLight, RtLightAntiCullingType::Ignore);
    }

    // Hold the light one step below the sleep threshold. A sleeping light is never updated again, and
    // garbageCollectionInternal's erase test requires isStaticCount < framesToSleep, so sleep would make
    // it permanent. The light hash excludes radiance (rtx_lights_data.cpp), so isStaticCount only measures
    // "position unchanged".
    if (added != nullptr && KenshiOptions::kenshiLightNoSleep()) {
      const uint32_t sleepAt = RtxOptions::getNumFramesToPutLightsToSleep();
      if (sleepAt > 0u && added->isStaticCount >= sleepAt) {
        added->isStaticCount = sleepAt - 1u;
      }
    }
  }

  RtLight* LightManager::addLight(const RtLight& rtLight, const RtLightAntiCullingType antiCullingType, bool identified) {
    if (!m_lightDebugUILock.owns_lock()) {
      // As addLight can actually erase old lights, we need to lock the mutex starting from the first call each frame.
      m_lightDebugUILock.lock();
    }

    // This light is "off". This includes negative valued lights which in D3D games originally would act as subtractive lighting.
    const Vector3 originalRadiance = rtLight.getRadiance();
    if (originalRadiance.x < 0 || originalRadiance.y < 0 || originalRadiance.z < 0
        || (originalRadiance.x <= 0 && originalRadiance.y <= 0 && originalRadiance.z <= 0))
      return nullptr;

    RtLight* result = nullptr;
    rtLight.setLightAntiCullingType(antiCullingType);

    const auto& foundLightIt = m_lights.find(rtLight.getTransformedHash());
    if (foundLightIt != m_lights.end()) {
      // Ignore changes in the same frame
      if (foundLightIt->second.getFrameLastTouched() != m_device->getCurrentFrameId()) {
        if (!rtLight.isDynamic && !suppressLightKeeping()) {
          // Update the light - its an exact hash match (meaning it's static)
          const uint32_t isStaticCount = foundLightIt->second.isStaticCount;

          // If this light hasnt moved for N frames, put it to sleep.  This is a defeat device to stop games aggressively ramping up/down intensity as lights 
          if (isStaticCount < RtxOptions::getNumFramesToPutLightsToSleep()) {
            uint32_t bufferIdx = foundLightIt->second.getBufferIdx();
            foundLightIt->second = rtLight;
            foundLightIt->second.setBufferIdx(bufferIdx);
          }

          // Still static, so increment our counter.
          foundLightIt->second.isStaticCount = isStaticCount + 1;
        } else {
          uint32_t bufferIdx = foundLightIt->second.getBufferIdx();
          foundLightIt->second = rtLight;
          foundLightIt->second.setBufferIdx(bufferIdx);
        }

        // We saw this light so bump its frame counter.
        foundLightIt->second.setFrameLastTouched(m_device->getCurrentFrameId());
      }
      result = &foundLightIt->second;
    } else {
      //  Try find a similar light
      std::optional<decltype(m_lights)::iterator> similarLight;
      float bestSimilarity = kNotSimilar;
      for (auto similarLightIterator = m_lights.begin(); !identified && similarLightIterator != m_lights.end(); ++similarLightIterator) {
        const RtLight& light = similarLightIterator->second;
        if (light.getPrimInstanceOwner().getReplacementInstance() != nullptr) {
          // lights that are part of a replacement should not be considered.
          continue;
        }

        // Update the cached light if it's similar.  This should catch minor perturbations in static lights (e.g. due to precision loss)
        const float kDistanceThresholdMeters = 0.02f;
        const float kDistanceThresholdWorldUnits = kDistanceThresholdMeters * RtxOptions::getMeterToWorldUnitScale();
        const float thisLightsSimilarity = isSimilar(light, rtLight, kDistanceThresholdWorldUnits);

        if (thisLightsSimilarity >= 0.f && thisLightsSimilarity > bestSimilarity) {
          // Copy off light state.
          similarLight = similarLightIterator;
          bestSimilarity = thisLightsSimilarity;
        } 
      }

      // Add as a new light (with/out updated data depending on if a similar light was found)
      const auto& [localLightIterator, addedSuccessfully] = m_lights.try_emplace(rtLight.getTransformedHash(), rtLight);
      RtLight& localLight = localLightIterator->second;

      // Note: Ensure that the new light was added successfully (meaning that no existing light existed in the light map at the
      // given Light instance hash). This should always be the case as this code is in the "else" branch of a check to see if the
      // light exists in the map already, meaning a light with this hash should not be present in this case.
      // If this fact ever changes, use insert_or_assign instead of emplace to insert or overwrite the light in the map if that is
      // the desired behavior.
      assert(addedSuccessfully);

      if (similarLight.has_value()) {
        kenshi_light_ac::rekey(similarLight.value()->first, rtLight.getTransformedHash());
        // Copy/interpolate any state we like from the similar light.
        updateLight(similarLight.value()->second, localLight);

        // Remove the similar light from the map
        m_lights.erase(similarLight.value());
      }

      // Record we saw this light
      localLight.setFrameLastTouched(m_device->getCurrentFrameId());
      result = &localLight;
    }
    return result;
  }

  // Creates a new externally tracked light. These lights have their lifecycle managed by external systems
  // rather than LightManager's frame-to-frame tracking and anti-culling systems.
  RtLight* LightManager::createExternallyTrackedLight(const RtLight& light) {
    if (!m_lightDebugUILock.owns_lock()) {
      m_lightDebugUILock.lock();
    }
    
    auto [newLightIt, addedSuccessfully] = m_externallyTrackedLights.try_emplace(m_nextExternallyTrackedLightId, light);
    assert(addedSuccessfully);
    RtLight* newLight = &newLightIt->second;
    newLight->setExternallyTrackedLightId(m_nextExternallyTrackedLightId);
    m_nextExternallyTrackedLightId++;
    return newLight;
  }

  // Updates an existing externally tracked light with new data. The light's lifecycle is managed by external systems
  // rather than LightManager's frame-to-frame tracking and anti-culling systems.
  void LightManager::updateExternallyTrackedLight(RtLight* light, const RtLight& newLight) {
    if (!m_lightDebugUILock.owns_lock()) {
      m_lightDebugUILock.lock();
    }
    assert(light->getExternallyTrackedLightId() != kInvalidExternallyTrackedLightId && " light passed to updateExternallyTrackedLight is not actually externally tracked.");
    uint16_t bufferIdx = light->getBufferIdx();
    *light = newLight;
    light->setFrameLastTouched(m_device->getCurrentFrameId());
    light->setBufferIdx(bufferIdx);
  }


  void LightManager::addExternalLight(remixapi_LightHandle handle, const RtLight& rtlight) {
    auto found = m_externalLights.find(handle);
    if (found != m_externalLights.end()) {
      // TODO: warn the user about id collision,
      //       or just overwriting existing one is fine?
      found->second = rtlight;
    } else {
      m_externalLights.emplace(handle, rtlight);
    }
  }

  void LightManager::removeExternalLight(remixapi_LightHandle handle) {
    m_externalLights.erase(handle);
    m_externalDomeLights.erase(handle);
  }

  bool LightManager::getActiveDomeLight(DomeLight& domeLightOut) {
    if (m_externalDomeLights.size() == 0 || m_externalActiveDomeLight == nullptr) {
      return false;
    }

    auto found = m_externalDomeLights.find(m_externalActiveDomeLight);
    if (found == m_externalDomeLights.end()) {
      // Invalid active dome light, reset it
      m_externalActiveDomeLight = nullptr;
      return false;
    }

    domeLightOut = found->second;

    return true;
  }

  void LightManager::addExternalDomeLight(remixapi_LightHandle handle, const DomeLight& domeLight) {
    auto found = m_externalDomeLights.find(handle);
    if (found != m_externalDomeLights.end()) {
      // TODO: warn the user about id collision,
      //       or just overwriting existing one is fine?
      found->second = domeLight;
    } else {
      m_externalDomeLights.emplace(handle, domeLight);
    }
  }

  void LightManager::addExternalLightInstance(remixapi_LightHandle enabledLight) {
    if (m_externalLights.find(enabledLight) != m_externalLights.end()) {
      m_externalActiveLightList.insert(enabledLight);
    } else if (m_externalDomeLights.find(enabledLight) != m_externalDomeLights.end() && m_externalActiveDomeLight == nullptr) {
      m_externalActiveDomeLight = enabledLight;
    }
  }

  void LightManager::setRaytraceArgs(RaytraceArgs& raytraceArgs, uint32_t rtxdiInitialLightSamples, uint32_t volumeRISInitialLightSamples, uint32_t risLightSamples) const
  {
    // The algorithm below performs two tasks:
    // 1. Fills raytraceArgs.lightRanges[] with light range offsets and counts;
    // 2. Distributes the RTXDI and RIS samples statically among the light types, proportional to the light counts.
    //
    // The distribution code makes sure that there is at least one sample for each non-empty type, and the rest is
    // approximate, i.e. the sample counts set by the user are just guidelines and the actual total count can be
    // slightly different.

    raytraceArgs.rtxdiTotalSampleCount = 0;
    raytraceArgs.volumeRISTotalSampleCount = 0;
    raytraceArgs.risTotalSampleCount = 0;

    // Calculate the requested amount of samples per active light, but no more than 1
    const float rtxdiSamplesPerLight = std::min(1.f, (float)rtxdiInitialLightSamples / std::max(m_currentActiveLightCount, 1u));
    const float volumeRISSamplesPerLight = std::min(1.f, (float)volumeRISInitialLightSamples / std::max(m_currentActiveLightCount, 1u));
    const float risSamplesPerLight = std::min(1.f, (float)risLightSamples / std::max(m_currentActiveLightCount, 1u));

    // Go over all light types and ranges
    for (uint32_t lightType = 0; lightType < lightTypeCount; ++lightType) {
      const LightRange& srcRange = m_lightTypeRanges[lightType];
      LightRangeInfo& dstRange = raytraceArgs.lightRanges[lightType];

      // Copy the range info
      dstRange.offset = srcRange.offset;
      dstRange.count = srcRange.count;

      // Calculate the actual sample counts for this light type
      // Note: uint16 safe to use here as the total number of samples to take is a uint16 to begin with and thus these values
      // for per-light type sample counts should not be greater.
      dstRange.rtxdiSampleCount = (srcRange.count > 0 && rtxdiSamplesPerLight > 0.f)
        ? std::max((uint16_t)1u, (uint16_t) roundf(rtxdiSamplesPerLight * (float) srcRange.count)) : 0u;
      dstRange.volumeRISSampleCount = (srcRange.count > 0 && volumeRISSamplesPerLight > 0.f)
        ? std::max((uint16_t)1u, (uint16_t) roundf(volumeRISSamplesPerLight * (float) srcRange.count)) : 0u;
      dstRange.risSampleCount = (srcRange.count > 0 && risSamplesPerLight > 0.f)
        ? std::max((uint16_t)1u, (uint16_t) roundf(risSamplesPerLight * (float) srcRange.count)) : 0u;

      // Count the total samples - necessary to compute the correct PDF during sampling (not currently used by RTXDI anymore
      // at least due to changing how it does its sampling, still in use in other cases though).
      raytraceArgs.rtxdiTotalSampleCount += dstRange.rtxdiSampleCount;
      raytraceArgs.volumeRISTotalSampleCount += dstRange.volumeRISSampleCount;
      raytraceArgs.risTotalSampleCount += dstRange.risSampleCount;
    }
  }

  uint LightManager::getLightCount(uint type) {
    if (type >= lightTypeCount) {
      return 0;
    }
    return m_lightTypeRanges[type].count;
  }

}  // namespace dxvk

#include "rtx_kenshi_light_profiles.inl"
