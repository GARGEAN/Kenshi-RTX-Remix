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
#include "rtx_point_instancer_system.h"
#include <map>
#include "rtx_kenshi_scene.h"
#include "rtx_kenshi_options.h"

#include "dxvk_device.h"
#include "rtx_render/rtx_shader_manager.h"
#include "dxvk_scoped_annotation.h"
#include "dxvk_context.h"
#include "rtx_context.h"
#include "rtx_imgui.h"

#include <rtx_shaders/point_instancer_culling.h>

namespace dxvk {

  namespace {
    class PointInstancerCullingShader : public ManagedShader {
      SHADER_SOURCE(PointInstancerCullingShader, VK_SHADER_STAGE_COMPUTE_BIT, point_instancer_culling)

      BEGIN_PARAMETER()
        CONSTANT_BUFFER(POINT_INSTANCER_CULLING_BINDING_CONSTANTS)
        STRUCTURED_BUFFER(POINT_INSTANCER_CULLING_BINDING_TRANSFORMS_INPUT)
        RW_STRUCTURED_BUFFER(POINT_INSTANCER_CULLING_BINDING_INSTANCE_BUFFER)
        RW_STRUCTURED_BUFFER(POINT_INSTANCER_CULLING_BINDING_SURFACE_BUFFER)
        RW_STRUCTURED_BUFFER(POINT_INSTANCER_CULLING_BINDING_MATERIAL_BUFFER)
        STRUCTURED_BUFFER(POINT_INSTANCER_CULLING_BINDING_BATCHES)
        STRUCTURED_BUFFER(POINT_INSTANCER_CULLING_BINDING_PLACES)
      END_PARAMETER()
    };
  }

  RtxPointInstancerSystem::RtxPointInstancerSystem(DxvkDevice* device)
    : CommonDeviceObject(device) { }

  void RtxPointInstancerSystem::showImguiSettings() {
    if (RemixGui::CollapsingHeader("Point Instancer Culling")) {
      ImGui::PushID("rtx_point_instancer");
      ImGui::Dummy({ 0, 2 });
      ImGui::Indent();

      RemixGui::Checkbox("Enable Culling", &enableObject());
      ImGui::BeginDisabled(!enable());

      RemixGui::DragFloat("Culling Radius", &cullingRadiusObject(), 10.f, fadeStartRadius(), 100000.f, "%.0f");
      RemixGui::DragFloat("Fade Start Radius", &fadeStartRadiusObject(), 10.f, 0.f, cullingRadius(), "%.0f");

      ImGui::EndDisabled();
      ImGui::Unindent();
      ImGui::PopID();
    }
  }

