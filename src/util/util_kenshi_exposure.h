#pragma once

#include <atomic>

namespace dxvk::kenshi_exposure {
  // V848: Remix's current auto-exposure value (the ExposureTex[0] multiplier the
  // tone mappers apply), read back a frame or two late without a stall by
  // rtx_context.cpp. 0 = unknown or auto-exposure disabled. Used to scale rain
  // by `rtx.dx11.kenshiRainExposureInfluence`, and shown in the developer menu.
  inline std::atomic<float> autoExposure { 0.0f };

  // Reference auto-exposure at which the influence control is neutral: about
  // what Remix settles on in clear daytime (V846 Border Zone capture).
  constexpr float kRainReferenceExposure = 50.0f;
}
