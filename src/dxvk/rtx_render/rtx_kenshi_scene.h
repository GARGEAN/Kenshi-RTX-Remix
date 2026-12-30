#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "rtx_kenshi_world.h"

// Direct scene status for the menu and timing records.
namespace dxvk { class RtInstance; }
namespace dxvk::kenshi_scene {
  enum class Status { Off, Loading, Waiting, Ready, Failed };
  struct Counts {
    Status status = Status::Off;
    uint32_t vegetation = 0, rocks = 0, features = 0, buildings = 0; // object parts
    uint32_t grass = 0;                                              // patches
    uint32_t ground = 0, groundDropped = 0;                          // tiles
    bool hiding = false; // the game skips what is drawn here
    uint32_t batches = 0, sent = 0, tooSmall = 0, cut = 0;
    uint32_t dropped = 0, matched = 0, standIns = 0, hidden = 0, unseen = 0;
    // Buildings with hidden floors, those of them only its draws tell about, and matched draws of unknown meshes.
    uint32_t opened = 0, guessed = 0, unsure = 0;
    uint32_t live = 0; // Buildings that are in no file and come from the game's memory
    uint32_t alone = 0; // Matched draws of buildings that were finished since loading
    uint32_t cutouts = 0, bound = 0, missing = 0;
    uint32_t listed = 0, hiddenAreas = 0; // plants and rocks that have a place, and areas behind hills
    float pixels = 0.f, most = 0.f;
  };
  // The menu can draw while the worker prepares the next scene, so it only
  // ever reads one finished sample.
  inline thread_local Counts working;
  inline std::atomic<Counts> published { Counts {} };

  // Names the direct scene object at the centre of the screen, for the menu.
  inline std::mutex identifiedMutex;
  inline std::string identified;

  // The last measurement of GPU time per pass, for the menu.
  struct GpuReport {
    struct Row { std::string path, name; int depth; std::vector<float> ms; };
    std::vector<std::string> columns, notes;
    std::vector<Row> rows;
    std::string output;
    std::vector<std::string> objects; // the ones with a broken shape, and the widest
  };
  inline std::mutex gpuMutex;
  inline GpuReport gpuReport;
  inline std::string gpuProgress; // empty while nothing is measured
  // Moving meshes brought up to date and meshes built anew since the start, for the measurement.
  struct MeshWork { std::atomic<uint64_t> refits { 0 }, builds { 0 }, triangles { 0 }; };
  inline MeshWork meshWork;

  // True for instance lists made here. The point instancer leaves them whole.
  bool ownsTransforms(const void* transforms);
  // How the objects of such a list come into view and leave it. Null for any other list.
  struct Shaping {
    kenshi_world::Fade fade;
    kenshi_world::Fade::Slope now, before; // how high the grass stands, in this frame and the last
    bool gone = false;                     // all of it is below
    uint32_t opened = 0;                   // So many at the start belong to buildings with hidden floors
  };
  const Shaping* shaping(const void* transforms);

  // Which objects of such a list are drawn. Null for all of them.
  std::shared_ptr<const std::vector<uint32_t>> places(const void* transforms);

  // Which rays such a list is there for. Floors the game hides still keep light
  // out of the rooms below them, windows let it in.
  enum class SeenBy : uint8_t { All, Light, Camera };
  SeenBy seenBy(const void* transforms);

  // True for objects with a broken shape while the GPU measurement looks at
  // what the scene costs without them.
  bool leftOut(const RtInstance& instance);
}
