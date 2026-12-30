// Included in d3d11_rtx.cpp, inside namespace dxvk. Reads the game's list of
// towns, as its own scatter pass does. Nothing is written.
namespace native_towns {
static constexpr uint32_t limit = 8192;
static const uint8_t* const* managerSlot = nullptr;

// No C++ unwinding objects in this SEH boundary. The game can change the list
// meanwhile. Then this returns 0 and the next look decides.
static uint32_t copy(kenshi_world::LiveTown* out) {
  __try {
    const uint8_t* manager = *managerSlot;
    if (!manager) return 0;
    const uint32_t count = *reinterpret_cast<const uint32_t*>(manager + 0x58);
    const auto* list = *reinterpret_cast<const uint8_t* const* const*>(manager + 0x60);
    if (!list || !count || count > limit) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) {
      const uint8_t* town = list[i];
      if (!town) return 0;
      if (*reinterpret_cast<const int32_t*>(town + 0xd8) == 8) continue; // the game skips this kind too
      const float x = *reinterpret_cast<const float*>(town + 0x48), z = *reinterpret_cast<const float*>(town + 0x50);
      const float radius = *reinterpret_cast<const float*>(town + 0x384);
      if (!(x > -2e5f && x < 2e5f && z > -2e5f && z < 2e5f && radius >= 0.f && radius < 5e4f)) return 0;
      const uint8_t* faction = *reinterpret_cast<const uint8_t* const*>(town + 0x10);
      const bool player = faction && *reinterpret_cast<const void* const*>(faction + 0x250);
      out[n++] = { x, z, radius, player, town };
    }
    if (*managerSlot != manager || *reinterpret_cast<const uint32_t*>(manager + 0x58) != count
        || *reinterpret_cast<const uint8_t* const* const*>(manager + 0x60) != list) return 0;
    return n;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return 0;
  }
}

static void initialize() {
  static bool attempted = false;
  if (attempted) return;
  attempted = true;
  auto* exe = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
  const auto* profile = kenshi_executable::identify(exe);
  if (!profile || !kenshi_executable::matches(exe, profile->townTest.rva, profile->townTest.hex)) {
    Logger::warn("[kenshi-direct] unknown game version: player bases do not clear plants and rocks");
    return;
  }
  // mov rcx, [towns] in the game's own test
  int32_t offset;
  std::memcpy(&offset, exe + profile->townTest.rva + 25, sizeof(offset));
  managerSlot = reinterpret_cast<const uint8_t* const*>(exe + profile->townTest.rva + 29 + offset);
  kenshi_world::readTowns.store([](std::vector<kenshi_world::LiveTown>& out) {
    out.resize(limit);
    out.resize(copy(out.data()));
    return !out.empty();
  }, std::memory_order_release);
}
}
