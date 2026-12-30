#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>
#include <xmmintrin.h>

// Which plants and rocks of the direct scene need a place in the ray tracing
// scene at all. A hidden one still costs its place there: 64 bytes of instance,
// a surface, a material, and time in every step that goes over all of them.
//
// Objects are looked at by area. Two rules leave one out:
//   - It is out of view, small, and no shadow of it can reach the view. The culling shader hides the same.
//   - The ground hides all of it, and where its shadow falls, from the camera.
// Nothing within a distance the user sets is ever left out.
namespace dxvk::kenshi_world {
  constexpr float areaSize = 1152.f;
  constexpr int areaSide = 256;       // areas along the world
  constexpr float worldHalf = 147456.f;

  // Copies of one model in one area. They are neighbours in its list.
  struct Group {
    uint32_t key, first, count;
    std::array<float, 3> lower, upper; // of their places and middles
    float radius;                      // of the largest
    float top, tall;                   // the highest point of any, and the height of the tallest
  };
  using Groups = std::vector<Group>;
  // Everything of one family in one area.
  struct Area { uint32_t key; std::array<float, 3> lower, upper; float radius, top, tall; };
  // Boxes in the order four at a time are looked at.
  struct Boxes {
    std::array<std::vector<float>, 3> middle, half;
    std::vector<float> radius;
    size_t size() const { return radius.size(); }
    void add(const std::array<float, 3>& lower, const std::array<float, 3>& upper, float r) {
      for (int c = 0; c < 3; ++c) { middle[c].push_back(.5f * (lower[c] + upper[c])); half[c].push_back(.5f * (upper[c] - lower[c])); }
      radius.push_back(r);
    }
  };
  // The plants and rocks of a selection by area.
  struct Crowd {
    std::vector<Area> areas;
    Boxes areaBoxes, groupBoxes;
    std::vector<uint32_t> areaOf; // of every group
  };

  inline uint32_t areaAt(float v) { return uint32_t(std::clamp(int((v + worldHalf) / areaSize), 0, areaSide - 1)); }
  inline uint32_t areaKey(int family, float x, float z) { return uint32_t(family) << 16 | areaAt(z) << 8 | areaAt(x); }
  // The order of every list.
  inline bool placedBefore(float ax, float ay, float az, float bx, float by, float bz) {
    const uint32_t a = areaKey(0, ax, az), b = areaKey(0, bx, bz);
    if (a != b) return a < b;
    return ax != bx ? ax < bx : az != bz ? az < bz : ay < by;
  }

  // The lowest the ground gets in every cell of the world, as it is drawn: far
  // away with fewer points than the height map has, so peaks can be missing.
  struct Skyline {
    static constexpr float cell = 288.f;
    static constexpr int side = 1024, coarser = 3;
    static constexpr float unknown = -1.e9f;
    std::vector<float> lowest; // side * side
    std::array<std::vector<float>, coarser> highest; // of 2 x 2, 4 x 4 and 8 x 8 of those, to get past open country quickly
    void finish() {
      for (int level = 0; level < coarser; ++level) {
        const auto& finer = level ? highest[level - 1] : lowest;
        const size_t from = size_t(side) >> level, to = from / 2;
        highest[level].resize(to * to);
        for (size_t z = 0; z < to; ++z) for (size_t x = 0; x < to; ++x) {
          const float* p = &finer[2 * z * from + 2 * x];
          highest[level][z * to + x] = std::max({ p[0], p[1], p[from], p[from + 1] });
        }
      }
    }
    float ground(float x, float z) const {
      const float u = (x + worldHalf) * (1.f / cell), v = (z + worldHalf) * (1.f / cell);
      return u >= 0.f && v >= 0.f && u < float(side) && v < float(side) ? lowest[size_t(v) * side + size_t(u)] : unknown;
    }
    float block(int level, float x, float z) const {
      const float u = (x + worldHalf) * (1.f / cell), v = (z + worldHalf) * (1.f / cell);
      if (!(u >= 0.f && v >= 0.f && u < float(side) && v < float(side))) return unknown;
      return highest[level][(size_t(v) >> (level + 1)) * (size_t(side) >> (level + 1)) + (size_t(u) >> (level + 1))];
    }
  };

