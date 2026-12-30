#pragma once
// Which part of the sky cube map to draw this frame. The part the camera looks
// at is drawn every frame. One whole face per frame in turn keeps the rest,
// which only reflections and bounce light see, a few frames old. All six faces
// would be 100 million pixels a frame at 4096 per side.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include "../../util/util_matrix.h"
#include "../../util/util_vector.h"

namespace dxvk::kenshi_sky {

  // Pixels [x0, x1) x [y0, y1). Empty when nothing of the face is needed.
  struct Rect {
    int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool empty() const { return x1 <= x0 || y1 <= y0; }
    bool full(int32_t side) const { return x0 <= 0 && y0 <= 0 && x1 >= side && y1 >= side; }
  };

  using Rects = std::array<Rect, 6>;

  inline Rects wholeFaces(int32_t side) {
    Rects r;
    r.fill({ 0, 0, side, side });
    return r;
  }

  // Both without the camera's position, which would cost precision far from the
  // world's centre: clipToWorld from the screen to directions, faceClip[f] from
  // directions to the clip space the sky is drawn into for face f.
  inline Rects visibleParts(const Matrix4& clipToWorld, const std::array<Matrix4, 6>& faceClip, int32_t side) {
    // Rays a little beyond the screen edges, for jitter and texture filtering.
    constexpr int rays = 24;
    constexpr float beyond = 1.06f;
    // The rays are up to a few degrees apart. One this close outside of a face
    // still counts for it, so that nothing between two rays is missed.
    constexpr float nearFace = 1.6f;
    constexpr int32_t pad = 16;

    std::array<std::array<float, 4>, 6> bounds;
    bounds.fill({ 2.f, 2.f, -2.f, -2.f });

    for (int j = 0; j <= rays; ++j) {
      for (int i = 0; i <= rays; ++i) {
        const Vector4 there = clipToWorld * Vector4((2.f * i / rays - 1.f) * beyond, (2.f * j / rays - 1.f) * beyond, .5f, 1.f);
        if (!std::isfinite(there.x + there.y + there.z + there.w) || std::abs(there.w) < 1e-20f) return wholeFaces(side);
        const Vector3 direction = there.xyz() / there.w;
        const float distance = length(direction);
        if (!(distance > 0.f)) return wholeFaces(side);
        const Vector3 at = direction * (1000.f / distance);
        for (size_t f = 0; f < 6; ++f) {
          const Vector4 clip = faceClip[f] * Vector4(at.x, at.y, at.z, 1.f);
          if (clip.w <= 0.f) continue;
          const float x = clip.x / clip.w, y = clip.y / clip.w;
          if (std::abs(x) > nearFace || std::abs(y) > nearFace) continue;
          auto& b = bounds[f];
          b = { std::min(b[0], x), std::min(b[1], y), std::max(b[2], x), std::max(b[3], y) };
        }
      }
    }

    Rects out;
    for (size_t f = 0; f < 6; ++f) {
      const auto& b = bounds[f];
      if (b[2] < b[0]) continue;
      // The faces are drawn with y pointing up.
      const auto pixel = [&](float v) { return (std::clamp(v, -1.f, 1.f) * .5f + .5f) * side; };
      Rect& r = out[f];
      r.x0 = std::max(0, int32_t(std::floor(pixel(b[0]))) - pad);
      r.x1 = std::min(side, int32_t(std::ceil(pixel(b[2]))) + pad);
      r.y0 = std::max(0, int32_t(std::floor(side - pixel(b[3]))) - pad);
      r.y1 = std::min(side, int32_t(std::ceil(side - pixel(b[1]))) + pad);
    }
    return out;
  }

  // Remembers what this frame draws; every sky object of a frame needs the same.
  class Plan {
  public:
    // makeParts is asked once per frame. Whole faces after a pause, for a new image, or when switched off.
    template <typename MakeParts>
    const Rects& frame(uint32_t frameId, int32_t side, bool everything, MakeParts&& makeParts) {
      if (m_valid && frameId == m_frame && side == m_side && !everything) return m_rects;
      const bool resume = m_valid && side == m_side && frameId - m_frame <= 30u && !everything;
      if (frameId != m_frame || !m_valid) m_turn = (m_turn + 1) % 6;
      m_rects = resume ? makeParts() : wholeFaces(side);
      m_rects[m_turn] = { 0, 0, side, side };
      m_frame = frameId;
      m_side = side;
      m_valid = true;
      return m_rects;
    }

  private:
    Rects m_rects;
    uint32_t m_frame = 0;
    int32_t m_side = 0;
    size_t m_turn = 0;
    bool m_valid = false;
  };

}
