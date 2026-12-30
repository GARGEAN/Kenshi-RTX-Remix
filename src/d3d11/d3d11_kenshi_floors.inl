// Included in d3d11_rtx.cpp, inside namespace dxvk. Which floors of which buildings the game hides.
//
// Every town of the loaded world has a table of its buildings. An entry holds the objects of each floor, what stands
// in or on the building included, and the floor chosen for it, 4 for all of them. An object is shown if its floor is
// not above that one (FUN_14092a3b0 in 1.0.68).
//
// Nothing is written and no game code is called. The OGRE functions used only return members.
namespace native_floors {
static constexpr uint32_t mostTowns = 512, mostBuildings = 32768, mostParts = 8192;
static const uint8_t* const* playerSlot = nullptr;
static bool kindsKnown = false; // whether to read what the buildings are

template<typename T> static T at(const uint8_t* object, size_t offset) { return *reinterpret_cast<const T*>(object + offset); }

// The first entry of a boost::unordered container. Each one starts with a pointer to the next.
static const uint8_t* first(const uint8_t* table) {
  if (!at<uint64_t>(table, 0x20)) return nullptr;
  const auto* buckets = at<const uint8_t* const*>(table, 0x38);
  return buckets ? buckets[at<uint64_t>(table, 0x18)] : nullptr;
}

struct Lists {
  kenshi_direct::Floors::Opened opened[256];
  std::array<float, 3> standing[mostParts];
  uint32_t openedCount, standingCount;
};

// What changes with the player's choice, and how many buildings it is about.
static bool look(uint32_t& choice, uint64_t& viewed) {
  __try {
    const uint8_t* player = *playerSlot;
    choice = player ? at<uint32_t>(player, 0x1e0) : 0;
    viewed = player ? at<uint64_t>(player, 0x1c0) : 0;
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

// No C++ unwinding objects in this SEH boundary.
static bool copy(Lists& out, const float* origin, bool objects) {
  __try {
    out.openedCount = out.standingCount = 0;
    const uint8_t* player = *playerSlot;
    const uint8_t* manager = *native_towns::managerSlot;
    if (!player || !manager) return true; // no world is loaded
    if (!at<uint64_t>(player, 0x1c0)) return true; // the player looks into no building
    uint32_t towns = 0, buildings = 0;
    for (const uint8_t* entry = first(manager + 0x180b8); entry; entry = at<const uint8_t*>(entry, 0)) {
      const uint8_t* town = at<const uint8_t*>(entry, 0x10);
      if (!town || ++towns > mostTowns) return false;
      for (const uint8_t* node = first(town + 0x258); node; node = at<const uint8_t*>(node, 0)) {
        if (++buildings > mostBuildings) return false;
        const uint8_t floor = node[0x78];
        const uint8_t* building = at<const uint8_t*>(node, 0x10);
        if (floor >= 3 || !building) continue; // the highest parts belong to floor 3
        if (out.openedCount == std::size(out.opened)) return false;
        auto& opened = out.opened[out.openedCount++];
        opened.floor = floor;
        for (int c = 0; c < 3; ++c) opened.position[c] = at<float>(building, 0x48 + 4 * c);
        for (int c = 0; c < 4; ++c) opened.rotation[c] = at<float>(building, 0xb0 + 4 * c);
        opened.destroyed = building[0x1a1] != 0;
        // An unfinished one looks different, it stays with the game.
        const uint8_t* record = kindsKnown && building[0x160] ? at<const uint8_t*>(building, 0x40) : nullptr;
        if (!record || !native_saves::text(record + 0x58, opened.record)) opened.record[0] = 0;
        if (!objects) continue;
        for (uint32_t hidden = floor + 1u; hidden < 4; ++hidden) {
          const auto* list = at<const void* const*>(node, 0x18 + 0x18 * hidden);
          const uint64_t count = at<uint64_t>(node, 0x20 + 0x18 * hidden);
          if (count > mostParts || (count && !list)) return false;
          for (uint64_t i = 0; i < count && out.standingCount < mostParts; ++i) {
            const void* place = list[i] ? native_lights::api.node(list[i]) : nullptr;
            if (!place) continue;
            auto& position = out.standing[out.standingCount++];
            native_lights::api.position(place, position.data());
            for (int c = 0; c < 3; ++c) position[c] += origin[c];
          }
        }
      }
    }
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

static bool initialize() {
  static bool attempted = false, ready = false;
  if (attempted) return ready;
  attempted = true;
  const auto* exe = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
  const auto* profile = kenshi_executable::identify(exe);
  if (!profile || !native_towns::managerSlot) return false;
  for (const auto& guard : profile->floorGuards)
    if (!kenshi_executable::matches(exe, guard.rva, guard.hex)) {
      Logger::warn("[kenshi-direct] unknown game code: hidden floors are told from what the game draws");
      return false;
    }
  playerSlot = reinterpret_cast<const uint8_t* const*>(exe + profile->player);
  kindsKnown = true;
  for (const auto& guard : profile->buildingGuards) kindsKnown &= kenshi_executable::matches(exe, guard.rva, guard.hex);
  if (!kindsKnown) Logger::warn("[kenshi-direct] unknown game code: rooms are only closed in buildings that are in the save");
  return ready = true;
}

// Once per frame, before its first draw is looked at. The game has chosen its floors by then. Null if they are not
// known. The same object as long as nothing changes.
static std::shared_ptr<const kenshi_direct::Floors> read(const float* origin) {
  static std::shared_ptr<const kenshi_direct::Floors> last;
  static uint32_t failures = 0, retry = 0;
  if (!initialize()) return nullptr;
  if (retry) { --retry; return nullptr; }
  // The viewed building can change without either the count or the floor changing.
  uint32_t choice; uint64_t viewed;
  if (last && last->opened.empty() && look(choice, viewed) && !viewed) return last;
  static const auto lists = std::make_unique<Lists>();
  if (!copy(*lists, origin, native_lights::initialize())) {
    // The table changed meanwhile, or it is not what it should be.
    if (++failures == 10) {
      Logger::warn("[kenshi-direct] the game's hidden floors cannot be read, they are told from what it draws");
      last = nullptr;
      retry = 60;
      failures = 0;
    }
    return last;
  }
  failures = 0;
  const auto& l = *lists;
  if (last && last->opened.size() == l.openedCount && last->standing.size() == l.standingCount
      && std::equal(last->opened.begin(), last->opened.end(), l.opened)
      && std::equal(last->standing.begin(), last->standing.end(), l.standing, [](const auto& a, const auto& b) {
           return std::abs(a[0] - b[0]) < .05f && std::abs(a[1] - b[1]) < .05f && std::abs(a[2] - b[2]) < .05f;
         })) return last;
  auto made = std::make_shared<kenshi_direct::Floors>();
  made->opened.assign(l.opened, l.opened + l.openedCount);
  made->standing.assign(l.standing, l.standing + l.standingCount);
  return last = std::move(made);
}
}
