#pragma once

#include "util_kenshi_telemetry.h"
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace dxvk::vram_census {
  // Non-owning registry. Constructors publish last; destructors remove first.
  // The mutex protects both pointer lifetime and counter reads. No GPU work,
  // COM references, or resource-content reads are introduced by the census.
  struct Native {
    const void* owner = nullptr;
    const void* backend = nullptr;
    uint64_t bytes = 0; // buffer logical bytes; image allocation bytes
    uint32_t usage = 0, bind = 0, cpu = 0, misc = 0;
    uint32_t publicRefs = 0, privateRefs = 0;
    bool image = false, local = false;
    void (*readCounts)(Native&) = nullptr;
  };
  struct Registry {
    std::mutex mutex;
    std::unordered_map<const void*, Native> resources;
    std::atomic<uint32_t> requested { 0 };
  };
  inline Registry& registry() {
    // Keep the mutex valid during late D3D teardown.
    static Registry* value = new Registry;
    return *value;
  }
  template<typename T>
  void add(T* owner, const void* backend, uint64_t bytes, bool image, bool local,
           uint32_t usage, uint32_t bind, uint32_t cpu, uint32_t misc) {
    if (!kenshi_telemetry::enabled()) return;
    Native n;
    n.owner = owner; n.backend = backend; n.bytes = bytes;
    n.image = image; n.local = local;
    n.usage = usage; n.bind = bind; n.cpu = cpu; n.misc = misc;
    n.readCounts = [](Native& row) {
      auto* object = static_cast<T*>(const_cast<void*>(row.owner));
      row.publicRefs = object->GetPublicRefCount();
      row.privateRefs = object->GetPrivateRefCount();
    };
    auto& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.resources[owner] = n;
  }
  inline void remove(const void* owner) {
    auto& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.resources.erase(owner);
  }
  inline std::vector<Native> snapshot() {
    auto& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    std::vector<Native> rows;
    rows.reserve(r.resources.size());
    for (const auto& entry : r.resources) {
      auto row = entry.second;
      row.readCounts(row);
      // A destructor may be waiting for the registry lock. Never classify it
      // as a live owner (ComObject marks deletion with this high bit).
      if (!(row.privateRefs & 0x80000000u)) rows.push_back(row);
    }
    return rows;
  }
}
