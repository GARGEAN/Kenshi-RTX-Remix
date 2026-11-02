#pragma once

#include "rtx_resources.h"

namespace dxvk {
  class RtxContext;

  void dispatchPlusToneMapping(RtxContext* ctx, const Resources::RaytracingOutput& output,
                              Rc<DxvkImageView> exposure, bool srgb, bool autoExposure);
  void showPlusToneMappingSettings();
  // Lottes and color grading controls shared with the Local tonemapper's Lottes finish.
  void showPlusLottesFinishSettings();
}
