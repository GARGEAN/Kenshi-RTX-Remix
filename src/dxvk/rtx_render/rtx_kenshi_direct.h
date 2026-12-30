#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "rtx_kenshi_world.h"

// Shared by the D3D11 front end and the scene worker. The front end drops a
// native draw only while the worker already holds its replacement.
namespace dxvk::kenshi_direct {
  // Scattered objects and landmarks are the only users of these pairs.
  // Materials the generator leaves out have pairs that are not listed.
  namespace landscape {
    constexpr uint64_t plain = 0x66998e9860208b64ull, coloured = 0x0d75cd41a08f810cull;
    constexpr uint64_t triplanar = 0xade3be2aa6733729ull, triplanarColoured = 0x54b1c41d669d1ef7ull;
    constexpr uint64_t terrain = 0x73b3b77713d77c3dull;
    inline bool vertex(uint64_t vs) {
      return vs == plain || vs == coloured || vs == triplanar || vs == triplanarColoured || vs == terrain;
    }
    inline bool shader(uint64_t vs, uint64_t ps) {
      return (vs == plain && (ps == 0xa3e7314a4d42acfeull || ps == 0x8f3135b537310b14ull))
          || (vs == coloured && (ps == 0xc728a7cf86c528f5ull || ps == 0xd2d2c9ff36d2a07aull || ps == 0x8ab4ccbd83f88d0aull))
          || (vs == triplanar && ps == 0x451b746182090e57ull)
          || (vs == triplanarColoured && ps == 0x6294f5f19f099fa6ull)
          || (vs == terrain && ps == 0xd7b83ef35a52a64dull);
    }
  }

  // Finished building parts, drawn as instances with the ground dust layer.
  namespace structure {
    constexpr uint64_t coloured = 0xabef0687917a583eull, plain = 0x9e8a7c1b26899579ull;
    inline bool vertex(uint64_t vs) { return vs == coloured || vs == plain; }
    // The game makes instances of a building when it loads it. One finished since
    // then stays a set of single objects until the next loading. Scattered
    // objects use the same vertex shaders, with other pixel shaders.
    constexpr uint64_t colouredSingle = landscape::coloured, plainSingle = landscape::plain;
    inline bool single(uint64_t vs) { return vs == colouredSingle || vs == plainSingle; }
    inline bool shader(uint64_t vs, uint64_t ps) {
      return ((vs == coloured || vs == colouredSingle) && (ps == 0x4a16a5cf1879f3c4ull || ps == 0xd3632a114ba0d45eull))
          || ((vs == plain || vs == plainSingle) && (ps == 0xc8888c6a4f0df621ull || ps == 0x2ffef441049913eeull));
    }
    // One that is being built or taken down. Gives what its finished parts would use, 0 for anything else.
    inline uint64_t finished(uint64_t vs) {
      return vs == 0x510191da4601b725ull || vs == 0x4dc6b43cf94f4069ull ? plainSingle : vs == 0x7f65ef358b90e8a0ull ? colouredSingle : 0;
    }

    // The vertices of a native draw, null if the game's data is not at hand.
    struct Corners { const uint8_t* data = nullptr; uint32_t stride = 0, count = 0; };
    // Added to what Catalog::find gives for a draw whose vertices are not known.
    constexpr uint32_t unsure = 1u << 31;
    // The same for a draw that was no instance.
    constexpr uint32_t alone = 1u << 30;

    // Every part the worker can draw, searchable by native draw.
    struct Catalog {
      using Starts = std::vector<kenshi_world::Mesh::Start>;
      struct Entry { float x; uint32_t id; const float* pose; const Starts* starts; int alike[2] = { -1, -1 }; };
      const void* device = nullptr;
      std::shared_ptr<const kenshi_world::Structures> source;
      std::vector<uint32_t> first; // part number of each building's first part
      uint32_t parts = 0;
      float x = 0.f, z = 0.f, range = 0.f;
      std::array<std::unordered_map<uint32_t, std::vector<Entry>>, 2> meshes; // by index count: plain, coloured
      std::unordered_map<uint32_t, Starts> starts; // by model
      // Parts with one mesh and pose, lowest floor first. A draw does not tell
      // which of them it is, only how many of them were drawn does. Without its
      // vertices a draw can be any mesh with that index count, so there is a
      // second, larger set of groups for these.
      struct Alike { uint64_t kind; std::vector<uint32_t> parts; };
      std::vector<Alike> alike;

