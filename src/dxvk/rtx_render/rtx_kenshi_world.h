#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../util/util_matrix.h"
#include "rtx_omm_cache.h"
#include "rtx_kenshi_sight.h"

// Kenshi's static world, rebuilt from the installed game files and active mods. CPU only and
// independent of the renderer, so it can be tested offline. One background thread owns all
// file access. Nothing here changes the running game's memory; it only reads the list of
// towns and the folders of the loaded save.
namespace dxvk::kenshi_world {
  // A PNG or other picture file as RGBA. False if it cannot be read.
  bool decodePicture(const std::filesystem::path& path, std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height);

  constexpr float zoneSize = 4608.f;
  constexpr int zoneCount = 64, regionZones = 8, regionCount = 8;
  constexpr float regionSize = zoneSize * regionZones;
  inline float zoneCorner(int index) { return float(index - 32) * zoneSize; }

  enum Family : uint8_t { Vegetation, Rocks, Features, Buildings, Grass, Ground, FamilyCount };
  // FCS MapFeatureMode, shared by scattered meshes and landmarks.
  // The ground itself is added at the end.
  enum class Mode : uint8_t { Object, Triplanar, Terrain, Dual, Foliage, DualTriplanar, Emissive, Ground };

  // A town of the running game. The game scatters nothing around towns, and
  // only it knows the player's bases and what world events did to the others.
  struct LiveTown {
    float x, z, radius; // of the cleared area
    bool player;        // resources stay within a player's base
    const void* id;
    bool operator==(const LiveTown& o) const { return x == o.x && z == o.z && radius == o.radius && player == o.player; }
  };
  // Set once the game's version is known. Returns false if there is no list.
  inline std::atomic<bool (*)(std::vector<LiveTown>&)> readTowns { nullptr };

  // Where the running game keeps the state of its zones: those it wrote since the save was
  // loaded or made, and that save. Empty if there is none.
  struct SaveFolders { std::string working, loaded; bool busy = false; /* a save is being written */ };
  // Set once the game's version is known. Returns false if they are changing just now.
  inline std::atomic<bool (*)(SaveFolders&)> readSave { nullptr };

  // A building the player looks into, as the running game has it in memory.
  struct LiveBuilding {
    std::string record; // its id in the game's data
    std::array<float, 3> position {};
    std::array<float, 4> rotation {}; // w, x, y, z
    bool destroyed = false;
    bool operator==(const LiveBuilding& o) const { return record == o.record && position == o.position && rotation == o.rotation && destroyed == o.destroyed; }
  };

