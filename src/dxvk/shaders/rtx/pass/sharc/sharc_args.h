/*
* Copyright (c) 2026, NVIDIA CORPORATION. All rights reserved.
*
* Permission is hereby granted, free of charge, to any person obtaining a
* copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation
* the rights to use, copy, modify, merge, publish, distribute, sublicense,
* and/or sell copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice shall be included in
* all copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
* THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
* LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
* FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
* DEALINGS IN THE SOFTWARE.
*/
#pragma once

#include "rtx/utility/shader_types.h"

// Update paths also deposit their camera-visible primary vertex, valued as the direct pass's
// diffuse lighting plus the sampled continuation.
#define SHARC_FLAG_UPDATE_PRIMARY_VERTEX 0x1u
// Cache insertion and reuse are allowed at vertices reached by a non-diffuse lobe.
#define SHARC_FLAG_ALLOW_SPECULAR_PATHS  0x2u
// How many times an update path whose first bounce escaped to the sky re-samples that bounce.
#define SHARC_SKY_RETRY_SHIFT            2u
#define SHARC_SKY_RETRY_MASK             0x7u

// Bound on its own, not part of RaytraceArgs, so no other shader changes with it.
// Camera positions include positionOffset.
struct SharcArgs {
  vec3 cameraPosition;
  uint capacity;

  vec3 cameraPositionPrev;
  float gridScale;

  // Render space to a space that stays put when Kenshi moves its floating origin. Added to every
  // position before it is hashed, so cells survive the shift.
  vec3 positionOffset;
  // The fixed-point scale of one frame's deposits.
  float radianceScale;

  uint accumulationFrames;
  uint staleFrames;
  uint updateTileSize;
  uint updateBounces;

  // The cache stores reflected radiance and the path adds emission separately, so surfaces that
  // emit more than this luminance are excluded.
  float maxEmissiveLuminance;
  // The deposit ceiling and the resolve's adjacent-level blend ignore cells at or below this many samples.
  uint minSampleCount;
  uint flags;
  // The ceiling on one deposit into a cell, as a multiple of what the cell already holds. 0 disables it.
  float maxDepositRatio;

  // Absolute luminance floor under that ceiling, so a cell near black can still brighten.
  float minDepositCeiling;
  // Roughness (GGX alpha) floor applied to a material during the update only. 0 disables it.
  float updateRoughnessClamp;
  uint pad0;
  uint pad1;
};

#ifdef __cplusplus
static_assert(sizeof(SharcArgs) == 96);
#endif
