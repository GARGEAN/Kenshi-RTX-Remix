#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace dxvk {
  // V854: pure placement rules, shared with the offline allocator tests.
  // A placement is valid only while the caller holds the memory-type lock.
  struct DxvkMemoryPlacement {
    size_t slice = std::numeric_limits<size_t>::max();
    uint64_t offset = 0, length = 0, holeBytes = 0, freeBytes = 0;
    bool legacyFits = false;
    explicit operator bool() const { return slice != std::numeric_limits<size_t>::max(); }
  };

  template<typename Slices>
  DxvkMemoryPlacement findMemoryPlacement(const Slices& slices,
      uint64_t size, uint64_t alignment, bool compareLegacy = false) {
    DxvkMemoryPlacement best;
    const auto max = std::numeric_limits<uint64_t>::max();
    if (!size || !alignment || (alignment & (alignment - 1)) || size > max - (alignment - 1))
      return best;
    const uint64_t mask = alignment - 1;
    const uint64_t length = (size + mask) & ~mask;
    size_t legacy = std::numeric_limits<size_t>::max();
    auto fits = [&](const auto& slice, uint64_t& start) {
      const uint64_t padding = (uint64_t(0) - slice.offset) & mask;
      if (slice.length > max - slice.offset || padding > slice.length
       || length > slice.length - padding) return false;
      start = slice.offset + padding;
      return true;
    };
    for (size_t i = 0; i < slices.size(); ++i) {
      const auto& slice = slices[i];
      best.freeBytes += slice.length;
      // The previous rule stopped at the first raw-size match, otherwise
      // selected the largest hole and only THEN checked alignment.
      if (compareLegacy && (legacy == std::numeric_limits<size_t>::max()
       || (slices[legacy].length != size
        && (slice.length == size || slice.length > slices[legacy].length)))) legacy = i;
      uint64_t start = 0;
      if (!fits(slice, start)) continue;
      if (!best || slice.length < best.holeBytes
       || (slice.length == best.holeBytes && start < best.offset)) {
        best.slice = i; best.offset = start; best.length = length;
        best.holeBytes = slice.length;
      }
    }
    if (compareLegacy && legacy != std::numeric_limits<size_t>::max()) {
      uint64_t unused = 0;
      best.legacyFits = fits(slices[legacy], unused);
    }
    return best;
  }

  inline bool preferMemoryChunk(const DxvkMemoryPlacement& candidate, bool candidateEmpty,
      const DxvkMemoryPlacement& current, bool currentEmpty) {
    if (!candidate) return false;
    if (!current) return true;
    // Leave empty/sparsely occupied blocks available to be released. Within
    // equally full blocks, preserve the largest holes for larger requests.
    if (candidateEmpty != currentEmpty) return !candidateEmpty;
    if (candidate.freeBytes != current.freeBytes) return candidate.freeBytes < current.freeBytes;
    return candidate.holeBytes < current.holeBytes;
  }
}
