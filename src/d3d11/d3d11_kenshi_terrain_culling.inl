// Included only by d3d11_kenshi_ogre_culling.cpp; shares its relay allocator.
namespace dxvk {
  namespace {
    using TerrainSelect = void (__fastcall *)(void*, const void*);
    using TerrainQuery = std::uint32_t (__fastcall *)(const void*, const float*, std::uint32_t);
    TerrainSelect s_terrainSelect = nullptr;
    TerrainQuery s_terrainQuery = nullptr;
    std::atomic<unsigned> s_terrainInstallState {0};
    std::atomic<float> s_terrainRadius {0};
    DWORD s_terrainThread = 0;
    struct TerrainScope {
      const void* wrapper = nullptr;
      float position[3] = {};
      double radiusSquared = 0;
      // V844: the sun-shadow check (V840) for terrain. Beyond the radius and within
      // the shadow distance, a rejected node is offered to the native classifier
      // again with its box swept along the sunlight.
      double shadowSquared = 0;
      float light[3] = {};
      float shadowCap = 0;
      float heightFactor = 0;  // V845
      std::uint64_t rescuedRange = 0, rescuedShadow = 0;
    };
    thread_local TerrainScope t_terrainScope;
    // A node's shadow is followed this far below its lowest point, in game units, so
    // a ridge still reaches the valley floor beside it.
    constexpr float kTerrainShadowMargin = 1000.0f;

    std::uint32_t __fastcall queryTerrain(const void* wrapper, const float* box, std::uint32_t mask) {
      const auto result = s_terrainQuery(wrapper, box, mask);
      auto& scope = t_terrainScope;
      if (scope.wrapper != wrapper || !scope.radiusSquared) return result;
      // Coverage is bounded by radius and the native loaded/LOD-selected tree,
      // not visit order or a rescue count that can truncate larger radii.
      // Never return 1: partially rescued parents must still distance-test children.
      if (kenshi_terrain_culling::rescue(box, scope.position, scope.radiusSquared, mask, result)) {
        ++scope.rescuedRange;
      return mask;
      }
      // V845: a node is shadow-checked only up to heightFactor x its own height, so
      // flat ground far away is not swept; tall ridges still reach the full distance.
      double shadowSquared = scope.shadowSquared;
      if (scope.heightFactor > 0.0f) {
        const double limit = double(scope.heightFactor) * (double(box[4]) - box[1]);
        shadowSquared = std::isfinite(limit) && limit > 0.0 ? std::min(shadowSquared, limit * limit) : 0.0;
      }
      if (shadowSquared > scope.radiusSquared
          && kenshi_terrain_culling::rescue(box, scope.position, shadowSquared, mask, result)) {
        // Private copy of the AxisAlignedBox (min, max, extent, cached-corners
        // pointer); the corners pointer is not ours to share. The native classifier
        // tests it against the ORIGINAL pass planes and inherited mask.
        alignas(16) std::uint8_t swept[48] = {};
        std::memcpy(swept, box, 40);
        std::memset(swept + 32, 0, 8);
        float* bounds = reinterpret_cast<float*>(swept);
        const float length = std::min(scope.shadowCap,
          (box[4] - box[1] + kTerrainShadowMargin) / -scope.light[1]);
        for (unsigned axis = 0; axis < 3; ++axis) {
          const float offset = scope.light[axis] * length;
          bounds[axis] = std::min(box[axis], box[axis] + offset);
          bounds[axis + 3] = std::max(box[axis + 3], box[axis + 3] + offset);
        }
        if (s_terrainQuery(wrapper, bounds, mask) != 0) {
          ++scope.rescuedShadow;
          return mask;
        }
      }
      return result;
    }

