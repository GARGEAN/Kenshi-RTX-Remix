#pragma once
#include "util_kenshi_terrain_audit.h"
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

// V822: CPU-only capture control. GPU resources belong to SceneManager's probe.
namespace dxvk::terrain_probe {
  constexpr uint32_t maxTiles = 32;
  constexpr uint64_t maxBytes = 32ull << 20;
  constexpr uint64_t maxStreamBytes = 2ull << 20;
  inline std::atomic<uint64_t> request {0};
  inline void arm(float u, float v) {
    static uint32_t serial = 0;
    if (!(u >= 0 && u < 1 && v >= 0 && v < 1)) {
      KENSHI_DIAGNOSTIC_INFO("[TerrainProbe V822] declined: cursor outside client area");
      return;
    }
    const uint64_t packed = (uint64_t(++serial) << 32)
      | (uint64_t(u * 65535.f) << 16) | uint64_t(v * 65535.f);
    request.store(packed, std::memory_order_release);
    KENSHI_DIAGNOSTIC_INFO(str::format("[TerrainProbe V822] armed ticket=", serial,
      " cursor=", u, ",", v, " tilesCap=32 gpuBytesCap=33554432"));
  }
  inline uint64_t span(uint32_t count, uint32_t stride, uint32_t width, uint64_t available) {
    if (!count || !width || stride < width) return 0;
    const uint64_t bytes = uint64_t(count - 1) * stride + width;
    return bytes <= available && bytes <= maxStreamBytes ? bytes : 0;
  }
  inline bool rayBox(const float* origin, const float* direction, const float* lo, const float* hi) {
    double nearT = 0, farT = 1e30;
    for (uint32_t i = 0; i < 3; ++i) {
      if (!std::isfinite(origin[i]) || !std::isfinite(direction[i])
          || !std::isfinite(lo[i]) || !std::isfinite(hi[i]) || lo[i] > hi[i]) return false;
      if (std::abs(direction[i]) < 1e-20f) {
        if (origin[i] < lo[i] || origin[i] > hi[i]) return false;
      } else {
        double a = (double(lo[i]) - origin[i]) / direction[i];
        double b = (double(hi[i]) - origin[i]) / direction[i];
        if (a > b) std::swap(a, b);
        nearT = std::max(nearT, a); farT = std::min(farT, b);
        if (nearT > farT) return false;
      }
    }
    return true;
  }
  struct Stream {
    uint32_t count = 0, stride = 0, width = 0, format = 0;
    uint64_t bytes = 0, offset = 0;
    std::vector<uint8_t> cpu;
  };
  template<typename Buffer>
  Stream describe(const Buffer& b, uint32_t count, bool positions) {
    Stream s;
    if (!b.defined()) return s;
    s.count = count; s.stride = b.stride();
    s.format = uint32_t(positions ? b.vertexFormat() : b.indexType());
    // Both supported terrain vertex layouts begin with float3; indices are u16/u32.
    s.width = positions ? (s.format == 106 || s.format == 109 ? 12u : 0u)
      : (s.format == 0 ? 2u : s.format == 1 ? 4u : 0u);
    const uint64_t relative = b.offsetFromSlice();
    s.offset = b.offset() + relative;
    if (relative <= b.length()) s.bytes = span(count, s.stride, s.width, b.length() - relative);
    return s;
  }
  struct Sample {
    uint32_t ticket = 0, frame = 0, draw = 0, topology = 0;
    float origin[3] {}, direction[3] {}, objectToWorld[16] {};
    Stream position, index;
  };
  inline thread_local std::shared_ptr<const Sample> current;
  struct Scope {
    explicit Scope(const std::shared_ptr<const Sample>& sample) { current = sample; }
    ~Scope() { current.reset(); }
  };
  struct Selection { uint64_t instance; uint32_t ticket, draw; };
  inline thread_local std::vector<Selection> selected;
  inline thread_local uint32_t selectedFrame = ~0u;
  inline bool active(uint32_t frame) { return frame == selectedFrame && !selected.empty(); }
  template<typename VkInstance>
  void route(uint32_t frame, uint64_t id, const VkInstance& vk, const char* path,
             bool unordered, uint32_t member) {
    if (!active(frame)) return;
    for (const auto& s : selected) if (s.instance == id) {
      KENSHI_DIAGNOSTIC_INFO(str::format("[TerrainProbe V822] route ticket=", s.ticket,
        " frame=", frame, " draw=", s.draw, " instance=", id, " path=", path,
        " unordered=", unordered, " member=", member, " blas=", vk.accelerationStructureReference,
        " custom=", uint32_t(vk.instanceCustomIndex), " mask=", uint32_t(vk.mask),
        " flags=", uint32_t(vk.flags), " sbt=", uint32_t(vk.instanceShaderBindingTableRecordOffset),
        " transform=", vk.transform.matrix[0][0], ",", vk.transform.matrix[0][1], ",", vk.transform.matrix[0][2], ",", vk.transform.matrix[0][3], ";",
        vk.transform.matrix[1][0], ",", vk.transform.matrix[1][1], ",", vk.transform.matrix[1][2], ",", vk.transform.matrix[1][3], ";",
        vk.transform.matrix[2][0], ",", vk.transform.matrix[2][1], ",", vk.transform.matrix[2][2], ",", vk.transform.matrix[2][3]));
    }
  }
}
