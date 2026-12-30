/*
* Copyright (c) 2021-2022, NVIDIA CORPORATION. All rights reserved.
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

#include "dxvk_scoped_annotation.h"
#include "dxvk_context.h"
#include "dxvk_device.h"
#include "client/TracyProfiler.hpp"
#include "dxvk_gpu_breakdown.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

// Global overload
TRACY_OBJECT_MEMORY_PROFILING

namespace dxvk {

  __ScopedAnnotation::__ScopedAnnotation(Rc<DxvkContext> ctx, const char* name) : m_ctx(ctx) {
    VkDebugUtilsLabelEXT info = {
      VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, nullptr, name, { 1.0f, 0.0f, 0.0f, 1.0f } // Red color
    };
    m_ctx->beginDebugLabel(&info);
    // NV-DXVK start: Integrate Aftermath
    m_ctx->deviceDiagnosticCheckpoint(name);
    // NV-DXVK end
    if (gpu_breakdown::active) m_measured = gpu_breakdown::begin(*m_ctx, name);
  }

  __ScopedAnnotation::~__ScopedAnnotation() {
    if (m_measured >= 0) gpu_breakdown::end(*m_ctx, m_measured);
    m_ctx->endDebugLabel();
  }

  __ScopedQueueAnnotation::__ScopedQueueAnnotation(DxvkDevice* dev, VkCommandBuffer cmdBuf, const char* name)
    : m_device(dev)
    , m_cmdBuf(cmdBuf) {
    VkDebugUtilsLabelEXT info = {
      VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, nullptr, name, { 1.0f, 0.0f, 0.0f, 1.0f } // Red color
    };

    if (m_device->instance()->extensions().extDebugUtils) {
      m_device->vkd()->vkCmdBeginDebugUtilsLabelEXT(m_cmdBuf, &info);
    }

    if (m_device->config().enableAftermath && m_device->extensions().nvDeviceDiagnosticCheckpoints) {
      m_device->vkd()->vkCmdSetCheckpointNV(m_cmdBuf, (const void*)name);
    }
  }

  __ScopedQueueAnnotation::~__ScopedQueueAnnotation() {
    if (m_device->instance()->extensions().extDebugUtils) {
      m_device->vkd()->vkCmdEndDebugUtilsLabelEXT(m_cmdBuf);
    }
  }

  // All of this belongs to the thread that records the frame.
  namespace gpu_breakdown {
    struct Zone {
      const char* name = nullptr;
      int parent = -1;
      bool closed = false;
      std::array<Rc<DxvkGpuQuery>, 2> stamps;
    };
    struct Frame {
      enum class State { Free, Recording, Waiting } state = State::Free;
      uint64_t serial = 0;
      uint32_t zones = 0;
      Rc<DxvkGpuQuery> start;
      std::vector<Zone> list;
    };
    static constexpr uint32_t maxZones = 512;
    static thread_local std::array<Frame, 8> frames;
    static thread_local Frame* current = nullptr;
    static thread_local int open = -1;
    static thread_local uint64_t serial = 0;
    static thread_local Result total; // sums until taken

    static void stamp(DxvkContext& ctx, Rc<DxvkGpuQuery>& query) {
      if (query == nullptr) query = ctx.getDevice()->createGpuQuery(VK_QUERY_TYPE_TIMESTAMP, 0, 0);
      ctx.writeTimestamp(query);
}
    // False while the GPU has not got there.
    static bool read(const Rc<DxvkGpuQuery>& query, uint64_t& time, bool& failed) {
      DxvkQueryData data {};
      const auto status = query->getData(data);
      if (status == DxvkGpuQueryStatus::Pending) return false;
      if (status != DxvkGpuQueryStatus::Available) failed = true;
      time = data.timestamp.time;
      return true;
    }

    int begin(DxvkContext& ctx, const char* name) {
      if (!current || current->zones >= maxZones) return -1;
      if (current->zones == current->list.size()) current->list.emplace_back();
      const int index = int(current->zones++);
      Zone& zone = current->list[index];
      zone.name = name;
      zone.parent = open;
      zone.closed = false;
      stamp(ctx, zone.stamps[0]);
      open = index;
      return index;
    }

    void end(DxvkContext& ctx, int index) {
      if (!current || uint32_t(index) >= current->zones) return;
      Zone& zone = current->list[index];
      stamp(ctx, zone.stamps[1]);
      zone.closed = true;
      open = zone.parent;
    }

    // The frame lasts until the next one starts. False while either is unfinished.
    static bool collect(Frame& f, const Rc<DxvkGpuQuery>& next, double period) {
      uint64_t from = 0, to = 0;
      bool failed = false;
      if (!read(next, to, failed) || !read(f.start, from, failed)) return false;
      std::vector<std::array<uint64_t, 2>> times(f.zones);
      for (uint32_t i = 0; i < f.zones; ++i) {
        if (!f.list[i].closed) { failed = true; break; }
        for (int k = 0; k < 2; ++k) if (!read(f.list[i].stamps[k], times[i][k], failed)) return false;
      }
      if (failed || to <= from) return true;
      ++total.frames;
      total.frameMs += double(to - from) * period;
      std::vector<int> pass(f.zones);
      for (uint32_t i = 0; i < f.zones; ++i) {
        const Zone& zone = f.list[i];
        const int parent = zone.parent < 0 ? -1 : pass[zone.parent];
        size_t p = 0;
        while (p < total.passes.size() && (total.passes[p].parent != parent || std::strcmp(total.passes[p].name, zone.name))) ++p;
        if (p == total.passes.size()) total.passes.push_back({ zone.name, parent });
        if (times[i][1] > times[i][0]) total.passes[p].ms += double(times[i][1] - times[i][0]) * period;
        ++total.passes[p].calls;
        pass[i] = int(p);
      }
      return true;
    }

    void frame(DxvkContext& ctx, bool measure) {
      Frame* last = std::exchange(current, nullptr);
      active = false;
      if (!measure && !last && std::none_of(frames.begin(), frames.end(), [](const Frame& f) { return f.state == Frame::State::Waiting; })) return;
      Frame* next = nullptr;
      if (last && open >= 0) { last->state = Frame::State::Free; last = nullptr; } // not between two frames
      open = -1;
      if (last) last->state = Frame::State::Waiting;
      for (auto& f : frames) if (f.state == Frame::State::Free) next = &f;
      if (next && (measure || last)) {
        next->state = measure ? Frame::State::Recording : Frame::State::Free;
        next->serial = ++serial;
        next->zones = 0;
        stamp(ctx, next->start);
      }
      const double period = ctx.getDevice()->adapter()->deviceProperties().limits.timestampPeriod * 1e-6;
      for (auto& f : frames) {
        if (f.state != Frame::State::Waiting) continue;
        const Frame* after = nullptr;
        for (const auto& g : frames) if (g.serial == f.serial + 1) after = &g;
        // Without a next frame its length is unknown.
        if (!after || collect(f, after->start, period)) f.state = Frame::State::Free;
      }
      if (measure && next) { current = next; active = true; }
    }

    Result take() {
      Result out = std::exchange(total, Result {});
      if (out.frames) {
        out.frameMs /= out.frames;
        for (auto& p : out.passes) { p.ms /= out.frames; p.calls /= out.frames; }
      }
      return out;
    }
  }
}
