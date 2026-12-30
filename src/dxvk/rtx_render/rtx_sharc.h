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

#include "rtx_option.h"
#include "rtx_resources.h"
#include "rtx/pass/sharc/sharc_args.h"

namespace dxvk {
  class RtxContext;
  class DxvkDevice;

  // World-space radiance cache (NVIDIA SHaRC): a hash grid of reflected light keyed on position,
  // distance level and normal. A sparse update pass fills it, and the full-resolution indirect
  // pass ends its paths on cells that already hold an answer. Adapted from RTX Remix Plus.
  class RtxSharc : public CommonDeviceObject {
  public:
    explicit RtxSharc(DxvkDevice* device);

    static bool checkIsSupported(const DxvkDevice* device);

    // Readies the buffers and constants for this frame. False if the cache cannot be used.
    bool prepare(RtxContext& ctx, const Resources::RaytracingOutput& rtOutput);
    // Frees the cache while another indirect mode is active.
    void release();

    void bindResources(RtxContext& ctx) const;
    // One update path per tile of the render target.
    VkExtent3D getUpdateExtent() const { return { m_tilesX, m_tilesY, 1 }; }
    // Deposits what the update pass recorded, then turns the deposits into readable cells.
    void dispatchFlushAndResolve(RtxContext& ctx, const Resources::RaytracingOutput& rtOutput);

    void showImguiSettings();

    RTX_OPTION("rtx.sharc", int, updateTileSize, 5,
               "Traces one cache update path per NxN pixel tile, 1 to 16. The update cost falls with N squared, so this is "
               "the main performance setting. Larger tiles leave cells that are only reached by a bounce with few samples.");
    RTX_OPTION("rtx.sharc", int, updateBounces, 3, "The most bounces of a cache update path, 1 to 7.");
    RTX_OPTION("rtx.sharc", int, capacityLog2, 22,
               "The cache capacity as a power of two, 18 to 22. Each cell takes 40 bytes: 40 MB at 20, 160 MB at 22.");
    RTX_OPTION("rtx.sharc", int, accumulationFrames, 8,
               "How many frames of samples a cell averages, 1 to 64. More is smoother but reacts more slowly to changing light.");
    RTX_OPTION("rtx.sharc", int, staleFrames, 32, "Drops cells that go unused for this many frames, 8 to 128.");
    RTX_OPTION("rtx.sharc", float, gridScale, 50.0f,
               "The density of the grid, 1 to 1000. Cells grow with distance from the camera: at 50 a cell spans about one "
               "degree of view anywhere in the scene.");
    RTX_OPTION("rtx.sharc", float, maxEmissiveLuminance, 0.1f,
               "Caches only surfaces whose own glow is at or below this. The cache holds reflected light.");
    RTX_OPTION("rtx.sharc", int, minSampleCount, 2,
               "Cells with this many samples or fewer, 0 to 32, use the fixed deposit limit and are not blended with neighbours.");
    RTX_OPTION("rtx.sharc", float, maxDepositRatio, 20.0f,
               "Limits one sample to this multiple of what the cell already holds, which keeps fireflies out. 0 is no limit.");
    RTX_OPTION("rtx.sharc", float, minDepositCeiling, 2.0f,
               "The lowest value that limit can fall to, so a dark cell can still brighten when the lighting changes.");
    RTX_OPTION("rtx.sharc", float, updateRoughnessClamp, 0.25f,
               "Treats surfaces as at least this rough while filling the cache, 0 to 1. A cell cannot hold a sharp highlight.");
    RTX_OPTION("rtx.sharc", bool, allowSpecularPaths, true,
               "Also use the cache where a path arrived by a glossy bounce, once that bounce has spread wider than a cell.");
    RTX_OPTION("rtx.sharc", bool, updatePrimaryVertex, true,
               "Update paths also store the surface seen by the camera, so paths that leave to the sky still fill one cell.");
    RTX_OPTION("rtx.sharc", int, updateSkyRetries, 1,
               "When the first bounce of an update path leaves to the sky, try again up to this many times, 0 to 4.");

  private:
    bool allocate(uint32_t capacity);

    Rc<DxvkBuffer> m_constants;
    Rc<DxvkBuffer> m_hash;
    Rc<DxvkBuffer> m_accumulation;
    Rc<DxvkBuffer> m_resolved;
    Rc<DxvkBuffer> m_vertices;
    uint32_t m_tilesX = 0;
    uint32_t m_tilesY = 0;

    SharcArgs m_args = {};
    Vector3 m_anchor;
    uint32_t m_compatibility = 0;
    uint32_t m_age = 0;
    uint32_t m_lastFrame = ~0u;
    bool m_reset = true;
    bool m_failed = false;
  };
}
