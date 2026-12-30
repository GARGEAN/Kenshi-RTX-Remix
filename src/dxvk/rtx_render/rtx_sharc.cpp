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
#include <algorithm>
#include <cmath>

#include "rtx_sharc.h"

#include "dxvk_device.h"
#include "dxvk_scoped_annotation.h"
#include "rtx_context.h"
#include "rtx_imgui.h"
#include "rtx_options.h"
#include "rtx_shader_manager.h"
#include "../util/util_kenshi_origin.h"

#include "rtx/pass/common_binding_indices.h"
#include "rtx/pass/sharc/sharc_binding_indices.h"

#include <rtx_shaders/sharc_resolve.h>
#include <rtx_shaders/sharc_update_flush.h>

namespace dxvk {
  namespace {
    constexpr VkAccessFlags kRead = VK_ACCESS_SHADER_READ_BIT;
    constexpr VkAccessFlags kReadWrite = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
#define SHARC_BUFFER(binding, access) { binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_IMAGE_VIEW_TYPE_MAX_ENUM, access }

    // The declared accesses give DXVK the barriers between update, flush, resolve and query.
    class SharcUpdateFlushShader : public ManagedShader {
      SHADER_SOURCE(SharcUpdateFlushShader, VK_SHADER_STAGE_COMPUTE_BIT, sharc_update_flush)
      BEGIN_PARAMETER()
        CONSTANT_BUFFER(BINDING_CONSTANTS)
        CONSTANT_BUFFER(SHARC_BINDING_CONSTANTS)
        SHARC_BUFFER(SHARC_BINDING_HASH, kRead),
        SHARC_BUFFER(SHARC_BINDING_ACCUMULATION, kReadWrite),
        SHARC_BUFFER(SHARC_BINDING_RESOLVED, kRead),
        SHARC_BUFFER(SHARC_BINDING_DEFERRED_VERTICES, kReadWrite),
      END_PARAMETER()
    };

    PREWARM_SHADER_PIPELINE(SharcUpdateFlushShader);

    class SharcResolveShader : public ManagedShader {
      SHADER_SOURCE(SharcResolveShader, VK_SHADER_STAGE_COMPUTE_BIT, sharc_resolve)
      BEGIN_PARAMETER()
        CONSTANT_BUFFER(BINDING_CONSTANTS)
        CONSTANT_BUFFER(SHARC_BINDING_CONSTANTS)
        SHARC_BUFFER(SHARC_BINDING_HASH, kReadWrite),
        SHARC_BUFFER(SHARC_BINDING_ACCUMULATION, kReadWrite),
        SHARC_BUFFER(SHARC_BINDING_RESOLVED, kReadWrite),
      END_PARAMETER()
    };

    PREWARM_SHADER_PIPELINE(SharcResolveShader);

    // Plane 0 holds the vertex count, then 7 dwords per vertex (sharc_update.slangh).
    constexpr uint32_t kDwordsPerVertex = 7;
    constexpr uint32_t kMaxVertices = 8;

    float finite(float value, float fallback, float low, float high) {
      return std::clamp(std::isfinite(value) ? value : fallback, low, high);
    }

