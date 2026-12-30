#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

namespace dxvk {

// Metadata only. No image/view references and no GPU record changes.
class GameTextureRetention {
public:
  static constexpr uint32_t unusedFrames = 600;
  struct Slot {
    uint64_t key = 0;
    uint32_t lastUsed = 0;
    bool terrain = false;
  };

  void touch(uint32_t index, uint64_t key, uint32_t frame, bool terrain = false) {
    if (index >= slots.size()) slots.resize(size_t(index) + 1);
    auto& slot = slots[index];
    if (slot.key != key) slot = {};
    slot.key = key;
    slot.lastUsed = frame;
    slot.terrain |= terrain;
  }

  void keepAlive(uint32_t index, uint32_t frame) {
    if (index < slots.size()) slots[index].lastUsed = frame;
  }

  bool eligible(uint32_t index, uint64_t key, uint32_t frame) const {
    if (index >= slots.size()) return false;
    const auto& slot = slots[index];
    // The shared protection pass covers every material family, not only terrain.
    return slot.key != 0 && slot.key == key && frame >= slot.lastUsed
      && frame - slot.lastUsed > unusedFrames;
  }

  void forget(uint32_t index) { if (index < slots.size()) slots[index] = {}; }
  void clear() { slots.clear(); cursor = 0; released = 0; }

  std::vector<Slot> slots;
  uint32_t cursor = 0;
  uint64_t released = 0;
};

// Normal indices occupy float payload bits; do not convert them numerically.
template<typename Args, typename Fn>
void forEachKenshiTerrainTextureUse(const Args& args, Fn&& fn) {
  if (!args.set) return;
  const uint32_t layers[] = {args.layerTexture0, args.layerTexture1, args.layerTexture2,
                             args.layerTexture3, args.layerTexture4, args.layerTexture5};
  const float packed[] = {args.slopeMin.z, args.slopeMin.w, args.slopeMax.z};
  for (uint32_t i = 0; i < 6; ++i) {
    // The upper half is the stamp, not part of the index.
    const uint16_t stamp = uint16_t(layers[i] >> 16u);
    fn(layers[i] & 0xffffu, stamp);
    uint32_t normals;
    std::memcpy(&normals, &packed[i / 2], sizeof(normals));
    fn(i & 1u ? normals >> 16u : normals & 0xffffu, stamp);
  }
  fn(args.overlayTexture, uint16_t(0xffffu));
  if (args.blendMask) fn(args.blendTexture, uint16_t(0xffffu));
}

template<typename Args, typename Fn>
void forEachKenshiTerrainTexture(const Args& args, Fn&& fn) {
  forEachKenshiTerrainTextureUse(args, [&](uint32_t index, uint16_t) { fn(index); });
}

} // namespace dxvk