    void __fastcall selectTerrain(void* tree, const void* wrapper) {
      const float radius = s_terrainRadius.load(std::memory_order_relaxed);
      if (radius <= 0 || GetCurrentThreadId() != s_terrainThread) {
        s_terrainSelect(tree, wrapper);
        return;
      }
      const TerrainScope previous = t_terrainScope;
      t_terrainScope = {};
      // _notifyCurrentCamera itself distinguishes its ordinary camera from the
      // reflected pass using positive world Y. Read the adjusted wrapper space.
      if (!previous.wrapper && kenshi_terrain_culling::cameraPosition(wrapper, t_terrainScope.position)
          && t_terrainScope.position[1] > 0) {
        t_terrainScope.wrapper = wrapper;
        t_terrainScope.radiusSquared = double(radius) * radius;
        // V844: same sun and shadow distance as the object hook. Directions are
        // origin-independent, so the world-space sun applies in wrapper space.
        const float shadow = kenshi_culling::runtimeShadowDistance.load(std::memory_order_relaxed);
        if (shadow > radius && kenshi_culling::runtimeLightValid.load(std::memory_order_relaxed)) {
          for (unsigned axis = 0; axis < 3; ++axis)
            t_terrainScope.light[axis] = kenshi_culling::runtimeLight[axis].load(std::memory_order_relaxed);
          if (-t_terrainScope.light[1] >= kenshi_culling::kMinSunHeight) {
            t_terrainScope.shadowSquared = double(shadow) * shadow;
            t_terrainScope.shadowCap = shadow;
            t_terrainScope.heightFactor = kenshi_culling::runtimeShadowHeightFactor.load(std::memory_order_relaxed);
          }
        }
      }
      struct Restore { TerrainScope previous; ~Restore() { t_terrainScope = previous; } } restore {previous};
      s_terrainSelect(tree, wrapper);
      if (t_terrainScope.wrapper && kenshi_telemetry::enabled()) {
        static thread_local std::uint64_t traversals = 0, range = 0, shadowed = 0;
        range += t_terrainScope.rescuedRange;
        shadowed += t_terrainScope.rescuedShadow;
        if (++traversals % 600 == 0) {
          KENSHI_DIAGNOSTIC_INFO(str::format("[KenshiTerrainCulling V844] traversals=600 rescuedRange=", range,
            " rescuedShadow=", shadowed, " radius=", radius,
            " shadowDistance=", t_terrainScope.shadowCap, " heightFactor=", t_terrainScope.heightFactor,
            " sunValid=", t_terrainScope.shadowSquared > 0 ? 1u : 0u));
          range = shadowed = 0;
        }
      }
    }

