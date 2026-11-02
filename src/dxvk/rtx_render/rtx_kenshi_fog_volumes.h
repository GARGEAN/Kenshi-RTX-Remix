#pragma once

// Per-frame transport for Kenshi's local fog volumes. The usual bridge->renderer transport (an
// RTX_OPTION written with setDeferred) cannot carry an array, so this is a small fixed-size store,
// written by d3d11_rtx.cpp as draws arrive, captured before injection, and read by rtx_composite.cpp.
// Each injection owns one immutable frame copy (both in d3d11.dll). The cap costs only
// constant-buffer bytes - the shader loops to the live count.

#include <cstdint>
#include <cstring>
#include <mutex>
#include <memory>
#include <cmath>

namespace dxvk {
  namespace kenshi_fog {

    // 32 volumes. Kenshi's block hulls are far larger than the 50000-unit view distance, so most of the
    // world's blocks pass the frustum cull at once (18 were measured publishable in one Swamp frame), and an
    // overflow drops whichever volumes the per-frame back-to-front sort puts last, so fog blinks with camera
    // yaw. fogfeatures.dat holds 26 blocks/spheres plus two cylinders (published since V815), so with duplicates
    // rejected real geometry cannot overflow 32; m_dropped reports a mod that does.
    // Cost: 160 constant-buffer bytes per volume (CompositeArgs 8288 -> 10848 of a 64 KiB uniform buffer);
    // per-pixel cost follows the live count.
    static constexpr uint32_t kMaxFogVolumes = 32u;

    enum VolumeType : uint32_t {
      Type_None = 0u,
      Type_Block = 1u,      // fog_planes_fs  - convex hull of 7 planes
      Type_Sphere = 2u,     // fog_sphere_fs  - analytic sphere with break-up
      Type_Cylinder = 3u,   // fog_beam_fs    - capped cylinder
    };

    struct Volume {
      // Block:    seven world-space planes, dot(n, p) <= w.
      // Sphere:   [0] = (centre.xyz, radius).
      // Cylinder: [0] = (base.xyz, radius), [1] = (axis.xyz, height).
      float planes[7][4] = {};
      float colour[4] = {};      // rgb + a
      float density = 0.0f;
      float edgeBlur = 0.0f;
      float sunLight = 1.0f;     // sunColour.w, the `light` argument of fogValue
      uint32_t type = Type_None;
      // Blocks only. fog_planes_fs adds this to the CAMERA before testing
      // the planes (`camera += worldOffset`), so it must travel with them
      // rather than being folded into the plane constants.
      float worldOffset[3] = {};
    };

    // fog_beam_vs measures X at 0.4 and Y at 1.0 in the authored hull.
    inline bool setCylinderGeometry(Volume& volume, const float* world) {
      const float radius = 0.4f * std::sqrt(world[0] * world[0] + world[1] * world[1] + world[2] * world[2]);
      const float height = std::sqrt(world[4] * world[4] + world[5] * world[5] + world[6] * world[6]);
      if (!(radius > 0.0f && height > 0.0f) || !std::isfinite(radius) || !std::isfinite(height))
        return false;
      for (uint32_t i = 0; i < 3u; ++i) {
        if (!std::isfinite(world[12 + i]))
          return false;
        volume.planes[0][i] = world[12 + i];
        volume.planes[1][i] = world[4 + i] / height;
      }
      volume.planes[0][3] = radius;
      volume.planes[1][3] = height;
      return true;
    }

    struct Frame {
      Volume volumes[kMaxFogVolumes] = {};
      uint32_t count = 0u;
    };

    class Store {
    public:
      static Store& get() {
        static Store s_instance;
        return s_instance;
      }

      // The clear is keyed on the frame id rather than an external begin-frame call:
      // D3D11Rtx::ResetCommandListState() runs several times per frame and would wipe the volumes between the
      // fog draws and the composite read.
      // V815: use the app-thread Reflex frame, not the CS-thread present count.
      void add(const Volume& volume, uint64_t frameId) {
        std::lock_guard<std::mutex> lock { m_lock };
        if (frameId != m_frameId) {
          m_frameId = frameId;
          m_count = 0u;
        }
        // Reject duplicate draws within this app frame. V815 captures on the app thread before injection;
        // the old CS-present key allowed two app frames to overlap and double their fog.
        for (uint32_t i = 0; i < m_count; ++i) {
          if (sameVolume(m_volumes[i], volume)) {
            ++m_duplicates;
            return;
          }
        }
        if (m_count >= kMaxFogVolumes) {
          ++m_dropped;
          return;
        }
        m_volumes[m_count++] = volume;
      }

      // Capture on the producer before EmitCs. Keep the >4 KiB payload outside
      // the command chunk, and publish it on the CS thread before injectRTX.
      std::shared_ptr<const Frame> capture(uint64_t frameId) const {
        auto frame = std::make_shared<Frame>();
        std::lock_guard<std::mutex> lock { m_lock };
        if (frameId == m_frameId) {
          frame->count = m_count;
          std::memcpy(frame->volumes, m_volumes, sizeof(Volume) * m_count);
        }
        return frame;
      }

      void publish(const std::shared_ptr<const Frame>& frame) {
        std::lock_guard<std::mutex> lock { m_lock };
        m_renderFrame = frame;
      }

      uint32_t snapshot(Volume* out, uint32_t maxOut) const {
        std::lock_guard<std::mutex> lock { m_lock };
        const uint32_t count = m_renderFrame ? m_renderFrame->count : 0u;
        const uint32_t n = count < maxOut ? count : maxOut;
        if (out != nullptr && n > 0u) {
          std::memcpy(out, m_renderFrame->volumes, sizeof(Volume) * n);
        }
        return n;
      }

      uint32_t droppedCount() const {
        std::lock_guard<std::mutex> lock { m_lock };
        return m_dropped;
      }

      uint32_t duplicateCount() const {
        std::lock_guard<std::mutex> lock { m_lock };
        return m_duplicates;
      }

    private:
      // What counts as the same volume. sunLight is excluded: it is harvested per draw from constant buffers
      // refreshed at slightly different moments, so two frames' copies of one volume can differ by a hair.
      // Everything else is authored and bit-identical between frames. All seven plane rows and worldOffset
      // are compared regardless of type; unused rows are zero on both sides (default initialisers, and the
      // publisher value-initialises each volume).
      static bool sameVolume(const Volume& a, const Volume& b) {
        if (a.type != b.type || a.density != b.density || a.edgeBlur != b.edgeBlur)
          return false;
        for (uint32_t i = 0; i < 4u; ++i)
          if (a.colour[i] != b.colour[i])
            return false;
        for (uint32_t r = 0; r < 7u; ++r)
          for (uint32_t c = 0; c < 4u; ++c)
            if (a.planes[r][c] != b.planes[r][c])
              return false;
        for (uint32_t i = 0; i < 3u; ++i)
          if (a.worldOffset[i] != b.worldOffset[i])
            return false;
        return true;
      }

      Store() = default;
      Store(const Store&) = delete;
      Store& operator=(const Store&) = delete;

      mutable std::mutex m_lock;
      Volume m_volumes[kMaxFogVolumes] = {};
      uint32_t m_count = 0u;
      uint64_t m_frameId = ~uint64_t(0);
      std::shared_ptr<const Frame> m_renderFrame;
      uint32_t m_dropped = 0u;
      uint32_t m_duplicates = 0u;
    };

  }  // namespace kenshi_fog
}  // namespace dxvk