      template<typename GetMesh>
      void build(const std::shared_ptr<const kenshi_world::Structures>& structures, GetMesh&& getMesh) {
        source = structures;
        std::vector<const kenshi_world::Building::Part*> all;
        for (const auto& building : structures->buildings) {
          first.push_back(parts);
          for (const auto& part : building->parts) {
            // Null for a model that failed to load. The game keeps drawing it.
            // Moving parts stay native wherever the game has them loaded.
            const kenshi_world::Mesh* mesh = part.moving ? nullptr : getMesh(part.model);
            if (mesh) {
              // The game switches to reduced index lists with distance.
              auto& family = meshes[mesh->colours.empty() ? 0 : 1];
              for (const auto* counts : { &mesh->sections, &mesh->reduced })
                for (uint32_t count : *counts) {
                  auto& list = family[count];
                  if (list.empty() || list.back().id != parts)
                    list.push_back({ part.pose[9], parts, part.pose.data(), &starts.try_emplace(part.model, mesh->starts).first->second });
                }
            }
            all.push_back(&part);
            ++parts;
          }
        }
        for (auto& family : meshes)
          for (auto& list : family)
            std::sort(list.second.begin(), list.second.end(), [](const Entry& a, const Entry& b) { return a.x < b.x; });
        for (int blind = 0; blind < 2; ++blind)
         for (auto& family : meshes)
          for (auto& list : family)
            for (size_t i = 0; i < list.second.size(); ++i) {
              auto& entry = list.second[i];
              if (entry.alike[blind] >= 0) continue;
              Alike group { 0xcbf29ce484222325ull, { entry.id } };
              for (size_t j = i + 1; j < list.second.size() && list.second[j].x < entry.x + .1f; ++j)
                if (list.second[j].alike[blind] < 0 && samePose(entry.pose, list.second[j].pose) && (blind || sameMesh(*entry.starts, *list.second[j].starts))) {
                  list.second[j].alike[blind] = int(alike.size());
                  group.parts.push_back(list.second[j].id);
                }
              if (group.parts.size() < 2) continue;
              entry.alike[blind] = int(alike.size());
              std::sort(group.parts.begin(), group.parts.end(), [&](uint32_t a, uint32_t b) {
                return std::make_tuple(all[a]->floor, all[a]->model, a) < std::make_tuple(all[b]->floor, all[b]->model, b);
              });
              const auto mix = [&](uint32_t v) { group.kind = (group.kind ^ v) * 0x100000001b3ull; };
              mix(list.first * 2u + uint32_t(blind));
              for (uint32_t id : group.parts) mix(all[id]->model);
              alike.push_back(std::move(group));
            }
      }
      static bool samePose(const float* a, const float* b) {
        for (int k = 0; k < 12; ++k) if (std::abs(a[k] - b[k]) >= (k < 9 ? .0005f : .1f)) return false;
        return true;
      }
      // The insides of buildings share index counts and places with their outer
      // parts. Only the vertices tell them apart.
      static bool sameMesh(const Starts& a, const Starts& b) {
        for (const auto& s : a) for (const auto& t : b) if (!s.count || !t.count || s == t) return true;
        return a.empty() || b.empty();
      }
      static bool sameMesh(const Starts& starts, const Corners& drawn) {
        if (!drawn.data || starts.empty()) return true;
        for (const auto& s : starts) {
          if (!s.count) return true;
          if (drawn.count < s.count) continue;
          uint32_t i = 0;
          while (i < s.count && !std::memcmp(drawn.data + size_t(i) * drawn.stride, &s.at[i * 3], 12)) ++i;
          if (i == s.count) return true;
        }
        return false;
      }
      bool uses(uint32_t indices) const { return meshes[0].count(indices) || meshes[1].count(indices); }
      // The part, or `parts` plus the number of a group of parts that look alike.
      // Both sides compute poses in single precision, hence the tolerance.
      template<typename Matrix>
      int find(uint64_t vs, uint32_t indices, const Matrix& local, const std::array<float, 3>& origin, const Corners& drawn) const {
        if (!vertex(vs) && !single(vs)) return -1;
        const auto& family = meshes[vs == coloured || vs == colouredSingle ? 1 : 0];
        const auto it = family.find(indices);
        if (it == family.end()) return -1;
        const float at = local[3][0] + origin[0];
        auto e = std::lower_bound(it->second.begin(), it->second.end(), at - .1f, [](const Entry& a, float v) { return a.x < v; });
        for (; e != it->second.end() && e->x < at + .1f; ++e) {
          bool same = std::abs(local[3][1] + origin[1] - e->pose[10]) < .1f && std::abs(local[3][2] + origin[2] - e->pose[11]) < .1f;
          for (int j = 0; j < 9 && same; ++j) same = std::abs(local[j / 3][j % 3] - e->pose[j]) < .0005f;
          const int alike = e->alike[drawn.data ? 0 : 1];
          if (same && sameMesh(*e->starts, drawn)) return alike < 0 ? int(e->id) : int(parts) + alike;
        }
        return -1;
      }
      // The game shows one simple mesh for a whole town outside its loaded
      // zones. It is redundant once the town's buildings are supplied.
      bool covers(float px, float pz) const {
        constexpr float town = 2500.f;
        const float dx = px - x, dz = pz - z, reach = range - town;
        if (!(reach > 0.f) || dx * dx + dz * dz > reach * reach) return false;
        for (const auto& b : source->buildings) {
          const float bx = b->position[0] - px, bz = b->position[2] - pz;
          if (bx * bx + bz * bz < town * town) return true;
        }
        return false;
      }
    };
  }