    bool installTerrainCulling() {
      unsigned expected = 0;
      if (!s_terrainInstallState.compare_exchange_strong(expected, 1)) return expected == 2;
      auto* base = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(L"Plugin_Terrain_x64.dll"));
      if (!base) { s_terrainInstallState.store(0); return false; } // Retry after plugin load.
      const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
      const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
      const std::uint8_t selectBytes[16] = {0x48,0x89,0x54,0x24,0x10,0x48,0x89,0x4c,0x24,0x08,0x48,0x83,0xec,0x28,0x48,0x8b};
      const std::uint8_t queryBytes[16] = {0x44,0x89,0x44,0x24,0x18,0x48,0x89,0x54,0x24,0x10,0x48,0x89,0x4c,0x24,0x08,0x48};
      struct Patch { unsigned rva; const void* handler; std::uint8_t original[5]; DWORD protection; std::uint8_t replacement[5]; };
      Patch patches[] = {
        {0x12853, reinterpret_cast<const void*>(&selectTerrain), {0xe8,0xd8,0xf5,0xfe,0xff}, 0, {}},
        {0x398e, reinterpret_cast<const void*>(&queryTerrain), {0xe8,0xbd,0xe2,0x00,0x00}, 0, {}}
      };
      if (pe->Signature != IMAGE_NT_SIGNATURE || pe->FileHeader.TimeDateStamp != 0x65fb1113
          || pe->OptionalHeader.SizeOfImage != 0x56000
          || std::memcmp(base + 0x1e30, selectBytes, sizeof(selectBytes))
          || std::memcmp(base + 0x11c50, queryBytes, sizeof(queryBytes))
          || std::memcmp(base + patches[0].rva, patches[0].original, 5)
          || std::memcmp(base + patches[1].rva, patches[1].original, 5)) {
        s_terrainInstallState.store(3);
        Logger::warn("[KenshiTerrainCulling V687] unsupported/modified terrain plugin; no patches installed.");
        return false;
      }
      auto* relay = static_cast<std::uint8_t*>(allocateRelayNear(base + patches[0].rva));
      if (!relay) {
        s_terrainInstallState.store(3);
        Logger::warn("[KenshiTerrainCulling V687] relay allocation failed; native behavior retained.");
        return false;
      }
      for (unsigned i = 0; i < 2; ++i) {
        auto& p = patches[i];
        const auto displacement = reinterpret_cast<std::intptr_t>(relay + i * 16)
          - reinterpret_cast<std::intptr_t>(base + p.rva + 5);
        if (displacement < INT32_MIN || displacement > INT32_MAX) {
          VirtualFree(relay, 0, MEM_RELEASE); s_terrainInstallState.store(3); return false;
        }
        std::uint8_t code[14] = {0xff,0x25,0,0,0,0};
        std::memcpy(code + 6, &p.handler, sizeof(p.handler));
        std::memcpy(relay + i * 16, code, sizeof(code));
        p.replacement[0] = 0xe8;
        const auto relative = static_cast<std::int32_t>(displacement);
        std::memcpy(p.replacement + 1, &relative, sizeof(relative));
      }
      DWORD ignored;
      if (!VirtualProtect(relay, 64, PAGE_EXECUTE_READ, &ignored)) {
        VirtualFree(relay, 0, MEM_RELEASE); s_terrainInstallState.store(3); return false;
      }
      FlushInstructionCache(GetCurrentProcess(), relay, 64);
      for (unsigned i = 0; i < 2; ++i) {
        if (!VirtualProtect(base + patches[i].rva, 5, PAGE_EXECUTE_READWRITE, &patches[i].protection)) {
          for (unsigned j = i; j > 0; --j) VirtualProtect(base + patches[j-1].rva, 5, patches[j-1].protection, &ignored);
          VirtualFree(relay, 0, MEM_RELEASE); s_terrainInstallState.store(3);
          Logger::warn("[KenshiTerrainCulling V687] patch permissions failed; native behavior retained.");
          return false;
        }
      }
      s_terrainSelect = reinterpret_cast<TerrainSelect>(base + 0x1e30);
      s_terrainQuery = reinterpret_cast<TerrainQuery>(base + 0x11c50);
      s_terrainThread = GetCurrentThreadId();
      for (auto& p : patches) {
        std::memcpy(base + p.rva, p.replacement, 5);
        FlushInstructionCache(GetCurrentProcess(), base + p.rva, 5);
      }
      for (unsigned i = 2; i > 0; --i) VirtualProtect(base + patches[i-1].rva, 5, patches[i-1].protection, &ignored);
      s_terrainInstallState.store(2);
      KENSHI_DIAGNOSTIC_INFO("[KenshiTerrainCulling V687] bounded terrain installed; camera-wrapper world space; inherited plane masks; native LOD/loading retained.");
      return true;
    }
  }

  void RemixUpdateKenshiTerrainCulling(bool enabled, float radius) {
    installTerrainCulling();
    // All finite float radii square safely in the double-precision scope.
    const float value = enabled && std::isfinite(radius)
      ? std::max(radius, 100.0f) : 0.0f;
    if (s_terrainRadius.exchange(value, std::memory_order_relaxed) != value)
      KENSHI_DIAGNOSTIC_INFO(str::format("[KenshiTerrainCulling V687] live settings: enabled=", value > 0,
        " radius=", value, " installed=", s_terrainInstallState.load() == 2,
        " radiusCeiling=none nodeCountCutoff=none"));
  }
}
