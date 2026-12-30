#pragma once

#include <cmath>
#include <filesystem>
#include <memory>
#include <vector>

namespace dxvk::kenshi_world {
  // The lowest ground in every cell around the camera, to tell what hills hide from it.
  struct Hills {
    static constexpr float corner = -147456.f;  // of the world's height map
    static constexpr float cellSize = 72.f;     // four of its samples
    static constexpr int side = 256;            // cells: 18,432 units
    static constexpr float margin = 10.f;       // far ground is drawn coarser than the map
    int firstX = 0, firstZ = 0;
    std::vector<float> lowest;                  // side * side

    // Where the ground is not known, nothing is hidden.
    float ground(float x, float z) const {
      const float u = (x - corner) / cellSize - float(firstX), v = (z - corner) / cellSize - float(firstZ);
      return u >= 0.f && v >= 0.f && u < float(side) && v < float(side) ? lowest[size_t(v) * side + size_t(u)] : -1.e9f;
    }
    // A single place where the line runs below the lowest ground of its cell is enough.
    bool between(const float* eye, const float* point) const {
      const float d[3] = { point[0] - eye[0], point[1] - eye[1], point[2] - eye[2] };
      const float steps = std::ceil(std::sqrt(d[0] * d[0] + d[2] * d[2]) / (cellSize * .5f));
      if (!(steps >= 1.f) || !(steps <= 2048.f)) return false;
      for (float i = .5f; i < steps; i += 1.f) {
        const float t = i / steps;
        if (ground(eye[0] + d[0] * t, eye[2] + d[2] * t) > eye[1] + d[1] * t + margin) return true;
      }
      return false;
    }
  };
  // Reads the part of the game's height map around a place. Null if that fails.
  std::shared_ptr<const Hills> readHills(const std::filesystem::path& heightMap, float x, float z);
}
