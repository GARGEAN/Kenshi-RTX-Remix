#pragma once
#include <cstdint>
#include <string>
#include <vector>

// GPU time of every named pass, for a measurement asked for in the menu.
// Costs one test per pass while nothing is measured.
namespace dxvk {
  class DxvkContext;
}
namespace dxvk::gpu_breakdown {
  struct Pass {
    const char* name;
    int parent;       // index, or -1
    double ms = 0.;   // per frame, passes within it included
    double calls = 0.;
  };
  struct Result {
    uint32_t frames = 0;
    double frameMs = 0.; // from one frame to the next
    std::vector<Pass> passes; // parents first
  };

  // True on the thread that records the frame, while a frame is measured.
  inline thread_local bool active = false;
  int begin(DxvkContext& ctx, const char* name);
  void end(DxvkContext& ctx, int pass);

  // Once per frame, outside of any pass. Collects finished frames.
  void frame(DxvkContext& ctx, bool measure);
  // Average since the last call.
  Result take();
}
