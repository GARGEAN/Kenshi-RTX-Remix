// Included in d3d11_rtx.cpp, inside namespace dxvk. Kenshi's own list of its lights.
//
// The game keeps every light of the loaded world in one list and walks it in its deferred lighting pass
// (FUN_1402d8540 in 1.0.68), right after drawing the full-screen sun quad. This reads the same list at that quad,
// so on the same thread and in the same state, and applies the game's own rules except its view test.
//
// Nothing is written and no game code is called. The OGRE functions used only return members.
namespace native_lights {
static constexpr uint32_t limit = 8192;

struct Api {
  bool (__fastcall* visible)(const void*) = nullptr;
  float (__fastcall* power)(const void*) = nullptr;
  const float* (__fastcall* custom)(const void*, uint16_t) = nullptr;
  const void* (__fastcall* node)(const void*) = nullptr;
  void (__fastcall* position)(const void* node, float*) = nullptr;
  void (__fastcall* direction)(const void*, float*) = nullptr;
  uint32_t (__fastcall* type)(const void*) = nullptr;
  const float* (__fastcall* colour)(const void*) = nullptr;
  float (__fastcall* range)(const void*) = nullptr;
  float (__fastcall* constant)(const void*) = nullptr;
  float (__fastcall* linear)(const void*) = nullptr;
  float (__fastcall* quadratic)(const void*) = nullptr;
  const float* (__fastcall* inner)(const void*) = nullptr;
  const float* (__fastcall* outer)(const void*) = nullptr;
  float (__fastcall* falloff)(const void*) = nullptr;
};
static Api api;
static const uint8_t* const* registrySlot = nullptr;
static const uint8_t* const* skySlot = nullptr;

struct Raw {
  const void* light;
  float position[3], direction[3], colour[3], falloff[4], cone[3]; // cone: cos inner / 2, cos outer / 2, exponent
  float power;     // Ogre::Light::getPowerScale
  float nightOnly; // above 0: the game shows it at night only
  uint32_t type;   // 0 point, 2 spot
  uint32_t effect; // 0 none, 1 pulse, 2 flicker, 3 shimmer
  bool visible;
};
struct Sky { float time, sunrise, sunset, powerFactor; double clock; };

// No C++ unwinding objects in this SEH boundary. Returns the number of lights, or -1.
static int32_t copy(Raw* out, Sky& sky) {
  __try {
    const uint8_t* registry = *registrySlot;
    const uint8_t* clock = *skySlot;
    if (!registry || !clock || !registry[0x5c]) return 0; // the game draws no lights then
    sky.time = *reinterpret_cast<const float*>(clock + 0x84);
    sky.sunrise = *reinterpret_cast<const float*>(clock + 0xb0);
    sky.sunset = *reinterpret_cast<const float*>(clock + 0xb4);
    sky.clock = *reinterpret_cast<const double*>(clock + 0xa0);
    sky.powerFactor = *reinterpret_cast<const float*>(registry + 0x60);
    const auto* list = *reinterpret_cast<const void* const* const*>(registry + 0xb0);
    const uint64_t count = *reinterpret_cast<const uint64_t*>(registry + 0xb8);
    if (count > limit || (count && !list)) return -1;
    for (uint32_t i = 0; i < uint32_t(count); ++i) {
      Raw& r = out[i];
      const void* light = list[i];
      if (!light) return -1;
      r.light = light;
      r.type = 1;
      r.visible = api.visible(light);
      r.power = api.power(light);
      const float* custom = api.custom(light, 0);
      r.nightOnly = custom[0];
      r.effect = uint32_t(int32_t(custom[2]));
      // Hidden with its power still set: a room that is not shown, or a building under construction.
      const void* node = r.visible || r.power <= 0.f ? api.node(light) : nullptr;
      if (!node) continue;
      const uint32_t type = api.type(light);
      if (type != 0 && type != 2) continue;
      api.position(node, r.position);
      std::memcpy(r.colour, api.colour(light), sizeof(r.colour));
      r.falloff[0] = api.constant(light);
      r.falloff[1] = api.linear(light);
      r.falloff[2] = api.quadratic(light);
      r.falloff[3] = api.range(light);
      if (type == 2) {
        api.direction(light, r.direction);
        r.cone[0] = std::cos(*api.inner(light) * .5f);
        r.cone[1] = std::cos(*api.outer(light) * .5f);
        r.cone[2] = api.falloff(light);
      }
      r.type = type;
    }
    return int32_t(count);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return -1;
  }
}

static bool initialize() {
  static bool attempted = false, ready = false;
  if (attempted) return ready;
  attempted = true;
  auto* exe = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
  auto* ogre = reinterpret_cast<const uint8_t*>(GetModuleHandleW(L"OgreMain_x64.dll"));
  const auto* p = kenshi_executable::identify(exe);
  const auto known = [&](const kenshi_executable::Guard& guard) { return kenshi_executable::matches(exe, guard.rva, guard.hex); };
  if (!p || !ogre || !known(p->lightRegistry) || !known(p->lightSky) || !known(p->lightAdd) || !known(p->daylight))
    return false;
  const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(ogre + reinterpret_cast<const IMAGE_DOS_HEADER*>(ogre)->e_lfanew);
  if (pe->Signature != IMAGE_NT_SIGNATURE || pe->FileHeader.TimeDateStamp != 0x5ca5f929 || pe->OptionalHeader.SizeOfImage != 0x9c9000)
    return false;

  bool found = true;
  const auto get = [&](auto& function, const char* name) {
    function = reinterpret_cast<std::decay_t<decltype(function)>>(GetProcAddress(HMODULE(ogre), name));
    found &= function != nullptr;
  };
  get(api.visible, "?getVisible@MovableObject@Ogre@@QEBA_NXZ");
  get(api.power, "?getPowerScale@Light@Ogre@@QEBAMXZ");
  get(api.custom, "?getCustomParameter@Light@Ogre@@QEBAAEBVVector4@2@G@Z");
  get(api.node, "?getParentSceneNode@MovableObject@Ogre@@QEBAPEAVSceneNode@2@XZ");
  get(api.position, "?_getDerivedPosition@Node@Ogre@@QEBA?AVVector3@2@XZ");
  get(api.direction, "?getDerivedDirection@Light@Ogre@@QEBA?AVVector3@2@XZ");
  get(api.type, "?getType@Light@Ogre@@QEBA?AW4LightTypes@12@XZ");
  get(api.colour, "?getDiffuseColour@Light@Ogre@@QEBAAEBVColourValue@2@XZ");
  get(api.range, "?getAttenuationRange@Light@Ogre@@QEBAMXZ");
  get(api.constant, "?getAttenuationConstant@Light@Ogre@@QEBAMXZ");
  get(api.linear, "?getAttenuationLinear@Light@Ogre@@QEBAMXZ");
  get(api.quadratic, "?getAttenuationQuadric@Light@Ogre@@QEBAMXZ");
  get(api.inner, "?getSpotlightInnerAngle@Light@Ogre@@QEBAAEBVRadian@2@XZ");
  get(api.outer, "?getSpotlightOuterAngle@Light@Ogre@@QEBAAEBVRadian@2@XZ");
  get(api.falloff, "?getSpotlightFalloff@Light@Ogre@@QEBAMXZ");
  if (!found) return false;

  // mov rcx, [global]
  const auto slot = [&](uint32_t rva) {
    int32_t offset;
    std::memcpy(&offset, exe + rva + 3, sizeof(offset));
    return reinterpret_cast<const uint8_t* const*>(exe + rva + 7 + offset);
  };
  registrySlot = slot(p->lightRegistry.rva);
  skySlot = slot(p->lightSky.rva);
  return ready = true;
}

// The wind of the region the camera is in and the game's clock in seconds, from the same sky object. The game sets
// the wind every frame (FUN_1409dc4e0 through FUN_14066cc60) and turns its windmills by it.
static bool copyWind(float* wind, double& seconds) {
  __try {
    const uint8_t* sky = *skySlot;
    if (!sky) return false;
    wind[0] = *reinterpret_cast<const float*>(sky + 0x40);
    wind[1] = *reinterpret_cast<const float*>(sky + 0x44);
    seconds = *reinterpret_cast<const double*>(sky + 0xa0) * 60.0;
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
static bool readWind(float* wind, double& seconds) {
  if (!initialize()) return false;
  static const auto* exe = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
  static const auto* p = kenshi_executable::identify(exe);
  static const bool known = p && kenshi_executable::matches(exe, p->windSetter.rva, p->windSetter.hex);
  static uint32_t failures = 0, retry = 0;
  if (!known) return false;
  if (retry) { --retry; return false; }
  if (!copyWind(wind, seconds)) {
    if (++failures == 10) { retry = 60; failures = 0; }
    return false;
  }
  failures = 0;
  return std::isfinite(wind[0]) && std::isfinite(wind[1]) && std::isfinite(seconds)
    && std::abs(wind[0]) < 1e4f && std::abs(wind[1]) < 1e4f;
}

// One light as Remix takes it, from the values the game's light shader gets. Used for the list and for the drawn
// volumes. LightUtils::calculateRadiance normalises Diffuse to its peak, so only the hue survives there. Intensity
// is proportional to Range^2, and matching Kenshi's curve at a fixed fraction of the radius gives intensity ~ power
// * radius^2, hence sqrt(power) in Range. Kenshi's falloff is 1 at the light and exactly 0 at the radius; its triple
// is (1, 0, 0) everywhere and copied as it is.
static Dx11LightDesc describe(bool spot, const float* position, const float* direction, const float* colour,
                              const float* falloff, const float* cone, float power) {
  float range = falloff[3];
  if (KenshiOptions::kenshiLightUsePower())
    range *= std::sqrt(std::max(power, 0.0f));
  range *= std::sqrt(std::max(KenshiOptions::kenshiLightIntensityScale(), 0.0f));
  Dx11LightDesc light;
  if (spot) {
    // Kenshi: pow(saturate(a - spot.y) / (spot.x - spot.y), spot.z), so x and y are the cosines of the inner and
    // outer half-angles. Remix recomputes them from the full angles. Its Falloff is the spot's Focus: the exponent.
    const float inner = std::min(1.0f, std::max(-1.0f, cone[0]));
    const float outer = std::min(1.0f, std::max(-1.0f, cone[1]));
    light = Dx11LightStateApi::makeSpot(position[0], position[1], position[2], direction[0], direction[1], direction[2],
      colour[0], colour[1], colour[2], 2.0f * std::acos(inner), 2.0f * std::acos(std::min(outer, inner)), range);
    light.Falloff = cone[2];
  } else {
    light = Dx11LightStateApi::makePoint(position[0], position[1], position[2], colour[0], colour[1], colour[2], range);
  }
  light.Attenuation0 = falloff[0];
  light.Attenuation1 = falloff[1];
  light.Attenuation2 = falloff[2];
  light.KenshiCullRadius = falloff[3];
  light.KenshiPower = power;
  return light;
}

// What one light did so far. Needed for the by-day options only.
struct Memory {
  uint64_t kind = 0;        // another light at the same address starts over
  float power = 0.f;        // when it was last on
  float place[3] = {};      // independent of the moving coordinate origin
  float travelled = 0.f;
  bool offAtNight = false;
  uint32_t seen = 0;
};
struct Shown { float position[3], radius, power; };

static std::vector<Raw> raw;
static std::unordered_map<const void*, Memory> memory;
static std::vector<Shown> shown;       // every light that is on, for the comparison
static uint32_t readFrame = ~0u, activeFrame = ~0u;
static bool active = false, disagrees = false, compareFrame = false;
static uint32_t frames = 0, failures = 0, badFrames = 0, comparedNow = 0, matchedNow = 0;

// The game's daylight: 0 at night, 1 by day, a five-minute ramp at either end (FUN_14066cb50).
static float daylight(const Sky& s) {
  constexpr float ramp = 1.f / 12.f;
  if (s.time > s.sunset || s.time < s.sunrise) return 0.f;
  return std::min(1.f, std::min(s.time - s.sunrise, s.sunset - s.time) / ramp);
}

static bool sameColour(const float* colour, uint8_t r, uint8_t g, uint8_t b) {
  return std::lround(colour[0] * 255.f) == r && std::lround(colour[1] * 255.f) == g && std::lround(colour[2] * 255.f) == b;
}

// Once per game frame, at the full-screen quad of the lighting pass. Returns true when Remix must take `out` as the
// complete set of Kenshi's lights: `active` says whether it is one, or the empty set that ends the list's use.
static bool gather(uint32_t frame, const float* origin, std::vector<Dx11LightDesc>& out) {
  namespace status = kenshi_light_list;
  if (readFrame == frame) return false;
  readFrame = frame;

  // The comparison of the previous frame decides first.
  if (compareFrame && comparedNow) {
    status::compared.store(comparedNow, std::memory_order_relaxed);
    status::matched.store(matchedNow, std::memory_order_relaxed);
    badFrames = matchedNow < comparedNow ? badFrames + 1 : 0;
    if (badFrames >= 30 && !disagrees) {
      disagrees = true;
      Logger::warn(str::format("[kenshi-lights] the game draws lights its list does not have (", comparedNow - matchedNow,
        " of ", comparedNow, "): lights come from the drawn volumes"));
    }
  }
  comparedNow = matchedNow = 0;
  compareFrame = false;

  const auto stop = [&](status::State state) {
    status::state.store(state, std::memory_order_relaxed);
    const bool was = active;
    active = false;
    shown.clear();
    return was; // an empty set, once
  };
  if (!KenshiOptions::kenshiLightDrive() || !KenshiOptions::kenshiLightList()) {
    disagrees = false;
    badFrames = 0;
    return stop(status::Off);
  }
  if (!initialize()) return stop(status::UnknownGame);
  static uint32_t retry = 0;
  if (retry) { --retry; return stop(status::ReadFailed); }
  if (disagrees) return stop(status::Disagrees);

  if (raw.empty()) raw.resize(limit);
  Sky sky {};
  const int32_t count = copy(raw.data(), sky);
  if (count < 0) {
    if (++failures == 10) {
      retry = 60;
      failures = 0;
      Logger::warn("[kenshi-lights] the game's light list could not be read: lights come from the drawn volumes");
    }
    return stop(status::ReadFailed);
  }

  failures = 0;
  const bool fires = KenshiOptions::kenshiLightFiresByDay(), lamps = KenshiOptions::kenshiLightLampsByDay();
  const float day = daylight(sky);
  float sinceSunset = sky.time - sky.sunset;
  if (sinceSunset < 0.f) sinceSunset += 24.f;
  // Buildings switch their lights some time after sunset, not at it.
  const bool night = (sky.time <= sky.sunrise || sky.time >= sky.sunset) && sinceSunset > 1.f;
  const float t = float(sky.clock * 60.0);
  uint32_t lit = 0, byDay = 0;
  shown.clear();
  for (int32_t i = 0; i < count; ++i) {
    const Raw& r = raw[i];
    if (r.type == 1 || !(r.falloff[3] > 0.f) || !(std::max(r.colour[0], std::max(r.colour[1], r.colour[2])) > 0.f)
     || !std::isfinite(r.position[0] + r.position[1] + r.position[2] + r.power))
      continue;

    const struct { uint32_t type, effect; float colour[3], radius; } identity =
      { r.type, r.effect, { r.colour[0], r.colour[1], r.colour[2] }, r.falloff[3] };
    const uint64_t kind = XXH3_64bits(&identity, sizeof(identity));
    bool on = r.visible && r.power > 0.f, extra = false;
    float power = r.power;

    if (r.nightOnly > 0.f) {
      Memory& m = memory[r.light];
      const float place[3] = { r.position[0] + origin[0], r.position[1] + origin[1], r.position[2] + origin[2] };
      if (m.kind != kind) {
        m = {};
        m.kind = kind;
        std::memcpy(m.place, place, sizeof(place));
      }
      m.seen = frame;
      if (r.power > 0.f) m.power = r.power;
      if (night) m.offAtNight = r.power <= 0.f;
      const float step = std::sqrt((place[0] - m.place[0]) * (place[0] - m.place[0])
        + (place[1] - m.place[1]) * (place[1] - m.place[1]) + (place[2] - m.place[2]) * (place[2] - m.place[2]));
      if (step < 100.f) m.travelled = std::min(m.travelled + step, 1000.f); // more is a new origin or a teleport
      std::memcpy(m.place, place, sizeof(place));

      // Outdoor lights that burn or shimmer are fires; the storm effects with the same setting are not night-only.
      // A worn lamp has the game's lantern light, or it has been carried around (lanterns from mods).
      const bool fire = r.effect == 2 || r.effect == 3;
      const bool lamp = r.effect == 0 && r.type == 0
        && ((sameColour(r.colour, 0xF5, 0xF5, 0x9C) && r.falloff[3] == 300.f) || m.travelled > 20.f);
      const bool keep = (fire && fires) || (lamp && lamps);
      if (day > .1f) {
        extra = on && keep;
        on = extra;
      }
      // Torch posts belong to a building class that also sets its lights' power to exactly 0 by day. A torch that
      // is hidden or unfinished keeps its power, and one that was out last night stays out.
      if (!on && fires && r.effect == 2 && r.power <= 0.f && !night && !m.offAtNight) {
        on = extra = true;
        power = m.power > 0.f ? m.power : r.falloff[3] == 70.f ? .4f : r.falloff[3] == 150.f ? .7f : .5f;
      }
    }
    if (!on) continue;

    power *= sky.powerFactor;
    if (r.effect == 1) power *= .5f + .5f * std::sin(4.f * t);
    else if (r.effect == 3) power *= .95f + .05f * std::sin(30.f * t) * std::sin(17.f * t);
    if (!(power > 0.f)) continue;
    ++lit;
    byDay += extra;
    shown.push_back({ { r.position[0], r.position[1], r.position[2] }, r.falloff[3], power });

    out.push_back(describe(r.type == 2, r.position, r.direction, r.colour, r.falloff, r.cone, power));
    // The game's light object is the light's identity, so a lamp that moves stays the same light.
    out.back().KenshiId = XXH3_64bits_withSeed(&r.light, sizeof(r.light), kind) | 1ull;
  }

  if ((++frames & 1023u) == 0u)
    for (auto it = memory.begin(); it != memory.end();)
      it = frame - it->second.seen > 600u ? memory.erase(it) : std::next(it);

  status::listed.store(uint32_t(count), std::memory_order_relaxed);
  status::lit.store(lit, std::memory_order_relaxed);
  status::byDay.store(byDay, std::memory_order_relaxed);
  status::state.store(status::Active, std::memory_order_relaxed);
  active = true;
  activeFrame = frame;
  // Compared with the volumes the game draws: every frame at first and in doubt, then now and then.
  compareFrame = frames < 600u || badFrames || (frames & 15u) == 0u;
  return true;
}

// A light volume the game draws in this frame. Every one of them must be on the list.
static void compare(const float* position, float radius, float power) {
  ++comparedNow;
  for (const Shown& s : shown) {
    const float dx = s.position[0] - position[0], dy = s.position[1] - position[1], dz = s.position[2] - position[2];
    if (dx * dx + dy * dy + dz * dz < 1.f && std::abs(s.radius - radius) <= .01f * radius
     && std::abs(s.power - power) <= .02f * std::abs(power) + .001f) {
      ++matchedNow;
      return;
    }
  }
}
}