  // Published by the scene worker, read by the front end at each frame start.
  struct Supply {
    const void* device = nullptr;
    std::shared_ptr<const structure::Catalog> structures; // may be null
    std::shared_ptr<const kenshi_world::Coverage> coverage;
    bool grass = false, ground = false;
  };
  inline std::shared_ptr<const Supply> available;
  inline std::atomic<float> eyeX { 0.f }, eyeZ { 0.f }; // a frame or two old

  // For the menu. The place of the camera is only known in known versions of the game.
  inline std::atomic<bool> unknownGame { false };

  constexpr uint64_t grassVertex = 0x14def5ed9060220aull;
  // Detailed and simple ground. Blood on the ground uses them as well.
  inline bool groundVertex(uint64_t vs) { return vs == 0xdf5c7e0b230c7f2eull || vs == 0x3a2f0355b844fbf6ull; }

  // What the game may skip in its next frame. The culling hook reads this on
  // the game's threads and answers "not visible" in its private copy of the
  // list, so no game data changes and null restores everything at once.
  struct Hidden {
    std::shared_ptr<const kenshi_world::Coverage> coverage;
    bool grass = false, scatter = false;
  };
  inline std::shared_ptr<const Hidden> hidden;

  // The floors the game hides, read from its own list.
  struct Floors {
    struct Opened {
      std::array<float, 3> position; // of the building, in the world
      int floor;                     // the highest one that is shown
      // What stands there: its record in the game's data, empty if not known. Plain
      // data, it is filled where nothing may need unwinding.
      std::array<float, 4> rotation; // w, x, y, z
      bool destroyed;
      char record[256];
      bool operator==(const Opened& o) const {
        return position == o.position && floor == o.floor && rotation == o.rotation && destroyed == o.destroyed && !std::strcmp(record, o.record);
      }
    };
    std::vector<Opened> opened;                  // buildings with something hidden
    std::vector<std::array<float, 3>> standing;  // where the hidden objects are, other buildings on a roof included
  };

  struct Frame {
    bool requested = false;
    int profileRadius = -1;
    const void* device = nullptr;
    std::shared_ptr<const Supply> supply; // null: the native draws were kept
    bool interiorClip = false;            // a building interior is open
    uint32_t dropped = 0, standIns = 0;
    uint32_t ground = 0;                  // ground draws that were not needed
    bool cameraOnly = false;              // for the current draw
    bool otherMesh = false;               // The same, it only looks like a supplied part
    bool world = false;                   // the game drew its world this frame
    bool hiding = false;                  // it skipped what was supplied
    bool scatterShown = false;            // though not the scattered objects
    std::vector<uint32_t> matched;        // parts the game drew this frame, see Catalog::find
    std::vector<uint32_t> unfinished;     // parts it drew as being built or taken down
    std::shared_ptr<const Floors> floors; // null if they cannot be read
    std::vector<kenshi_world::RockDraw> rocks; // sampled now and then
    uint32_t sample = 0;
    // The wind where the camera is, direction times speed, and the game's
    // clock in seconds. It stands still while the game is paused.
    float wind[2] = {};
    double clock = 0.;
    bool windKnown = false; // at least once
    float around = 0.f;     // The game sends buildings this near even out of view

    const structure::Catalog* structures() const { return supply ? supply->structures.get() : nullptr; }
    void begin(bool enabled, const void* owner, bool hide) {
      requested = enabled;
      device = owner;
      dropped = standIns = ground = 0;
      cameraOnly = false;
      interiorClip = world = false;
      matched.clear();
      unfinished.clear();
      floors.reset();
      rocks.clear();
      ++sample;
      supply = enabled ? std::atomic_load(&available) : nullptr;
      if (supply && supply->device != owner) supply.reset();
      // This frame was culled before its first draw, with the previous value.
      const auto before = std::atomic_load(&hidden);
      hiding = before != nullptr;
      scatterShown = !before || !before->scatter;
      // The hook already culled this frame. Hand the family back on the next one.
      const auto next = supply;
      if (before && supply && (!supply->coverage || (before->grass && !supply->grass))) {
        auto held = std::make_shared<Supply>(*supply);
        if (!held->coverage) held->coverage = before->coverage;
        held->grass |= before->grass;
        supply = std::move(held);
      }
      if (!next || !hide || !next->coverage) {
        if (before) std::atomic_store(&hidden, std::shared_ptr<const Hidden>());
        return;
      }
      // Let the scattered objects through now and then, to see which ground
      // map the game gives its rocks.
      const bool scatter = sample % 256 != 0;
      if (!before || before->coverage != next->coverage || before->grass != next->grass || before->scatter != scatter)
        std::atomic_store(&hidden, std::make_shared<const Hidden>(Hidden { next->coverage, next->grass, scatter }));
    }
  };
  inline thread_local Frame front, worker;
}
