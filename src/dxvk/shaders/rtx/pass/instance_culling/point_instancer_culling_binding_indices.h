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
#ifndef RTX_PASS_INSTANCE_CULLING_POINT_INSTANCER_CULLING_BINDING_INDICES_H_DX11V225
#define RTX_PASS_INSTANCE_CULLING_POINT_INSTANCER_CULLING_BINDING_INDICES_H_DX11V225 // DX11_V225_GUARD

#include "rtx/pass/common_binding_indices.h"
#include "rtx/utility/shader_types.h"

// One entry per batch. All batches share a single dispatch, so entries are
// found by their first instance number.
struct PointInstancerBatchArgs {
  mat4 objectToWorld;         // Column-major object-to-world matrix for this instancer
  mat4 prevObjectToWorld;     // Column-major previous-frame object-to-world (for motion vectors)
  uint firstInstance;         // First thread of this batch
  uint instanceCount;         // Number of input transforms
  uint firstTransform;        // Index of the first input transform
  uint baseSurfaceIndex;      // surfaceIndexOfFirstInstance for instanceCustomIndex
  float cullingRadius;        // Maximum distance from camera before culling
  float fadeStartRadius;      // Distance at which density starts reducing (0 = no fade)
  uint customIndexFlags;      // Upper bits of instanceCustomIndex (material type, view model flag)
  uint instanceMask;          // 8-bit visibility mask for this instance
  uint sbtOffsetAndFlags;     // Packed: instanceShaderBindingTableRecordOffset:24 | flags:8
  uint blasRefLo;             // Lower 32 bits of BLAS device address
  uint blasRefHi;             // Upper 32 bits of BLAS device address
  uint instanceBufferOffset;  // Byte offset of first placeholder in the TLAS instance buffer
  vec3 boundsCentre;          // Of the mesh, in object space
  float boundsRadius;         // 0 keeps every instance, wherever it is
  // An instance shrinks to nothing where it covers this many output
  // pixels, beyond and within the distance ownRange. 0 = off
  float sizeLimit;
  float ownSizeLimit;
  float ownRange;
  float range;                // and it shrinks towards this distance
  uint firstPlace;            // Which of the transforms are drawn, in the list of places. ~0u = all, in order
  uint openedPlaces;          // So many transforms at the start belong to buildings that are cut open
  uint pad1, pad2;
};

struct PointInstancerCullingConstants {
  vec3 cameraPosition;
  uint batchCount;
  uint totalInstanceCount;    // Over all batches
  float offscreenPixels;      // Out of view, instances that would cover fewer pixels are left out. 0 = off
  float focal;                // Output pixels covered by one unit at distance one
  float shadowReach;          // How many radii out of view an instance can still cast its shadow into it
  vec4 viewPlanes[4];         // Sides of the view, pointing inwards
  float keepDistance;         // Nothing is left out up to here
  uint pad0, pad1, pad2;
};

#define POINT_INSTANCER_CULLING_BINDING_CONSTANTS         50
#define POINT_INSTANCER_CULLING_BINDING_TRANSFORMS_INPUT  51
#define POINT_INSTANCER_CULLING_BINDING_INSTANCE_BUFFER   52
#define POINT_INSTANCER_CULLING_BINDING_SURFACE_BUFFER    53
#define POINT_INSTANCER_CULLING_BINDING_MATERIAL_BUFFER   54
#define POINT_INSTANCER_CULLING_BINDING_BATCHES           55
#define POINT_INSTANCER_CULLING_BINDING_PLACES            56

#define POINT_INSTANCER_CULLING_MIN_BINDING  POINT_INSTANCER_CULLING_BINDING_CONSTANTS

#if POINT_INSTANCER_CULLING_MIN_BINDING <= COMMON_MAX_BINDING
#error "Increase the base index of point instancer culling bindings to avoid overlap with common bindings!"
#endif

#endif // RTX_PASS_INSTANCE_CULLING_POINT_INSTANCER_CULLING_BINDING_INDICES_H_DX11V225