  struct SightView {
    std::array<float, 3> eye {};
    std::array<std::array<float, 4>, 4> planes {}; // sides of the view, pointing inwards
    float focal = 0.f;
    float offscreenPixels = 0.f, shadowReach = 0.f; // the same as in the culling shader
    std::array<float, 2> shadow {};                 // where the shadow of something one unit high ends, over x and z
    float shadowAround = 0.f;                       // the same where the direction is not known, by night
    float keep = 0.f;                               // nothing is left out up to here
    bool hills = false;
    bool operator==(const SightView& o) const {
      return eye == o.eye && planes == o.planes && focal == o.focal && offscreenPixels == o.offscreenPixels && shadowReach == o.shadowReach
        && shadow == o.shadow && shadowAround == o.shadowAround && keep == o.keep && hills == o.hills;
    }
  };

  class Sight {
  public:
    std::vector<uint8_t> wanted; // every group: whether its copies need a place
    std::vector<uint8_t> hidden; // every area: behind hills
    uint32_t hiddenAreas = 0, steps = 0, mostSteps = 30000;

    // Returns false if nothing can have changed.
    bool update(const std::shared_ptr<const Crowd>& of, const std::shared_ptr<const Skyline>& sky, const SightView& view) {
      const Crowd& crowd = *of;
      const bool same = of == m_crowd && sky == m_sky && view == m_view;
      if (same && m_remaining == 0) return false;
      const bool hills = view.hills && sky;
      bool changed = !same;
      steps = 0;
      if (!same) {
        m_crowd = of; m_sky = sky; m_view = view;
        look(crowd.groupBoxes, m_away, m_outside);
        m_inView.resize(crowd.groupBoxes.size());
        for (size_t i = 0; i < crowd.groupBoxes.size(); ++i) {
          const float radius = crowd.groupBoxes.radius[i], apart = m_away[i] - radius;
          m_inView[i] = uint8_t(uint8_t(!(view.offscreenPixels > 0.f)) | uint8_t(apart <= view.keep) | uint8_t(2.02f * radius * view.focal >= view.offscreenPixels * apart)
            | uint8_t(m_outside[i] <= view.shadowReach * radius + 2.f));
        }
        hidden.assign(crowd.areas.size(), 0);
        hiddenAreas = 0;
        m_remaining = 0;
      }
      if (hills) {
        if (m_states.empty()) m_states.resize(size_t(2) * areaSide * areaSide);
        const auto seen = [&](size_t i) { return m_outside[i] <= crowd.areas[i].radius && m_away[i] > view.keep; };
        if (!same) {
          // Hidden ones are checked again for every view, at the places that hid
          // them last. So nothing is ever hidden that could be seen.
          look(crowd.areaBoxes, m_away, m_outside);
          for (size_t i = 0; i < crowd.areas.size(); ++i) {
            if (!seen(i)) continue;
            State& state = m_states[crowd.areas[i].key];
            if (!state.hidden) continue;
            state.hidden = hidden[i] = covered(crowd.areas[i], state, false);
            hiddenAreas += hidden[i];
          }
          m_remaining = crowd.areas.size();
          if (m_next >= m_remaining) m_next = 0;
        }
        // The others in turn, a little per frame.
        while (m_remaining > 0 && steps < mostSteps) {
          const size_t i = m_next;
          m_next = m_next + 1 < crowd.areas.size() ? m_next + 1 : 0;
          --m_remaining;
          if (hidden[i] || !seen(i)) continue;
          State& state = m_states[crowd.areas[i].key];
          if (!covered(crowd.areas[i], state, true)) continue;
          state.hidden = hidden[i] = 1;
          ++hiddenAreas;
          changed = true;
        }
      }
      if (!changed) return false;
      wanted.resize(m_inView.size());
      for (size_t i = 0; i < wanted.size(); ++i) wanted[i] = m_inView[i] & uint8_t(!hidden[crowd.areaOf[i]]);
      return true;
    }