  float RtxPointInstancerSystem::viewSides(const RtCamera& camera, const VkExtent3D& output, std::array<Vector4, 4>& sides) {
    const Matrix4 projection(camera.getViewToProjection());
    const Matrix4 clip = projection * Matrix4(camera.getWorldToView());
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t axis = i / 2;
      const float sign = (i & 1) ? -1.f : 1.f;
      Vector4 plane;
      for (uint32_t c = 0; c < 4; ++c) plane[c] = clip[c][3] + sign * clip[c][axis];
      sides[i] = plane / std::sqrt(plane.x * plane.x + plane.y * plane.y + plane.z * plane.z);
    }
    return .5f * std::max(std::abs(projection[0][0]) * output.width, std::abs(projection[1][1]) * output.height);
  }

  void RtxPointInstancerSystem::dispatchCulling(
      Rc<DxvkContext> ctx,
      const Rc<DxvkBuffer>& instanceBuffer,
      const Rc<DxvkBuffer>& surfaceBuffer,
      const Rc<DxvkBuffer>& surfaceMaterialBuffer,
      const std::vector<PointInstancerBatch>& batches,
      const RtCamera& camera) {
    ScopedGpuProfileZone(ctx, "PointInstancerCulling");

    if (batches.empty()) {
      return;
    }

    const Rc<DxvkDevice>& dev = ctx->getDevice();
    auto createStorage = [&](size_t size, const char* name) {
      DxvkBufferCreateInfo info;
      info.usage  = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
      info.access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
      info.size   = align(size, 256);
      return dev->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXBuffer, name);
    };

    // Allocate constant buffer (once)
    if (m_cb.ptr() == nullptr) {
      DxvkBufferCreateInfo info;
      info.usage  = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
      info.access = VK_ACCESS_TRANSFER_WRITE_BIT;
      info.size   = sizeof(PointInstancerCullingConstants);
      m_cb = dev->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                               DxvkMemoryStats::Category::RTXBuffer,
                               "RTX PointInstancer - Constant Buffer");
    }

    // Upload lists that are not on the GPU yet. When the pool is full, start
    // over with only the lists in use.
    ++m_dispatch;
    uint32_t needed = 0;
    for (const PointInstancerBatch& batch : batches) {
      const auto found = m_uploaded.find(batch.transforms.get());
      if (found == m_uploaded.end()) needed += uint32_t(batch.transforms->size());
      else found->second.lastUsed = m_dispatch;
    }
    const uint32_t capacity = m_transformsGpu != nullptr ? uint32_t(m_transformsGpu->info().size / sizeof(Matrix4)) : 0u;
    if (m_transformsUsed + needed > capacity) {
      m_uploaded.clear();
      m_transformsUsed = 0;
      uint32_t total = 0;
      for (const PointInstancerBatch& batch : batches) total += uint32_t(batch.transforms->size());
      if (total * 2 > capacity)
        m_transformsGpu = createStorage(size_t(std::max(total * 3, 4096u)) * sizeof(Matrix4), "RTX PointInstancer - Transforms Input");
    }

    // Turning changes the places of many batches at once, a still camera none.
    std::vector<std::shared_ptr<const std::vector<uint32_t>>> placeLists;
    uint32_t placeCount = 1; // never empty
    for (const PointInstancerBatch& batch : batches) if (batch.instanceCount != 0 && batch.places) { placeLists.push_back(batch.places); placeCount += uint32_t(batch.places->size()); }
    if (m_placesGpu == nullptr || m_placesGpu->info().size < size_t(placeCount) * sizeof(uint32_t)) {
      m_placesGpu = createStorage(size_t(std::max(placeCount * 2, 65536u)) * sizeof(uint32_t), "RTX PointInstancer - Places");
      m_places.clear();
    }
    if (!placeLists.empty() && placeLists != m_places) {
      std::vector<uint32_t> all;
      all.reserve(placeCount);
      for (const auto& list : placeLists) all.insert(all.end(), list->begin(), list->end());
      ctx->writeToBuffer(m_placesGpu, 0, all.size() * sizeof(uint32_t), all.data());
      m_places = std::move(placeLists);
    }
    uint32_t firstPlace = 0;

    std::vector<PointInstancerBatchArgs> table;
    table.reserve(batches.size());
    uint32_t total = 0;
    for (const PointInstancerBatch& batch : batches) {
      const uint32_t count = batch.instanceCount;
      if (count == 0) {
        continue;
      }

      auto& uploaded = m_uploaded[batch.transforms.get()];
      if (uploaded.transforms == nullptr) {
        uploaded.transforms = batch.transforms;
        uploaded.first = m_transformsUsed;
        m_transformsUsed += uint32_t(batch.transforms->size());
        ctx->writeToBuffer(m_transformsGpu, size_t(uploaded.first) * sizeof(Matrix4),
                           batch.transforms->size() * sizeof(Matrix4), batch.transforms->data());
      }
      uploaded.lastUsed = m_dispatch;

      // Lists from the direct scene are already limited to their range.
      // Without culling, FLT_MAX lets every instance pass the distance test.
      const kenshi_scene::Shaping* const shaping = kenshi_scene::shaping(batch.transforms.get());
      const bool direct = shaping != nullptr;
      const bool cullingEnabled = !direct && enable();
      PointInstancerBatchArgs args {};
      memcpy(&args.objectToWorld, &batch.objectToWorld, sizeof(mat4));
      memcpy(&args.prevObjectToWorld, &batch.prevObjectToWorld, sizeof(mat4));
      args.firstInstance     = total;
      args.instanceCount     = count;
      args.firstTransform    = uploaded.first;
      args.baseSurfaceIndex  = batch.baseSurfaceIndex;
      args.cullingRadius     = cullingEnabled ? cullingRadius() : FLT_MAX;
      args.fadeStartRadius   = cullingEnabled ? fadeStartRadius() : 0.f;
      args.customIndexFlags  = batch.customIndexFlags;
      args.instanceMask      = batch.instanceMask;
      args.sbtOffsetAndFlags = batch.sbtOffsetAndFlags;
      args.blasRefLo         = static_cast<uint32_t>(batch.blasReference & 0xFFFFFFFFull);
      args.blasRefHi         = static_cast<uint32_t>(batch.blasReference >> 32);
      args.instanceBufferOffset = batch.instanceBufferByteOffset;
      args.firstPlace        = batch.places ? firstPlace : UINT32_MAX;
      if (batch.places) firstPlace += uint32_t(batch.places->size());
      args.boundsCentre      = { batch.boundsCentre.x, batch.boundsCentre.y, batch.boundsCentre.z };
      args.boundsRadius      = direct ? batch.boundsRadius : 0.f;
      if (direct) {
        args.openedPlaces    = shaping->opened;
        args.sizeLimit       = shaping->fade.limit;
        args.ownSizeLimit    = shaping->fade.ownLimit;
        args.ownRange        = shaping->fade.own;
        args.range           = shaping->fade.range;
        // Grass sinks into the ground, and rises out of it, more at one end of a
        // patch than at the other. The lists hold places in the world.
        const auto& fade = shaping->fade;
        if (fade.tall > 0.f) {
          auto lift = [&](Matrix4 m, const kenshi_world::Fade::Slope& at) {
            m[0].y += fade.tall * at.x;
            m[2].y += fade.tall * at.z;
            m[3].y += fade.tall * (at.up - 1.f - at.x * fade.x - at.z * fade.z);
            return m;
          };
          const Matrix4 now = lift(batch.objectToWorld, shaping->now), before = lift(batch.prevObjectToWorld, shaping->before);
          memcpy(&args.objectToWorld, &now, sizeof(mat4));
          memcpy(&args.prevObjectToWorld, &before, sizeof(mat4));
        }
        if (shaping->gone) {
          args.instanceMask = 0;
          args.blasRefLo = args.blasRefHi = 0;
        }
      }
      table.push_back(args);
      total += count;
      if (direct) {
        ++kenshi_scene::working.batches;
        kenshi_scene::working.sent += count;
      }
    }
    // Release lists nothing has used for a while. Their space comes back when
    // the pool next starts over.
    for (auto it = m_uploaded.begin(); it != m_uploaded.end();)
      it = m_dispatch - it->second.lastUsed > 60u ? m_uploaded.erase(it) : std::next(it);
    if (total == 0) {
      return;
    }

    const size_t tableSize = table.size() * sizeof(PointInstancerBatchArgs);
    if (m_batchesGpu == nullptr || m_batchesGpu->info().size < tableSize)
      m_batchesGpu = createStorage(tableSize * 2, "RTX PointInstancer - Batches");
    ctx->writeToBuffer(m_batchesGpu, 0, tableSize, table.data());

      PointInstancerCullingConstants constants {};
    const Vector3 cameraPosition = camera.getPosition();
    std::array<Vector4, 4> sides;
    constants.focal = viewSides(camera, dev->getCommon()->getResources().getTargetDimensions(), sides);
    for (uint32_t i = 0; i < 4; ++i) constants.viewPlanes[i] = { sides[i].x, sides[i].y, sides[i].z, sides[i].w };
    constants.offscreenPixels = KenshiOptions::kenshiDirectOffscreenPixels();
    constants.keepDistance = KenshiOptions::kenshiDirectKeepDistance();
    // The lower the sun, the longer the shadow. An object is up to two radii high;
    // the rest allows for ground that falls away. By night there is only the moon.
    const float sun = RtxOptions::sunElevation() * float(M_PI) / 180.f;
    constants.shadowReach = shadowReach(sun);
      constants.cameraPosition    = { cameraPosition.x, cameraPosition.y, cameraPosition.z };
    constants.batchCount         = uint32_t(table.size());
    constants.totalInstanceCount = total;
      const DxvkBufferSliceHandle cSlice = m_cb->allocSlice();
      ctx->invalidateBuffer(m_cb, cSlice);
      ctx->writeToBuffer(m_cb, 0, sizeof(PointInstancerCullingConstants), &constants);

      // Bind resources
      ctx->bindResourceBuffer(POINT_INSTANCER_CULLING_BINDING_CONSTANTS, DxvkBufferSlice(m_cb));
    ctx->bindResourceBuffer(POINT_INSTANCER_CULLING_BINDING_BATCHES, DxvkBufferSlice(m_batchesGpu, 0, tableSize));
    ctx->bindResourceBuffer(POINT_INSTANCER_CULLING_BINDING_TRANSFORMS_INPUT, DxvkBufferSlice(m_transformsGpu));
    ctx->bindResourceBuffer(POINT_INSTANCER_CULLING_BINDING_PLACES, DxvkBufferSlice(m_placesGpu));
      ctx->bindResourceBuffer(POINT_INSTANCER_CULLING_BINDING_INSTANCE_BUFFER, DxvkBufferSlice(instanceBuffer));
      ctx->bindResourceBuffer(POINT_INSTANCER_CULLING_BINDING_SURFACE_BUFFER, DxvkBufferSlice(surfaceBuffer));
      ctx->bindResourceBuffer(POINT_INSTANCER_CULLING_BINDING_MATERIAL_BUFFER, DxvkBufferSlice(surfaceMaterialBuffer));

      ctx->bindShader(VK_SHADER_STAGE_COMPUTE_BIT, PointInstancerCullingShader::getShader());


    // The 21-bit surface index keeps this far below the workgroup limit.
    ctx->dispatch((total + 63u) / 64u, 1, 1);
    }
  }
