#pragma once

// Kenshi keeps every texture and mesh of the loaded area in video memory, but
// the path tracer reads a mesh once, to make its own copy, and only a fifth of
// the textures. So the game's own copies live in system memory, and what is
// sampled, or skinned every frame, gets a copy in video memory while in use.
// Textures live in buffers there (DxvkImage::stored), as the driver has no other
// memory for images than video memory.

#include "../dxvk_context.h"
#include "../dxvk_device.h"
#include "rtx_kenshi_options.h"

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace dxvk::kenshi_residency {

  // Needs room for what leaves video memory.
  inline bool wanted() {
    static const bool enoughMemory = [] {
      MEMORYSTATUSEX status {};
      status.dwLength = sizeof(status);
      return ::GlobalMemoryStatusEx(&status) && status.ullTotalPhys >= (20ull << 30);
    }();
    return enoughMemory && KenshiOptions::kenshiGameDataInSystemMemory();
  }
  // Meshes were always in system memory as well, for the bridge to read.
  inline bool meshesWanted() {
    return KenshiOptions::kenshiGameDataInSystemMemory();
  }

  struct LocalImage {
    Rc<DxvkImage> source, local;
    std::vector<std::pair<const DxvkImageView*, std::pair<Rc<DxvkImageView>, Rc<DxvkImageView>>>> views;
    uint32_t copied = 0, used = 0;
    uint32_t skipped = 0; // mip levels it leaves out for now
  };

  struct LocalBuffer {
    Rc<DxvkBuffer> source, local;
    uint32_t copied = 0, used = 0;
  };

  struct State {
    std::mutex mutex;
    const DxvkDevice* owner = nullptr;
    std::unordered_map<const DxvkImage*, LocalImage> images;
    std::unordered_map<const DxvkBuffer*, LocalBuffer> buffers;
    std::vector<Rc<DxvkImageView>> asked; // by the menu
    uint32_t frame = 0;
    VkDeviceSize copiedBytes = 0; // this frame
    bool room = true, plenty = false, transfers = false;
  };
  // Never destroyed: its objects need a live device. clear() empties it.
  inline State& state() {
    static auto* instance = new State;
    return *instance;
  }

  // Turning around must not load everything again while there is space for it.
  constexpr uint32_t kKeepFrames = 120, kKeepFramesWithSpace = 1800;
  constexpr VkDeviceSize kBytesPerFrame = VkDeviceSize(24) << 20;
  constexpr uint32_t kPreviewSize = 256; // always loaded at once

  inline void clear() {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.images.clear();
    s.buffers.clear();
    s.asked.clear();
    s.owner = nullptr;
  }

  inline void advance(State& s, DxvkDevice* device) {
    const uint32_t frame = device->getCurrentFrameId() + 1;
    if (s.owner != device) {
      s.images.clear();
      s.buffers.clear();
      s.owner = device;
      s.frame = 0;
    }
    if (s.frame == frame) return;
    s.frame = frame;
    s.copiedBytes = 0;
    if (frame % 16u) return;
    // What the game let go of goes first, nobody else holds it by then.
    const uint32_t keep = s.plenty ? kKeepFramesWithSpace : kKeepFrames;
    for (auto it = s.images.begin(); it != s.images.end(); )
      it = frame - it->second.used > (it->second.source->refCount() == 1u + it->second.views.size() ? kKeepFrames : keep) ? s.images.erase(it) : std::next(it);
    for (auto it = s.buffers.begin(); it != s.buffers.end(); )
      it = frame - it->second.used > keep ? s.buffers.erase(it) : std::next(it);
    // Without room, read from system memory. Slower, but nothing gets evicted.
    const auto& memory = device->adapter()->memoryProperties();
    const auto info = device->adapter()->getMemoryHeapInfo();
    s.room = s.plenty = true;
    for (uint32_t i = 0; i < memory.memoryHeapCount; ++i)
      if ((memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && memory.memoryHeaps[i].size > (VkDeviceSize(1) << 30)) {
        s.room = info.heaps[i].memoryAllocated + (VkDeviceSize(384) << 20) < info.heaps[i].memoryBudget;
        s.plenty = info.heaps[i].memoryAllocated + (VkDeviceSize(4) << 30) < info.heaps[i].memoryBudget;
      }
  }

  // The write a copy follows can still be on its way to the GPU in another
  // command list, so what was written just before gets copied once more.
  inline bool outdated(uint32_t copied, uint32_t written, uint32_t now) {
    return copied < written || (copied <= written + 3 && now > written + 3);
  }

  // The view to sample instead of a game texture's own. Large textures start
  // with their small mip levels unless they have to be complete.
  inline Rc<DxvkImageView> view(const Rc<DxvkContext>& ctx, const Rc<DxvkImageView>& original, bool complete = false) {
    const Rc<DxvkImage> source = original->image();
    if (!source->stored()) return original;
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    DxvkDevice* device = ctx->getDevice().ptr();
    advance(s, device);
    auto it = s.images.find(source.ptr());
    const bool known = it != s.images.end();
    if (!known || it->second.skipped || it->second.copied != source->writes()) {
      const bool allowed = complete || (s.room && (!s.copiedBytes || s.copiedBytes + source->memSize() <= kBytesPerFrame));
      if (allowed || !known) {
        const DxvkImageCreateInfo& whole = source->info();
        uint32_t skip = 0;
        if (!allowed)
          while (skip + 1 < whole.mipLevels && std::max(whole.extent.width, whole.extent.height) >> skip > kPreviewSize) ++skip;
        DxvkImageCreateInfo info = whole;
        info.stored = false;
        info.extent = source->mipLevelExtent(skip);
        info.mipLevels = whole.mipLevels - skip;
        info.stages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        LocalImage made;
        made.source = source;
        made.local = device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
          DxvkMemoryStats::Category::AppTexture, "kenshi local texture");
        made.local->setHash(source->getHash());
        made.copied = source->writes();
        made.skipped = skip;
        const VkImageAspectFlags aspect = source->formatInfo()->aspectMask;
        for (uint32_t mip = skip; mip < whole.mipLevels; ++mip) {
          const auto at = source->storedAt(mip, 0);
          ctx->copyBufferToImage(made.local, VkImageSubresourceLayers { aspect, mip - skip, 0, info.numLayers }, VkOffset3D {},
            source->mipLevelExtent(mip), source->store(), at.offset, at.rowPitch, 0);
          if (allowed) s.copiedBytes += at.layerPitch * info.numLayers;
        }
        s.transfers = true;
        it = s.images.insert_or_assign(source.ptr(), std::move(made)).first;
      }
    }
    auto& entry = it->second;
    entry.used = s.frame;
    for (const auto& known : entry.views)
      if (known.first == original.ptr()) return known.second.second;
    DxvkImageViewCreateInfo info = original->info();
    const uint32_t end = std::max(info.minLevel + info.numLevels, entry.skipped + 1) - entry.skipped;
    info.minLevel = std::max(info.minLevel, entry.skipped) - entry.skipped;
    info.minLevel = std::min(info.minLevel, end - 1);
    info.numLevels = end - info.minLevel;
    const auto made = device->createImageView(entry.local, info);
    // Holding the original keeps its address from being used again.
    entry.views.push_back({ original.ptr(), { original, made } });
    return made;
  }

  // For the texture lists of the menu, which have no context at hand. Returns
  // nothing the first time, finishCopies() then loads it.
  inline Rc<DxvkImageView> shown(const Rc<DxvkImageView>& original) {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto it = s.images.find(original->image().ptr());
    if (it != s.images.end())
      for (const auto& known : it->second.views)
        if (known.first == original.ptr()) return known.second.second;
    if (s.asked.size() < 8) s.asked.push_back(original);
    return nullptr;
  }

  // Makes finished copies visible to shaders that read them without a binding.
  inline void finishCopies(const Rc<DxvkContext>& ctx) {
    auto& s = state();
    std::vector<Rc<DxvkImageView>> asked;
    {
      std::lock_guard<std::mutex> lock(s.mutex);
      asked.swap(s.asked);
    }
    for (const auto& original : asked) view(ctx, original);
    std::lock_guard<std::mutex> lock(s.mutex);
    if (std::exchange(s.transfers, false)) ctx->recordPendingBarriers();
  }

  // The same for a mesh that is read every frame.
  inline DxvkBufferSlice slice(const Rc<DxvkContext>& ctx, const DxvkBufferSlice& original) {
    if (!original.defined() || !original.buffer()->keptInSystemMemory()) return original;
    const Rc<DxvkBuffer> source = original.buffer();
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    DxvkDevice* device = ctx->getDevice().ptr();
    advance(s, device);
    auto it = s.buffers.find(source.ptr());
    if (it == s.buffers.end() || outdated(it->second.copied, source->lastWrite(), s.frame)) {
      if (!s.room) {
        if (it != s.buffers.end()) s.buffers.erase(it);
        return original;
      }
      DxvkBufferCreateInfo info = source->info();
      info.inSystemMemory = false;
      info.usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      info.stages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
      info.access |= VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
      LocalBuffer made;
      made.source = source;
      made.local = device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
        DxvkMemoryStats::Category::AppBuffer, "kenshi local mesh");
      made.copied = s.frame;
      ctx->copyBuffer(made.local, 0, source, 0, info.size);
      it = s.buffers.insert_or_assign(source.ptr(), std::move(made)).first;
    }
    it->second.used = s.frame;
    return DxvkBufferSlice(it->second.local, original.offset(), original.length());
  }

}