  struct Vertex { float position[3], normal[3], uv[2]; };
  static_assert(sizeof(Vertex) == 32);
  struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<uint32_t> colours; // OGRE packed ARGB, empty if absent
    std::vector<uint32_t> sections; // index count of each native draw
    std::vector<uint32_t> reduced;  // the same for its distant detail levels
    std::array<float, 3> lower {}, upper {};
    float diameter = 0.f;
    uint64_t format = 0; // of the first native vertex buffer
    // Where the first vertices of each section are, in the order of the
    // native buffer. Meshes share index counts and places, but not these.
    struct Start {
      uint32_t count = 0; // 0 if they are not at the start of the first buffer
      std::array<float, 48> at {};
      bool operator==(const Start& o) const { return count == o.count && at == o.at; }
    };
    std::vector<Start> starts;
  };

  struct Model {
    std::shared_ptr<const Mesh> mesh;
    // Cutouts: which triangles look alike, for their opacity micromaps. Finding
    // out takes a microsecond per triangle, too long for the render thread.
    std::shared_ptr<const ommcache::Layout> opacity;
    std::string diffuse, normal, metal, diffuse2, normal2, metal2; // existing files
    float gloss = 0.f, tile[2] = { 1.f, 1.f };
    uint8_t threshold = 0;
    bool twoSided = false;
    Mode mode = Mode::Object;
    Family family = Vegetation;
    int16_t biome = -1, region = -1; // terrain and ground
    // Ground: other biomes on this tile, each weighted by one channel of the
    // blend map, from alpha to red. The first biome gets what they leave.
    std::array<int16_t, 3> neighbours { -1, -1, -1 };
    uint8_t channels = 0;
    bool fineMaps = false;
    uint32_t dust = 0; // ground colour of the biome with 0xff alpha
    std::string name;      // in the game's data
    int8_t farClass = -1;  // scattered objects: how far the game shows them
    int8_t level = 0;      // grass: each one halves the blades
    uint32_t kind = 0;     // the same for the trunk and the leaves of a plant, and in every biome
    float whole = 1.f;     // size of all parts of the object together, relative to this mesh
    // Building parts: solid window panes, and the black shells that stand in
    // for a room while its inside is not shown. Inner ones are the floor or the
    // walls of a room.
    bool pane = false, dark = false, inner = false;
    bool webs = false; // They hang in the rooms of hive huts
  };

  // Rotation and scale rows, then world position. Row vectors, as in Remix.
  struct Placement {
    uint32_t model;
    float size;
    std::array<float, 12> pose;
  };
  struct Cell {
    int x = 0, z = 0;
    bool nativeScatter = false, nativeFeature = false;
    uint32_t count() const { size_t n = 0; for (const auto& list : items) n += list.size(); return uint32_t(n); }
    std::array<std::vector<Placement>, FamilyCount> items; // largest first
  };

  struct Biome {
    std::array<std::string, 6> layers, normals; // base slope cliff grass dirt road
    std::array<std::array<float, 2>, 6> scales {};
    std::array<float, 2> slopeMin {}, slopeMax {}, slopeBlend {}, warp {};
    std::array<float, 4> overlayMult {}, fade {};
    float brightness = 1.f;
  };

  // A placed building, assembled from its parts. Interiors, furniture and
  // unfinished buildings are left to the native capture.
  struct Building {
    struct Part {
      uint32_t model;
      float radius;  // scaled, half the diagonal
      bool distant;  // the game draws it at any range
      bool moving;   // door, rotor or turret. Shown at rest while the game does not draw it
      std::array<float, 12> pose;
      std::array<float, 3> centre;
      int joint = -1; // see below
      int floor = 0;  // The game hides the floors above the chosen one. 0 to 3
    };
    // A part that turns by itself, or that hangs on one. The game's
    // record gives the speed, the wind and time of the moment do the rest.
    struct Joint {
      enum Kind { Fixed = 0, Steady = 1, Blades = 3, Vane = 4 }; // numbers of the game's "rotation function"
      int parent = -1; // another joint, or the building itself
      int kind = Fixed, axis = 2;
      float slow = 0.f, fast = 0.f, windLow = 0.f, windHigh = 0.f; // radians per second
      float start = 0.f, factor = 1.f, scale = 1.f;
      std::array<float, 3> offset {};
      std::array<float, 12> frame {}; // what it hangs in, without a parent
      float speed(float wind) const {
        if (kind == Steady) return fast;
        if (kind != Blades || !(wind >= windLow)) return 0.f;
        return wind >= windHigh ? fast : slow + (fast - slow) * (wind - windLow) / (windHigh - windLow);
      }
    };
    // Where such a part is. `turned` gives how far a joint has turned, x and z
    // the direction the wind blows to, with length 1.
    template <typename Turned>
    std::array<float, 12> turn(int index, float x, float z, Turned&& turned) const {
      const Joint& j = joints[index];
      const std::array<float, 12> in = j.parent >= 0 ? turn(j.parent, x, z, turned) : j.frame;
      float own[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
      if (j.kind == Joint::Vane) { // its z axis turns against the wind
        float a = x * in[0] + z * in[2], b = x * in[6] + z * in[8];
        const float l = std::sqrt(a * a + b * b);
        if (l > 1e-6f) {
          a /= l; b /= l;
          own[0][0] = -b; own[0][2] = a;
          own[2][0] = -a; own[2][2] = -b;
        }
      } else if (j.kind != Joint::Fixed) {
        const float angle = turned(j), c = std::cos(angle), s = std::sin(angle);
        const int u = (j.axis + 1) % 3, v = (j.axis + 2) % 3;
        own[u][u] = c; own[u][v] = s;
        own[v][u] = -s; own[v][v] = c;
      }
      std::array<float, 12> out {};
      for (int c = 0; c < 3; ++c) {
        out[9 + c] = in[9 + c];
        for (int k = 0; k < 3; ++k) {
          out[9 + c] += j.offset[k] * in[k * 3 + c];
          for (int r = 0; r < 3; ++r) out[r * 3 + c] += own[r][k] * j.scale * in[k * 3 + c];
        }
      }
      return out;
    }
    int zone = 0;
    std::array<float, 3> position {};
    float size = 0.f;
    const void* kind = nullptr; // Its record in the game's data, to tell one from another
    std::vector<Part> parts;
    std::vector<Joint> joints;
  };
  struct Structures { std::vector<std::shared_ptr<const Building>> buildings; };

  struct View {
    float x = 0.f, z = 0.f, y = 0.f; // height matters for the ground's detail only
    std::array<float, FamilyCount> range {};
    float focal = 0.f;  // output pixels covered by one unit at distance one
    float height = 0.f; // output pixels from top to bottom. The game sizes its ground by it
    float pixels = 1.f; // smaller objects are left out
    bool least = false; // but nothing that the game's own settings would show. Ranges are raised to those
    uint32_t budget = 0; // object parts. Raises the size limit when exceeded
    float slack = 0.f;  // the camera is at most this far from here
    float shape = 1.f;  // how much further than in the game the ground keeps its detail
    bool operator==(const View& o) const {
      return x == o.x && z == o.z && y == o.y && range == o.range && focal == o.focal && height == o.height
        && pixels == o.pixels && least == o.least && budget == o.budget && slack == o.slack && shape == o.shape;
    }
  };

  // One of the game's draws of scattered rocks: all rocks of a 2,304 unit
  // page that share a material, and the region whose ground map it uses.
  struct RockDraw {
    int pageX, pageZ, region;
    uint32_t indices;
  };

  // Which of the game's own objects need not be drawn at all, because they are
  // complete here. The rest has materials the renderer leaves to the game.
  struct Coverage {
    static constexpr float cellSize = 1152.f;
    static constexpr int cells = 256; // per side
    std::vector<uint64_t> landmarks;  // sorted nameKey of meshes
    std::vector<uint8_t> scatter;     // per cell: everything scattered on it is drawn here
    static uint64_t nameKey(const char* name, size_t size) {
      uint64_t h = 0xcbf29ce484222325ull;
      for (size_t i = 0; i < size; ++i) h = (h ^ uint8_t(name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 32 : name[i])) * 0x100000001b3ull;
      return h;
    }
    bool landmark(const char* name, size_t size) const {
      return std::binary_search(landmarks.begin(), landmarks.end(), nameKey(name, size));
    }
    // For a box in world units.
    bool scattered(float x0, float z0, float x1, float z1) const {
      if (scatter.empty() || !(x0 <= x1) || !(z0 <= z1) || !(x1 - x0 < 20000.f) || !(z1 - z0 < 20000.f)) return false;
      auto cell = [](float v) { return int(std::floor(v / cellSize)) + cells / 2; };
      if (cell(x0) < 0 || cell(z0) < 0 || cell(x1) >= cells || cell(z1) >= cells) return false;
      for (int z = cell(z0); z <= cell(z1); ++z)
        for (int x = cell(x0); x <= cell(x1); ++x)
          if (!scatter[size_t(z) * cells + x]) return false;
      return true;
    }
  };

  // Everything to draw for one view, grouped by model. Lists that did not
  // change keep their identity, so the renderer can keep what it built.
  using Transforms = std::vector<Matrix4>;
  // How a batch leaves the view without popping. Scattered objects shrink
  // to nothing where they are left out, grass sinks into the ground.
  struct Fade {
    static constexpr float never = 1.e30f;
    // Scattered objects: the pixels this mesh covers when it is gone, first
    // beyond and then within the distance up to which the game shows it.
    float limit = 0.f, ownLimit = 0.f, own = 0.f, range = 0.f;
    // Grass: rises between these two distances from the camera, where the next
    // finer level sinks, sinks for the next coarser one, and ends. Tall is its
    // highest blade, low the shortest as a part of that, bare what of a blade
    // has next to nothing on it, from the tip. The rest is the middle of the
    // patch and half its side.
    float tall = 0.f, low = 1.f, bare = 0.f, x = 0.f, z = 0.f, half = 0.f;
    std::array<float, 2> rise { -2.f, -1.f }, sink { never, 2.f * never }, end { never, 2.f * never };
    // How much of the grass is to be seen at this distance.
    float up(float distance) const {
      auto to = [&](const std::array<float, 2>& band) { return std::clamp((distance - band[0]) / (band[1] - band[0]), 0.f, 1.f); };
      return to(rise) * (1.f - to(sink)) * (1.f - to(end));
    }
    // What is still to be seen of blades of all heights from low to 1 that have
    // sunk by this part of the way on which they disappear.
    float seen(float sunk) const {
      const float l = std::min(low, .95f), all = (1.f - l * l * l) / 3.f;
      return std::max(sunk < l ? 1.f - sunk * .5f * (1.f - l * l) / all : (1.f / 3.f - sunk * (.5f - sunk * sunk / 6.f)) / all, 0.f);
    }
    // How high they have to stand for that, 1 on the ground and 0 below it.
    // Grass is thick at the foot: it is gone long before the tips are.
    float raised(float wanted) const {
      if (wanted >= 1.f) return 1.f;
      float a = 0.f, b = 1.f;
      for (int i = 0; i < 9 && wanted > 0.f; ++i) { const float middle = .5f * (a + b); (seen(middle) > wanted ? a : b) = middle; }
      return 1.f - (1.f - bare) * b;
    }
    // That height over the whole patch, as a slope: in the middle, and more per
    // unit of x and z. Exact at its near and its far edge, so neighbours meet.
    struct Slope {
      float up = 1.f, x = 0.f, z = 0.f;
      float highest(float half) const { return up + half * (std::abs(x) + std::abs(z)); }
    };
    Slope slope(float eyeX, float eyeZ) const {
      const float dx = x - eyeX, dz = z - eyeZ, distance = std::sqrt(dx * dx + dz * dz);
      if (!(distance > 1.f)) return { raised(up(distance)) };
      const float reach = half * (std::abs(dx) + std::abs(dz)) / distance;
      const float a = up(std::max(distance - reach, 0.f)), b = up(distance), c = up(distance + reach);
      if (!(a + b + c > 0.f)) return { 0.f };
      const float near_ = raised(a), far_ = raised(c), rate = (far_ - near_) / (2.f * std::max(reach, 1.f) * distance);
      // The curve lies above the straight line. Follow it in the middle, as far
      // as that does not lift the higher end visibly off the ground. Two levels
      // that change places then cover as much as one.
      const float middle = .5f * (near_ + far_), above = std::clamp(raised(b) - middle, 0.f, std::max(1.f + (1.f - bare) / 6.f - std::max(near_, far_), 0.f));
      return { middle + above, rate * dx, rate * dz };
    }
    // Of a scattered object. The same as in point_instancer_culling.comp.slang.
    float scale(float pixels, float distance) const {
      if (!(limit > 0.f)) return 1.f;
      const float t = own > 0.f ? std::clamp((distance - .85f * own) / (.15f * own), 0.f, 1.f) : 1.f;
      return std::clamp((pixels / (ownLimit + (limit - ownLimit) * t) - 1.f) * 2.f, 0.f, 1.f) * std::clamp((range - distance) / (.05f * range), 0.f, 1.f);
    }
  };
  struct Batch {
    uint32_t model;
    std::shared_ptr<const Transforms> transforms;
    Fade fade;
    // Plants and rocks: the list by area, and where the groups start in Crowd.
    std::shared_ptr<const Groups> groups;
    uint32_t firstGroup = 0;
  };
  struct Selection {
    View view;
    std::vector<Batch> batches;
    std::shared_ptr<const Crowd> crowd;     // see Sight
    std::shared_ptr<const Skyline> skyline; // null while the ground has holes
    // Keeps its identity, and that of each building, until something changes.
    std::shared_ptr<const Structures> structures;
    std::shared_ptr<const Coverage> coverage; // keeps its identity too
    std::array<uint32_t, FamilyCount> parts {};
    uint32_t tooSmall = 0;
    float pixels = 0.f;   // size limit in effect
    float most = 0.f;     // the highest one, of the kinds of which there are very many
    uint32_t cut = 0;     // number of those
    float complete = 0.f; // every zone up to this distance was available
    bool ground = false;  // the ground has no holes
    bool nativeGrass = false;
    float grassCoarser = 1.f; // how much larger blades are on screen where they give way to a coarser level, for the triangles
    bool grassPending = false; // some grass is not grown yet
    uint32_t live = 0;         // Buildings that no file has, see World::open
  };

  // What a hidden part of a building is replaced with for light, in its own coordinates.
  struct Cover { uint32_t part; std::shared_ptr<const Mesh> mesh; };
  std::vector<Cover> makeCover(const Building& building, int above, const std::function<const Model*(uint32_t)>& model);

  class World {
  public:
    enum class State { Loading, Ready, Failed };
    struct Stats { uint32_t cells, models, placements, zonesPending, buildings; float loadMs, zoneMs, selectMs, buildingMs; };

    World(std::filesystem::path game, std::filesystem::path cache);
    ~World();
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    State state() const { return m_state.load(std::memory_order_acquire); }
    std::string error() const;
    // Latest camera and ranges. Cheap to call every frame.
    void request(const View& view);
    // Which ground map a rock uses depends on the game session. Models change
    // when these draws show a different one than assumed.
    void report(const std::vector<RockDraw>& draws);
    // The buildings the player looks into now. Those that no file has, or has
    // otherwise, are made from this. Cheap to call while nothing changes.
    void open(std::vector<LiveBuilding> now, bool reset = false);
    // Latest finished selection, or null. May lag behind the request.
    std::shared_ptr<const Selection> selection() const;
    std::shared_ptr<const Model> model(uint32_t index) const;
    std::shared_ptr<const Biome> biome(int index) const;
    // Reduced copies of the regional tint and layer maps, and full ones for the
    // ground nearby. Empty until written.
    struct RegionMaps { std::string colour, overlay, fineColour, fineOverlay; };
    RegionMaps regionMaps(int region) const;
    // Where neighbouring biomes blend, for the whole map.
    std::string blendMap() const;
    Stats stats() const;
    // Distance up to which the game draws small building parts, from its settings.
    float smallPartRange() const { return m_smallPartRange.load(std::memory_order_relaxed); }
    // The same for scattered objects, 0 if not known.
    float scatterRange(int farClass) const {
      const float range = m_foliageRange.load(std::memory_order_relaxed);
      return farClass == 1 ? range * 1000.f : farClass == 2 ? range * 8000.f : 0.f;
    }

    struct Impl; // implementation and offline tests
  private:
    void run();
    std::unique_ptr<Impl> m_impl;
    mutable std::mutex m_mutex;
    std::condition_variable m_wake;
    std::atomic<State> m_state { State::Loading };
    std::atomic<float> m_smallPartRange { 1000.f };
    std::atomic<float> m_foliageRange { 0.f };
    std::string m_error;
    View m_view;
    uint64_t m_viewSerial = 0;
    bool m_stop = false;
    std::vector<RockDraw> m_rockDraws;
    std::vector<LiveBuilding> m_open;
    bool m_openChanged = false, m_resetBuildings = false;
    std::shared_ptr<const Selection> m_selection;
    std::vector<std::shared_ptr<const Model>> m_models;
    std::vector<std::shared_ptr<const Biome>> m_biomes;
    std::array<RegionMaps, regionCount * regionCount> m_regions;
    std::string m_blendMap;
    Stats m_stats {};
    std::thread m_thread;
  };
}
