#pragma once

#include <atomic>

namespace dxvk::kenshi_weather {
  // V847: Kenshi's overcast amount, 0 = clear .. 1 = full cloud cover. The D3D11
  // bridge recovers the weather's cloud density from the SkyX cloud layer's
  // uDensityOffset (exe: clouds * 1.4 - 0.8, FUN_14066f190) and stores the part
  // above half cover. Read by the sun light (rtx_fork_atmosphere.cpp, softness),
  // the sun strength (d3d11_rtx.cpp) and the sky-light gain (rtx_context.cpp).
  inline std::atomic<float> overcast { 0.0f };
}