    Rc<DxvkBuffer> createCacheBuffer(DxvkDevice* device, VkDeviceSize size, const char* name) {
      DxvkBufferCreateInfo info = {};
      info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      info.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR | VK_PIPELINE_STAGE_TRANSFER_BIT;
      info.access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
      info.size = size;
      return device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXBuffer, name);
    }
  }

  RtxSharc::RtxSharc(DxvkDevice* device) : CommonDeviceObject(device) { }

  bool RtxSharc::checkIsSupported(const DxvkDevice* device) {
    const auto& features = device->features();
    // 64 bit keys updated atomically, half precision storage, and an inline traced update pass
    // whose reader is a ray tracing pipeline.
    return features.core.features.shaderInt64
        && features.vulkan12Features.shaderBufferInt64Atomics
        && features.vulkan12Features.shaderFloat16
        && features.vulkan11Features.storageBuffer16BitAccess
        && features.vulkan11Features.uniformAndStorageBuffer16BitAccess
        && features.khrRayQueryFeatures.rayQuery
        && features.khrDeviceRayTracingPipelineFeatures.rayTracingPipeline;
  }

  bool RtxSharc::allocate(uint32_t capacity) {
    try {
      m_hash = createCacheBuffer(m_device, VkDeviceSize(capacity) * 8, "SHaRC Hash");
      m_accumulation = createCacheBuffer(m_device, VkDeviceSize(capacity) * 16, "SHaRC Accumulation");
      m_resolved = createCacheBuffer(m_device, VkDeviceSize(capacity) * 16, "SHaRC Resolved");
      if (m_constants == nullptr) {
        DxvkBufferCreateInfo info = {};
        info.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        info.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR | VK_PIPELINE_STAGE_TRANSFER_BIT;
        info.access = VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        info.size = sizeof(SharcArgs);
        m_constants = m_device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXBuffer, "SHaRC Constants");
      }
      return true;
    } catch (const DxvkError& e) {
      Logger::err(str::format("[RTX SHaRC] Cache allocation failed, indirect light runs without it: ", e.message()));
      release();
      m_failed = true;
      return false;
    }
  }

  void RtxSharc::release() {
    if (m_hash == nullptr && m_constants == nullptr && !m_failed) {
      return;
    }
    m_constants = nullptr;
    m_hash = nullptr;
    m_accumulation = nullptr;
    m_resolved = nullptr;
    m_vertices = nullptr;
    m_tilesX = m_tilesY = 0;
    m_args = {};
    m_age = 0;
    m_reset = true;
    m_failed = false;
  }

  bool RtxSharc::prepare(RtxContext& ctx, const Resources::RaytracingOutput& rtOutput) {
    if (m_failed || !checkIsSupported(m_device)) {
      return false;
    }

    const uint32_t capacity = 1u << std::clamp(capacityLog2(), 18, 22);
    if (m_hash == nullptr || m_args.capacity != capacity) {
      if (!allocate(capacity)) {
        return false;
      }
      m_reset = true;
    }

    SharcArgs args = {};
    args.capacity = capacity;
    args.gridScale = finite(gridScale(), 50.f, 1.f, 1000.f);
    args.radianceScale = 1000.f;
    args.accumulationFrames = uint32_t(std::clamp(accumulationFrames(), 1, 64));
    args.staleFrames = uint32_t(std::clamp(staleFrames(), 8, 128));
    args.updateTileSize = uint32_t(std::clamp(updateTileSize(), 1, 16));
    args.updateBounces = uint32_t(std::clamp(updateBounces(), 1, int(kMaxVertices) - 1));
    args.maxEmissiveLuminance = finite(maxEmissiveLuminance(), .1f, 0.f, 1e6f);
    args.minSampleCount = uint32_t(std::clamp(minSampleCount(), 0, 32));
    args.flags = (updatePrimaryVertex() ? SHARC_FLAG_UPDATE_PRIMARY_VERTEX : 0u)
               | (allowSpecularPaths() ? SHARC_FLAG_ALLOW_SPECULAR_PATHS : 0u)
               | (uint32_t(std::clamp(updateSkyRetries(), 0, 4)) << SHARC_SKY_RETRY_SHIFT);
    args.maxDepositRatio = finite(maxDepositRatio(), 20.f, 0.f, 1e6f);
    args.minDepositCeiling = finite(minDepositCeiling(), 2.f, 0.f, 1e6f);
    args.updateRoughnessClamp = finite(updateRoughnessClamp(), .25f, 0.f, 1.f);

    // Kenshi moves its floating origin as the player travels. Cells are keyed on world
    // positions, relative to an anchor close enough to keep float precision.
    const auto& state = kenshi_origin::state;
    Vector3 origin(0.f);
    if (state.owner == m_device && kenshi_origin::finite(state.snapshot)) {
      origin = Vector3(state.snapshot.origin[0], state.snapshot.origin[1], state.snapshot.origin[2]);
    }
    const Vector3 position = ctx.getSceneManager().getCamera().getPosition();
    Vector3 offset = origin - m_anchor;
    if (length(position + offset) > 40000.f) {
      m_reset = true;
    }

    // One policy per cache: a cell filled under another one is not comparable.
    const uint32_t frame = m_device->getCurrentFrameId();
    const uint32_t compatibility = args.flags | (RtxOptions::wboitEnabled() ? 256u : 0u) | (RtxOptions::getEnableOpacityMicromap() ? 512u : 0u);
    const bool clear = m_reset || compatibility != m_compatibility || frame - m_lastFrame > args.staleFrames
      || args.gridScale != m_args.gridScale || args.maxEmissiveLuminance != m_args.maxEmissiveLuminance
      || args.updateRoughnessClamp != m_args.updateRoughnessClamp || args.updateBounces != m_args.updateBounces;
    if (clear) {
      m_anchor = origin;
      offset = Vector3(0.f);
      ctx.clearBuffer(m_hash, 0, m_hash->info().size, 0);
      ctx.clearBuffer(m_accumulation, 0, m_accumulation->info().size, 0);
      ctx.clearBuffer(m_resolved, 0, m_resolved->info().size, 0);
    }
    const Vector3 anchored = position + offset;
    args.positionOffset = vec3(offset.x, offset.y, offset.z);
    args.cameraPosition = vec3(anchored.x, anchored.y, anchored.z);
    args.cameraPositionPrev = clear ? args.cameraPosition : m_args.cameraPosition;

    // The shaders derive the same tile grid from cb.camera.resolution.
    const auto& resolution = rtOutput.m_raytraceArgs.camera.resolution;
    const uint32_t tilesX = (resolution.x + args.updateTileSize - 1) / args.updateTileSize;
    const uint32_t tilesY = (resolution.y + args.updateTileSize - 1) / args.updateTileSize;
    if (tilesX == 0 || tilesY == 0) {
      return false;
    }
    const VkDeviceSize vertices = VkDeviceSize(tilesX) * tilesY * (1 + kDwordsPerVertex * (args.updateBounces + 1)) * sizeof(uint32_t);
    if (m_vertices == nullptr || m_vertices->info().size < vertices || tilesX != m_tilesX || tilesY != m_tilesY) {
      if (m_vertices == nullptr || m_vertices->info().size < vertices) {
        try {
          m_vertices = createCacheBuffer(m_device, vertices, "SHaRC Update Vertices");
        } catch (const DxvkError& e) {
          Logger::err(str::format("[RTX SHaRC] Update allocation failed, indirect light runs without the cache: ", e.message()));
          release();
          m_failed = true;
          return false;
        }
      }
      // Only the counts need it. A vertex is written before its count.
      ctx.clearBuffer(m_vertices, 0, m_vertices->info().size, 0);
      m_tilesX = tilesX;
      m_tilesY = tilesY;
    }

    m_age = clear ? 0 : m_age + 1;
    m_compatibility = compatibility;
    m_lastFrame = frame;
    m_reset = false;
    m_args = args;
    const DxvkBufferSliceHandle slice = m_constants->allocSlice();
    ctx.invalidateBuffer(m_constants, slice);
    ctx.writeToBuffer(m_constants, 0, sizeof(SharcArgs), &m_args);
    return true;
  }

  void RtxSharc::bindResources(RtxContext& ctx) const {
    ctx.bindResourceBuffer(SHARC_BINDING_CONSTANTS, DxvkBufferSlice(m_constants));
    ctx.bindResourceBuffer(SHARC_BINDING_HASH, DxvkBufferSlice(m_hash));
    ctx.bindResourceBuffer(SHARC_BINDING_ACCUMULATION, DxvkBufferSlice(m_accumulation));
    ctx.bindResourceBuffer(SHARC_BINDING_RESOLVED, DxvkBufferSlice(m_resolved));
    ctx.bindResourceBuffer(SHARC_BINDING_DEFERRED_VERTICES, DxvkBufferSlice(m_vertices));
  }

  void RtxSharc::dispatchFlushAndResolve(RtxContext& ctx, const Resources::RaytracingOutput& rtOutput) {
    ctx.bindCommonRayTracingResources(rtOutput);
    bindResources(ctx);
    {
      ScopedGpuProfileZone(&ctx, "SHaRC: Flush");
      ctx.bindShader(VK_SHADER_STAGE_COMPUTE_BIT, SharcUpdateFlushShader::getShader());
      const VkExtent3D workgroups = util::computeBlockCount(getUpdateExtent(), VkExtent3D { 16, 8, 1 });
      ctx.dispatch(workgroups.width, workgroups.height, workgroups.depth);
    }
    {
      ScopedGpuProfileZone(&ctx, "SHaRC: Resolve");
      ctx.bindShader(VK_SHADER_STAGE_COMPUTE_BIT, SharcResolveShader::getShader());
      ctx.dispatch(m_args.capacity / 256u, 1, 1);
    }
  }

  void RtxSharc::showImguiSettings() {
    if (m_hash == nullptr) {
      ImGui::TextDisabled("%s", m_failed ? "The cache could not be allocated." : "Inactive");
    } else {
      ImGui::Text("Cache: %u cells, %u MB, age %u frames", m_args.capacity, m_args.capacity / 1024u * 40u / 1024u, m_age);
    }
    if (ImGui::Button("Reset cache")) {
      m_reset = true;
    }
    auto tip = [](const auto& option) { RemixGui::SetTooltipToLastWidgetOnHover(option.getDescription()); };
    constexpr ImGuiSliderFlags clamp = ImGuiSliderFlags_AlwaysClamp;
    RemixGui::DragInt("Update Tile Size", &updateTileSizeObject(), .1f, 1, 16, "%d", clamp); tip(updateTileSizeObject());
    RemixGui::DragInt("Update Bounces", &updateBouncesObject(), .1f, 1, 7, "%d", clamp); tip(updateBouncesObject());
    RemixGui::DragInt("Sky Retries", &updateSkyRetriesObject(), .1f, 0, 4, "%d", clamp); tip(updateSkyRetriesObject());
    RemixGui::Checkbox("Store Visible Surfaces", &updatePrimaryVertexObject()); tip(updatePrimaryVertexObject());
    RemixGui::Checkbox("Use On Glossy Paths", &allowSpecularPathsObject()); tip(allowSpecularPathsObject());
    RemixGui::DragInt("Accumulation Frames", &accumulationFramesObject(), .1f, 1, 64, "%d", clamp); tip(accumulationFramesObject());
    RemixGui::DragInt("Stale Frames", &staleFramesObject(), .5f, 8, 128, "%d", clamp); tip(staleFramesObject());
    RemixGui::DragFloat("Grid Density", &gridScaleObject(), 1.f, 1.f, 1000.f, "%.0f", clamp); tip(gridScaleObject());
    RemixGui::DragInt("Capacity Exponent", &capacityLog2Object(), .1f, 18, 22, "%d", clamp); tip(capacityLog2Object());
    RemixGui::DragFloat("Maximum Glow", &maxEmissiveLuminanceObject(), .01f, 0.f, 10.f, "%.2f", clamp); tip(maxEmissiveLuminanceObject());
    RemixGui::DragInt("Minimum Samples", &minSampleCountObject(), .1f, 0, 32, "%d", clamp); tip(minSampleCountObject());
    RemixGui::DragFloat("Update Roughness", &updateRoughnessClampObject(), .01f, 0.f, 1.f, "%.2f", clamp); tip(updateRoughnessClampObject());
    RemixGui::DragFloat("Firefly Limit", &maxDepositRatioObject(), .5f, 0.f, 100.f, "%.1f", clamp); tip(maxDepositRatioObject());
    RemixGui::DragFloat("Firefly Limit Floor", &minDepositCeilingObject(), .1f, 0.f, 100.f, "%.2f", clamp); tip(minDepositCeilingObject());
  }
}
