#ifndef KENSHI_PLUS_TONEMAPPING_H
#define KENSHI_PLUS_TONEMAPPING_H

#include "rtx/utility/shader_types.h"

#define PLUS_TONEMAP_BLUE_NOISE 0
#define PLUS_TONEMAP_COLOR_INPUT 1
#define PLUS_TONEMAP_EXPOSURE 2
#define PLUS_TONEMAP_COLOR_OUTPUT 3

// Parameters are overlaid because only one operator runs per dispatch.
// Keep this new block separate from both existing tonemapper layouts.
struct PlusToneMappingArgs {
  uint operatorId;
  uint enableAutoExposure;
  uint performSRGBConversion;
  uint frameIndex;

  float exposureFactor;
  uint ditherMode;
  uint colorGradingEnabled;
  float contrast;

  vec3 colorBalance;
  float saturation;

  // Hable: exposure,A,B,C / D,E,F,W. AgX: saturation,look.
  // Lottes: hdrMax,contrast,shoulder,midIn / midOut.
  // Psycho17: exposure,highlights,shadows,contrast / purity,bleach,hue,cone /
  //           gamut compression,gamut mode. Remaining slots stay zero.
  vec4 params0;
  vec4 params1;
  vec4 params2;
};

#ifdef __cplusplus
static_assert(sizeof(PlusToneMappingArgs) == 96, "Plus tonemapper CPU/GPU layout changed");
#endif

#endif