  private:
    static constexpr int mostLines = 16;
    static constexpr float between = 432.f; // two lines of sight, at the object. Less where the ground is that covers it
    struct State { std::array<uint16_t, mostLines> at {}; uint8_t hidden = 0; }; // where the ground covered each line, in units of 8

    // How far away the nearest point of each box is, and how far out of view all of it.
    void look(const Boxes& b, std::vector<float>& away, std::vector<float>& outside) const {
      const size_t count = b.size();
      away.resize(count);
      outside.resize(count);
      const auto& p = m_view.planes;
      const float *x = b.middle[0].data(), *y = b.middle[1].data(), *z = b.middle[2].data(), *hx = b.half[0].data(), *hy = b.half[1].data(), *hz = b.half[2].data();
      auto plane = [&](int k, size_t i) {
        return -(p[k][0] * x[i] + p[k][1] * y[i] + p[k][2] * z[i] + p[k][3]) - std::abs(p[k][0]) * hx[i] - std::abs(p[k][1]) * hy[i] - std::abs(p[k][2]) * hz[i];
      };
      size_t i = 0;
      const __m128 sign = _mm_set1_ps(-0.f), none = _mm_setzero_ps();
      for (; i + 4 <= count; i += 4) {
        const __m128 mx = _mm_loadu_ps(x + i), my = _mm_loadu_ps(y + i), mz = _mm_loadu_ps(z + i), sx = _mm_loadu_ps(hx + i), sy = _mm_loadu_ps(hy + i), sz = _mm_loadu_ps(hz + i);
        auto apart = [&](__m128 m, __m128 s, float e) { const __m128 d = _mm_max_ps(_mm_sub_ps(_mm_andnot_ps(sign, _mm_sub_ps(_mm_set1_ps(e), m)), s), none); return _mm_mul_ps(d, d); };
        _mm_storeu_ps(away.data() + i, _mm_sqrt_ps(_mm_add_ps(_mm_add_ps(apart(mx, sx, m_view.eye[0]), apart(my, sy, m_view.eye[1])), apart(mz, sz, m_view.eye[2]))));
        __m128 out = _mm_set1_ps(-1.e30f);
        for (int k = 0; k < 4; ++k) {
          const __m128 nx = _mm_set1_ps(p[k][0]), ny = _mm_set1_ps(p[k][1]), nz = _mm_set1_ps(p[k][2]);
          const __m128 at = _mm_add_ps(_mm_add_ps(_mm_mul_ps(nx, mx), _mm_mul_ps(ny, my)), _mm_add_ps(_mm_mul_ps(nz, mz), _mm_set1_ps(p[k][3])));
          const __m128 span = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_andnot_ps(sign, nx), sx), _mm_mul_ps(_mm_andnot_ps(sign, ny), sy)), _mm_mul_ps(_mm_andnot_ps(sign, nz), sz));
          out = _mm_max_ps(out, _mm_sub_ps(_mm_xor_ps(at, sign), span));
        }
        _mm_storeu_ps(outside.data() + i, out);
      }
      for (; i < count; ++i) {
        const float dx = std::max(std::abs(m_view.eye[0] - x[i]) - hx[i], 0.f), dy = std::max(std::abs(m_view.eye[1] - y[i]) - hy[i], 0.f), dz = std::max(std::abs(m_view.eye[2] - z[i]) - hz[i], 0.f);
        away[i] = std::sqrt(dx * dx + dy * dy + dz * dz);
        outside[i] = std::max({ plane(0, i), plane(1, i), plane(2, i), plane(3, i) });
      }
    }

    // Lines of sight past the top of everything in the area, side by side over
    // its width and that of its shadows. Each has to run below the ground
    // somewhere before it.
    bool covered(const Area& a, State& state, bool search) {
      const auto& e = m_view.eye;
      const float hx = .5f * (a.upper[0] - a.lower[0]), hz = .5f * (a.upper[2] - a.lower[2]);
      const float dx = .5f * (a.lower[0] + a.upper[0]) - e[0], dz = .5f * (a.lower[2] + a.upper[2]) - e[2];
      const float distance = std::sqrt(dx * dx + dz * dz);
      if (!(distance > 1.f)) return false;
      const float ux = dx / distance, uz = dz / distance, around = a.radius + m_view.shadowAround * a.tall;
      const float deep = std::abs(ux) * hx + std::abs(uz) * hz + around, wide = std::abs(uz) * hx + std::abs(ux) * hz + around;
      const float back = (m_view.shadow[0] * ux + m_view.shadow[1] * uz) * a.tall, aside = (m_view.shadow[1] * ux - m_view.shadow[0] * uz) * a.tall;
      const float first = distance - deep + std::min(back, 0.f), last = distance + deep + std::max(back, 0.f);
      if (!(first > .5f * m_view.keep) || !(first > 4.f * Skyline::cell)) return false;
      const float left = -wide + std::min(aside, 0.f), right = wide + std::max(aside, 0.f), most = std::max(-left, right);
      const float top = a.top - e[1], slope = top > 0.f ? top / first : top / std::sqrt(last * last + most * most);
      const int lines = int(std::ceil((right - left) / between)) + 1;
      if (lines > mostLines) return false;
      const float end = first - Skyline::cell;
      for (int k = 0; k < lines; ++k) {
        const float turn = (left + (right - left) * float(k) / float(lines - 1)) / first;
        const float scale = 1.f / std::sqrt(1.f + turn * turn), x = (ux - uz * turn) * scale, z = (uz + ux * turn) * scale;
        auto below = [&](float s) { return m_sky->ground(e[0] + x * s, e[2] + z * s) > e[1] + slope * s + 20.f + 2.f * s / m_view.focal; };
        const float known = float(state.at[k]) * 8.f;
        if (known > 0.f && known < end && below(known)) continue;
        // Often the same hill still does, a little to the side.
        bool found = false;
        for (int n = 2; known > 0.f && n < 18 && !found; ++n) {
          const float place = known + float(n & 1 ? n / 2 : -(n / 2)) * .5f * Skyline::cell;
          if (place < Skyline::cell || place >= end || !below(place)) continue;
          state.at[k] = uint16_t(std::min(place / 8.f, 65535.f));
          found = true;
        }
        if (found) continue;
        if (!search) return false;
        for (float s = Skyline::cell; s < end;) {
          ++steps;
          // Past country that is lower than the line all the way. This may miss a
          // corner of a third block, which only means that nothing is hidden.
          bool open = false;
          for (int level = Skyline::coarser - 1; level >= 0 && !open; --level) {
            const float ahead = s + Skyline::cell * float(1 << level), line = e[1] + slope * (slope > 0.f ? s : ahead);
            if (m_sky->block(level, e[0] + x * s, e[2] + z * s) > line || m_sky->block(level, e[0] + x * ahead, e[2] + z * ahead) > line) continue;
            s = ahead;
            open = true;
          }
          if (open) continue;
          const float place = std::floor(s / 8.f) * 8.f;
          if (below(place)) { state.at[k] = uint16_t(std::min(place / 8.f, 65535.f)); found = true; break; }
          s += .5f * Skyline::cell;
        }
        if (!found) return false;
      }
      return true;
    }

    std::vector<State> m_states; // by key, plants and rocks
    std::vector<float> m_away, m_outside;
    std::vector<uint8_t> m_inView; // or needed for its shadow or its size
    std::shared_ptr<const Crowd> m_crowd; // held, so that a new one is never at the same address
    std::shared_ptr<const Skyline> m_sky;
    SightView m_view {};
    size_t m_remaining = 0, m_next = 0;
  };
}
