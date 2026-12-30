#include "../../util/util_kenshi_telemetry.h"
/*
* Copyright (c) 2022-2023, NVIDIA CORPORATION. All rights reserved.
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

#include "dxvk_device.h"
#include "rtx_texture_manager.h"
#include "rtx_texture_owner_census.h"
#include "../../util/thread.h"
#include "../../util/rc/util_rc_ptr.h"
#include "dxvk_context.h"
#include "dxvk_scoped_annotation.h"
#include <chrono>

#include "rtx_asset_data_manager.h"
#include "rtx_bindless_resource_manager.h"
#include "rtx_file_watch.h"
#include "rtx_texture.h"
#include "rtx_io.h"
#include "rtx_staging_ring.h"


namespace dxvk {


  size_t g_streamedTextures_budgetBytes = 0;
  size_t g_streamedTextures_usedBytes   = 0;

  constexpr size_t Megabytes = 1024 * 1024;

  static size_t calcTextureMemoryBudget_Megabytes(DxvkDevice* device);
  
  // Returns current VRAM usage by material textures in bytes
  static size_t calcCurrentTextureUsageBytes(DxvkDevice* device) {
    size_t usageBytes = 0;
    for (uint32_t i = 0; i < device->adapter()->memoryProperties().memoryHeapCount; i++) {
      const bool isDeviceLocal = device->adapter()->memoryProperties().memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
      if (isDeviceLocal) {
        usageBytes += device->getMemoryStats(i).usedByCategory(DxvkMemoryStats::Category::RTXMaterialTexture);
      }
    }
    return usageBytes;
  }
  
  // Returns texture memory budget in bytes
  static size_t calcTextureMemoryBudgetBytes(DxvkDevice* device) {
    return calcTextureMemoryBudget_Megabytes(device) * Megabytes;
  }
  
  // Returns true if current texture VRAM usage exceeds budget
  static bool isOverTextureBudget(DxvkDevice* device) {
    return calcCurrentTextureUsageBytes(device) > calcTextureMemoryBudgetBytes(device);
  }

  static size_t stagingBufferSize_Bytes() {
    return std::max(32, RtxOptions::TextureManager::stagingBufferSizeMiB()) * 1024 * 1024;
  }


#define SAMPLER_FEEDBACK_RELATED_PER_TEX 8


  namespace {

    // A staging buffer slice that holds the data of a single mip.
    struct ReadyToCopyMip {
      DxvkBufferSlice srcBuffer;
      VkExtent3D      mipExtent;
      uint32_t        mipLevel;
    };

    // A range of mips to copy to the 'dstTexture'.
    // So that the Vulkan thread would only call 'vkCmdCopyBufferToImage'.
    struct ReadyToCopy {
      Rc<ManagedTexture>          dstTexture;
      std::vector<ReadyToCopyMip> mips; // TODO: fixed size instead of dynamic std::vector
      uint16_t                    mip_begin;
      uint16_t                    mip_end;
      RtxStagingRing*             stagingbuf;
    };

    // A range of mips to copy to the 'dstTexture'.
    // A specialization for RTXIO.
    struct ReadyToCopy_RTXIO {
      Rc<ManagedTexture>  dstTexture;
      Rc<DxvkImageView>   rtxioDst;
      uint16_t            mip_begin;
      uint16_t            mip_end;
    };


    // Size in bytes required to upload a range of mips for the given asset.
    size_t calcSizeForAsset(
      const AssetData& asset,
      const uint32_t mipLevels_begin,
      const uint32_t mipLevels_end /* non-inclusive */ ) {
      const DxvkFormatInfo* formatInfo = imageFormatInfo(asset.info().format);

      size_t resultSize = 0;
      for (uint32_t level = mipLevels_begin; level < mipLevels_end; ++level) {
        const VkExtent3D levelExtent = util::computeMipLevelExtent(asset.info().extent, level);

        // Align image extent to a full block. This is necessary in
        // case the image size is not a multiple of the block size.
        VkExtent3D elementCount = util::computeBlockCount(levelExtent, formatInfo->blockSize);
        elementCount.depth *= asset.info().numLayers;

        // Allocate staging buffer memory for the image data. The
        // pixels or blocks will be tightly packed within the buffer.
        resultSize += dxvk::align(
          formatInfo->elementSize * util::flattenImageExtent(elementCount),
          CACHE_LINE_SIZE);
      }
      return resultSize;
    }


    // Fill staging buffer with the data from an asset.
    std::vector<ReadyToCopyMip> dmaCopyDataToStaging(
      const DxvkBufferSlice& stagingDst,
      AssetData& asset,
      const uint32_t mipLevels_begin,
      const uint32_t mipLevels_end /* non-inclusive */) {

      assert(mipLevels_begin < mipLevels_end);
      assert(stagingDst.length() >= calcSizeForAsset(asset, mipLevels_begin, mipLevels_end));

      auto readyMips = std::vector<ReadyToCopyMip>{};
      readyMips.reserve(mipLevels_end - mipLevels_begin);

      // Upload data through a staging buffer. Special care needs to
      // be taken when dealing with compressed image formats: Rather
      // than copying pixels, we'll be copying blocks of pixels.
      const DxvkFormatInfo* formatInfo = imageFormatInfo(asset.info().format);

      size_t levelByteOffset = 0;
      for (uint32_t level = mipLevels_begin; level < mipLevels_end; ++level) {
        const void* levelData = asset.data(0, level);
        if (levelData == nullptr) {
          return {};
        }

        const VkExtent3D levelExtent = util::computeMipLevelExtent(asset.info().extent, level);

        // Align image extent to a full block. This is necessary in
        // case the image size is not a multiple of the block size.
        VkExtent3D elementCount = util::computeBlockCount(levelExtent, formatInfo->blockSize);
        elementCount.depth *= asset.info().numLayers;

        const uint32_t pitchPerRow   = elementCount.width * formatInfo->elementSize;
        const uint32_t pitchPerLayer = pitchPerRow * elementCount.height;

        // Allocate staging buffer memory for the image data. The
        // pixels or blocks will be tightly packed within the buffer.
        auto levelByteSize = dxvk::align(
          formatInfo->elementSize * util::flattenImageExtent(elementCount),
          CACHE_LINE_SIZE);

        assert(levelByteOffset % CACHE_LINE_SIZE == 0);
        auto dstSlice = stagingDst.subSlice(levelByteOffset, levelByteSize);


        util::packImageData(
         dstSlice.mapPtr(0),
          levelData,
          elementCount,
          formatInfo->elementSize,
          pitchPerRow,
          pitchPerLayer);
        levelByteOffset += levelByteSize;


        asset.evictCache(0, level);

        readyMips.push_back(ReadyToCopyMip{
          /* .srcBuffer = */ dstSlice,
          /* .mipExtent = */ levelExtent,
          /* .mipLevel  = */ level - mipLevels_begin,
        });
      }

      return readyMips;
    }


    template<
      typename Allocator,
      std::enable_if_t<std::is_same_v<Allocator, RtxStagingRing> || 
                       std::is_same_v<Allocator, DxvkStagingBuffer>, int> = 0
    >
    ReadyToCopy makeStagingForTextureAsset(Allocator& allocator, const Rc<ManagedTexture>& tex) {
      ScopedCpuProfileZone();

      const auto [mip_begin, mip_end] = tex->calcRequiredMips_BeginEnd();

      DxvkBufferSlice stagingDst = allocator.alloc(
        CACHE_LINE_SIZE, 
        calcSizeForAsset(*tex->m_assetData, mip_begin, mip_end)
      );
      if (!stagingDst.defined()) {
        return {};
      }

      auto ready = ReadyToCopy{
        /* .dstTexture = */ tex,
        /* .mips       = */ dmaCopyDataToStaging(stagingDst,
                                                 *tex->m_assetData,
                                                 mip_begin,
                                                 mip_end),
        /* .mip_begin  = */ mip_begin,
        /* .mip_end    = */ mip_end,
        /* .stagingbuf = */ (RtxStagingRing*)(std::is_same_v<Allocator, RtxStagingRing> ? (void*)&allocator : nullptr),
      };

      // Release asset source to keep the number of open file low
      tex->m_assetData->releaseSource();
      return ready;
    }


    const char* makeDebugTextureName(const char* filename) {
      if (filename) {
        const char* lastSlash     = strrchr(filename, '/');
        const char* lastBackslash = strrchr(filename, '\\');
        const char* lastSeparator = (lastSlash > lastBackslash) ? lastSlash : lastBackslash;
        if (lastSeparator) {
          assert(*(lastSeparator + 1) != '\0');
          return lastSeparator + 1;
        }
      }
      return filename;
    }


    Rc<DxvkImageView> allocDeviceImage(
      DxvkDevice* device,
      const Rc<AssetData>& asset,
      DxvkImageCreateInfo desc,
      const uint32_t mipLevels_begin,
      const uint32_t mipLevels_end // non-inclusive
    ) {
      assert(mipLevels_begin < mipLevels_end);
      const uint32_t mipLevels = mipLevels_end - mipLevels_begin;

      desc.extent = util::computeMipLevelExtent(asset->info().extent, mipLevels_begin);
      desc.mipLevels = mipLevels;
      desc.layout = VK_IMAGE_LAYOUT_UNDEFINED;

#ifndef NDEBUG
      const char* debugName = makeDebugTextureName(asset->info().filename);
#else
      const char* debugName = "material texture";
#endif

      Rc<DxvkImage> imgAlloc = device->createImage(
        desc,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
        DxvkMemoryStats::Category::RTXMaterialTexture,
        debugName);

      DxvkImageViewCreateInfo viewInfo{};
      {
        viewInfo.type = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        viewInfo.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.minLevel = 0;
        viewInfo.numLevels = mipLevels;
        viewInfo.minLayer = 0;
        viewInfo.numLayers = desc.numLayers;
        viewInfo.format = desc.format;
      }
      return device->createImageView(imgAlloc, viewInfo);
    }


    void copyStagingToDevice(DxvkContext* ctx,
                             DxvkBarrierSet& execBarriers,
                             DxvkBarrierSet& execAcquires,
                             const ReadyToCopy& ready) {
      Rc<DxvkCommandList> cmd = ctx->getCommandList();

      const Rc<DxvkImage>& image = ready.dstTexture->m_currentMipView->image();

      if (image->info().layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        ctx->changeImageLayout(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      }

      for (const ReadyToCopyMip& level : ready.mips) {

        const auto subresources = VkImageSubresourceLayers{
          VK_IMAGE_ASPECT_COLOR_BIT,
          level.mipLevel,
          0,
          image->info().numLayers,
        };
        assert(image->info().numLayers == ready.dstTexture->m_assetData->info().numLayers); // paranoia

        const auto stagingHandle = level.srcBuffer.getSliceHandle();

        // from DxvkContext::updateImage

        // Prepare the image layout. If the given extent covers
        // the entire image, we may discard its previous contents.
        auto subresourceRange = vk::makeSubresourceRange(subresources);
        {
          subresourceRange.aspectMask = image->formatInfo()->aspectMask;
        }

        ctx->prepareImage(execBarriers, image, subresourceRange);

        if (execBarriers.isImageDirty(image, subresourceRange, DxvkAccess::Write)) {
          execBarriers.recordCommands(cmd);
        }

        // Initialize the image if the entire subresource is covered
        VkImageLayout imageLayoutInitial = image->info().layout;
        VkImageLayout imageLayoutTransfer = image->pickLayout(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

        if (image->isFullSubresource(subresources, level.mipExtent)) {
          imageLayoutInitial = VK_IMAGE_LAYOUT_UNDEFINED;
        }

        if (imageLayoutTransfer != imageLayoutInitial) {
          execAcquires.accessImage(
            image,
            subresourceRange,
            imageLayoutInitial,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            0,
            imageLayoutTransfer,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT);
        }

        execAcquires.recordCommands(cmd);

        // Copy contents of the staging buffer into the image.
        // Since our source data is tightly packed, we do not
        // need to specify any strides.
        VkBufferImageCopy region;
        {
          region.bufferOffset = stagingHandle.offset;
          region.bufferRowLength = 0;
          region.bufferImageHeight = 0;
          region.imageSubresource = subresources;
          region.imageOffset = { 0, 0, 0 };
          region.imageExtent = level.mipExtent;
        }

        cmd->cmdCopyBufferToImage(
          DxvkCmdBuffer::ExecBuffer,
          stagingHandle.handle,
          image->handle(),
          imageLayoutTransfer,
          1,
          &region);

        // Transition image back into its optimal layout
        execBarriers.accessImage(
          image,
          subresourceRange,
          imageLayoutTransfer,
          VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_ACCESS_TRANSFER_WRITE_BIT,
          image->info().layout,
          image->info().stages,
          image->info().access);

        cmd->trackResource<DxvkAccess::Read>(level.srcBuffer.buffer());
      }

      cmd->trackResource<DxvkAccess::Write>(ready.dstTexture->m_currentMipView);
    }


    void flushRtxIo(bool async) {
#ifdef WITH_RTXIO
      if (RtxIo::enabled()) {
        RtxIo::get().flush(async);
      }
#endif
    }


    template<typename T, typename Hasher, typename Predicate>
    void erase_if(std::unordered_set<T, Hasher>& target, Predicate eraseIfTrue) {
      for (auto first = target.begin(), last = target.end(); first != last;) {
        if (eraseIfTrue(*first)) {
          first = target.erase(first);
        } else {
          ++first;
        }
      }
    }


    template<typename T, typename Predicate>
    void erase_ifv(std::vector<T>& target, Predicate eraseIfTrue) {
      auto it = std::remove_if(target.begin(), target.end(), eraseIfTrue);
      auto r = target.end() - it;
      target.erase(it, target.end());
    }

    
    struct RcHasher { size_t operator()(const Rc<ManagedTexture>& s) const { return (size_t)s.ptr(); } };

  } // unnamed namespace


  // AsyncRunner begin


  // Spawns a low-priority thread that loads files, allocates the staging memory for them with a fixed-size allocator,
  // and returns ready-to-copy mip-chains to the Vulkan thread.
  // Enforces strong limits on allocator and amount of textures sent to Vulkan thread, to avoid stutter.
  struct AsyncRunner {

    static constexpr uint32_t MAX_TEXTURE_UPLOADS_PER_FRAME = 32;

    explicit AsyncRunner(const Rc<DxvkDevice>& device)
      : m_ringbuf{ device, stagingBufferSize_Bytes() }
      , m_synchronousAlloc{ device, 4 * Megabytes }
      , m_thread{ dxvk::thread{ [this] { this->asyncLoop(); } } }
    {
      m_thread.set_priority(ThreadPriority::Lowest);
    }

    ~AsyncRunner() {
      if (!m_requiresShutdown.load()) {
        auto l = std::unique_lock{ m_texturesToProcess_mutex };
        m_requiresShutdown.store(true);
        m_texturesToProcess_cond.notify_one();
      }
      if (m_thread.joinable()) {
        m_thread.join();
      }
    }

    AsyncRunner(const AsyncRunner&) = delete;
    AsyncRunner(AsyncRunner&&) noexcept = delete;
    AsyncRunner& operator=(const AsyncRunner&) = delete;
    AsyncRunner& operator=(AsyncRunner&&) noexcept = delete;

    void queueAdd(const Rc<ManagedTexture>& tex, bool allowAsync);
    std::vector<ReadyToCopy> retrieveReadyToUploadTextures();

    dxvk::mutex m_assetInfoMutex{};

  private:
    void asyncLoop(); // boilerplate

  private:
    // has a limited budget, returns nothing if fails
    RtxStagingRing            m_ringbuf;

    // assumed to have an unlimited budget, never fails
    DxvkStagingBuffer         m_synchronousAlloc;

    std::atomic<bool>         m_requiresShutdown;
    dxvk::thread              m_thread;

    dxvk::mutex               m_texturesToProcess_mutex;
    dxvk::condition_variable  m_texturesToProcess_cond;
    std::unordered_set<Rc<ManagedTexture>, RcHasher> m_texturesToProcess; // TODO: remove set?

    dxvk::mutex               m_readyTextures_mutex;
    dxvk::condition_variable  m_readyTextures_cond;
    std::vector<ReadyToCopy>  m_readyTextures;
  };


  void AsyncRunner::queueAdd(const Rc<ManagedTexture>& tex, bool async) {
    assert(tex->m_state == ManagedTexture::State::kQueuedForUpload);
    if (async) {
      assert(!m_requiresShutdown.load());
      auto l = std::unique_lock{ m_texturesToProcess_mutex };
      m_texturesToProcess.emplace(tex);
      m_texturesToProcess_cond.notify_one();
    } else {
      auto l = std::unique_lock{ m_readyTextures_mutex };
      // In CI, we need to overwrite existing ready requests, never wait even a frame for textures that are kQueuedForUpload
      if (!RtxOptions::asyncAssetLoading() && tex->m_state == ManagedTexture::State::kQueuedForUpload) {
        erase_ifv(m_readyTextures, [&tex](const ReadyToCopy& r) { return r.dstTexture == tex; });
        tex->m_state = ManagedTexture::State::kVidMem;
      }
      m_readyTextures.push_back(makeStagingForTextureAsset(m_synchronousAlloc, tex));
      assert(m_readyTextures.back().dstTexture.ptr());
    }
  }


  std::vector<ReadyToCopy> AsyncRunner::retrieveReadyToUploadTextures() {
    auto l = std::unique_lock{ m_readyTextures_mutex };

    std::vector<ReadyToCopy> c = std::move(m_readyTextures);
    m_readyTextures_cond.notify_one();
    return c;
  }


  void AsyncRunner::asyncLoop() {
    env::setThreadName("rtx-texture-async");
    try {
      while (true) {
        if (m_requiresShutdown.load()) {
          break;
        }

        Rc<ManagedTexture> itemToProcess{};
        {
          auto l = std::unique_lock{ m_texturesToProcess_mutex };

          m_texturesToProcess_cond.wait(l, [this]() {
            return !m_texturesToProcess.empty(); // proceed if non-empty
          });

          if (m_requiresShutdown.load()) {
            break;
          }

          if (!m_texturesToProcess.empty()) {
            itemToProcess = std::move(*m_texturesToProcess.begin());
            m_texturesToProcess.erase(m_texturesToProcess.begin());
          }
        }

        if (!itemToProcess.ptr()) {
          continue;
        }

        // wait a bit, to not over-commit texture uploads in a single frame
        {
          auto l = std::unique_lock{ m_readyTextures_mutex };
          m_readyTextures_cond.wait(l, [this]() { return m_readyTextures.size() < MAX_TEXTURE_UPLOADS_PER_FRAME; });
        }

        ReadyToCopy ready;
        {
          {
            // we need to lock, as 'makeStagingForTextureAsset' need to access 'ManagedTexture::m_assetData'
            // which may be modified by other threads (e.g. file hot reload)
            auto lockAssetInfo = std::unique_lock{ m_assetInfoMutex };

            // NOTE: using a ring buffer to alloc staging memory;
            //       it has a high chance of alloc fail -- until other threads return
            //       memory back to the ring buffer (i.e. after finishing staging->vidmem copy)
            ready = makeStagingForTextureAsset(m_ringbuf, itemToProcess);
          }

          while (!ready.dstTexture.ptr()) {
            // alloc failed, retry after wait
            this_thread::yield();

            // repeat
            auto lockAssetInfo = std::unique_lock{ m_assetInfoMutex };
            ready = makeStagingForTextureAsset(m_ringbuf, itemToProcess);
          }
        }

        {
          auto l = std::unique_lock{ m_readyTextures_mutex };
          m_readyTextures.push_back(std::move(ready));
        }
      }
    } catch (const DxvkError& e) {
      Logger::err(str::format("Exception on rtx-texture-async thread!"));
      Logger::err(e.message());
    }
  }


  // AsyncRunner end


  // AsyncRunner_RTXIO begin

  
#ifdef WITH_RTXIO
  // Spawns a separate thread that sends requests to RTXIO library,
  // needed to avoid situations when RTXIO blocks the Vulkan thread (calling thread).
  struct AsyncRunner_RTXIO {
    AsyncRunner_RTXIO(const AsyncRunner_RTXIO&) = delete;
    AsyncRunner_RTXIO(AsyncRunner_RTXIO&&) noexcept = delete;
    AsyncRunner_RTXIO& operator=(const AsyncRunner_RTXIO&) = delete;
    AsyncRunner_RTXIO& operator=(AsyncRunner_RTXIO&&) noexcept = delete;

    
    explicit AsyncRunner_RTXIO(const Rc<DxvkDevice>& device)
      : m_device{ device }
      , m_thread{ dxvk::thread{ [this] { this->asyncLoop(); } } }
      , m_texturesToProcess_count{ 0 }
      , m_requiresSyncFlush{ false }
    {
      m_thread.set_priority(ThreadPriority::Lowest);
    }


    ~AsyncRunner_RTXIO() {
      if (!m_requiresShutdown.load()) {
        auto l = std::unique_lock{ m_texturesToProcess_mutex };
        m_requiresShutdown.store(true);
        m_texturesToProcess_cond.notify_one();
      }
      if (m_thread.joinable()) {
        m_thread.join();
      }
    }


    void syncPoint(bool blockUntilQueueIsEmpty) {
      if (blockUntilQueueIsEmpty) {
        while (m_texturesToProcess_count.load() != 0) {
          _mm_pause();
        }
      }

      if (blockUntilQueueIsEmpty || m_requiresSyncFlush) {
        // If there is any non-async request in flight,
        // dispatch the RTX IO job synchronously
        flushRtxIo(false);
        m_requiresSyncFlush = false;
      }
    }


    void queueAdd(const Rc<ManagedTexture>& tex, bool async) {
      assert(!m_requiresShutdown.load());
      assert(tex->m_state == ManagedTexture::State::kQueuedForUpload);
      if (!async) {
        m_requiresSyncFlush = true;
      }
      auto l = std::unique_lock{ m_texturesToProcess_mutex };
      m_texturesToProcess.emplace(tex);
      m_texturesToProcess_count = uint32_t(m_texturesToProcess.size());
      m_texturesToProcess_cond.notify_one();
    }


    void asyncLoop() {
      env::setThreadName("rtx-texture-async-rtxio");
      try {
        while (true) {
          if (m_requiresShutdown.load()) {
            break;
          }
          if (!RtxIo::enabled()) {
            break;
          }

          Rc<ManagedTexture> itemToProcess{};
          {
            auto l = std::unique_lock{ m_texturesToProcess_mutex };

            while (m_texturesToProcess.empty()) {
              m_texturesToProcess_cond.wait(l);

              l.unlock();
              flushRtxIo(true);
              l.lock();
            }

            if (m_requiresShutdown.load()) {
              break;
            }

            if (!m_texturesToProcess.empty()) {
              itemToProcess = std::move(*m_texturesToProcess.begin());
              m_texturesToProcess.erase(m_texturesToProcess.begin());
              m_texturesToProcess_count = uint32_t(m_texturesToProcess.size());
            }
          }

          const auto [mip_begin, mip_end] = itemToProcess->calcRequiredMips_BeginEnd();
          auto rtxioDst = allocDeviceImage(m_device.ptr(),
                                           itemToProcess->m_assetData,
                                           itemToProcess->imageCreateInfo(),
                                           mip_begin,
                                           mip_end);
          loadTextureRtxIo(itemToProcess, rtxioDst, mip_begin, mip_end);

          {
            auto l = std::unique_lock{ m_waitingList_mutex };
            m_waitingList.push_back(ReadyToCopy_RTXIO{
              /* .dstTexture = */ itemToProcess,
              /* .rtxioDst   = */ rtxioDst,
              /* .mip_begin  = */ mip_begin,
              /* .mip_end    = */ mip_end,
            });
          }
        }
      } catch (const DxvkError& e) {
        Logger::err(str::format("Exception on rtx-texture-async-rtxio thread!"));
        Logger::err(e.message());
      }
    }


    bool finalizeReadyRtxioTextures(DxvkContext* ctx) {
      auto l_canBeRemovedFromWaiting = [ctx](ReadyToCopy_RTXIO& ready) -> bool {
        Rc<ManagedTexture>& tex = ready.dstTexture;
        if (tex->m_state != ManagedTexture::State::kQueuedForUpload) {
          return true;
        }
        if (!RtxIo::get().isComplete(tex->m_completionSyncpt)) {
          return false;
        }
        if (ctx) {
          if (ready.rtxioDst->image()->info().layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            ctx->changeImageLayout(ready.rtxioDst->image(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
          }
        }
        tex->m_currentMipView   = ready.rtxioDst;
        tex->m_currentMip_begin = ready.mip_begin;
        tex->m_currentMip_end   = ready.mip_end;
        tex->m_state = ManagedTexture::State::kVidMem;
        return true;
      };

      assert(dxvk::this_thread::get_id() != m_thread.get_id());
      if (!RtxIo::enabled()) {
        return false;
      }

      {
        auto l = std::unique_lock{ m_waitingList_mutex };

        auto newend = std::remove_if(m_waitingList.begin(),
                                     m_waitingList.end(),
                                     l_canBeRemovedFromWaiting);
        const bool anyPromoted = (newend != m_waitingList.end());
        m_waitingList.erase(newend, m_waitingList.end());

        if (!m_waitingList.empty()) {
          // if anything is being waited, flushRtxIo on m_thread
          m_texturesToProcess_cond.notify_one();
        }
        return anyPromoted;
      }
    }

  private:
    Rc<DxvkDevice>                  m_device;
    std::atomic<bool>               m_requiresShutdown;
    dxvk::thread                    m_thread;

    dxvk::mutex                     m_texturesToProcess_mutex;
    dxvk::condition_variable        m_texturesToProcess_cond;
    std::unordered_set<Rc<ManagedTexture>, RcHasher> m_texturesToProcess; // TODO: remove set?
    std::atomic<uint32_t>           m_texturesToProcess_count;

    dxvk::mutex                     m_waitingList_mutex;
    std::vector<ReadyToCopy_RTXIO>  m_waitingList;

    bool m_requiresSyncFlush; // read-write only from a client thread
  };
#endif


  // AsyncRunner_RTXIO end


  // For each ManagedTexture, keep the data returned by the sampler feedback.
  // It smoothly accumulates the mipcount, trying to avoid spikes,
  // so that it can be further used to request a texture load from a disk.
  struct FeedbackAccum {
    uint32_t  frame;          // Frame when 'mipcount' member was changed.
    uint8_t   recent;         // the max mipcount seen since 'frame'. What remains of 'mipcount' when there's VRAM budget pressure.
    uint8_t   mipcount;       // The max mipcount seen across frames.
  };


  constexpr VkDeviceSize MiBPerGiB = 1024;
  // Remix needs at least two frames to completely evict the demoted textures.
  // After a global texture demotion event, texture manager will delay future texture promotions
  // by this number of frames to make sure the previously used memory is released and there
  // will be no overcommit.
  constexpr uint32_t kPromotionDelayFrames = 2;

  RtxTextureManager::RtxTextureManager(DxvkDevice* pDevice)
    : CommonDeviceObject(pDevice)
    , m_asyncThread{}
    , m_asyncThread_rtxio{}
  {
    m_sf.m_related = new uint16_t[SAMPLER_FEEDBACK_MAX_TEXTURE_COUNT * SAMPLER_FEEDBACK_RELATED_PER_TEX];
    m_sf.m_noisyMipcount = new uint8_t[SAMPLER_FEEDBACK_MAX_TEXTURE_COUNT]{ /* zero-init */ };
    m_sf.m_accumulatedMipcount = new FeedbackAccum[SAMPLER_FEEDBACK_MAX_TEXTURE_COUNT]{ /* zero-init */ };
    m_sf.m_cachedAssetMipcount = new uint8_t[SAMPLER_FEEDBACK_MAX_TEXTURE_COUNT]{ /* zero-init */ };
    m_sf.m_cachedAssetMipBias = new uint8_t[SAMPLER_FEEDBACK_MAX_TEXTURE_COUNT]{ /* zero-init */ };
    m_sf.m_cachedGpubuf = new uint32_t[SAMPLER_FEEDBACK_MAX_TEXTURE_COUNT]; // NO zero-init

    static_assert(SAMPLER_FEEDBACK_INVALID == UINT16_MAX, "must be 0xFF for memset");
    memset(m_sf.m_related, 0xFF, SAMPLER_FEEDBACK_MAX_TEXTURE_COUNT * SAMPLER_FEEDBACK_RELATED_PER_TEX * sizeof(m_sf.m_related[0]));

    FileWatch::get().beginThread(this);
  }

  void RtxTextureManager::startAsync() {
    if (RtxIo::enabled()) {
      m_asyncThread_rtxio = new AsyncRunner_RTXIO{ m_device };
    } else {
      m_asyncThread = new AsyncRunner{ m_device };
    }
  }

  RtxTextureManager::~RtxTextureManager() {
    FileWatch::get().endThread();

    delete m_sf.m_cachedGpubuf;
    delete m_sf.m_cachedAssetMipcount;
    delete[] m_sf.m_cachedAssetMipBias;
    delete m_sf.m_accumulatedMipcount;
    delete m_sf.m_noisyMipcount;
    delete m_sf.m_related;
    delete m_asyncThread;
    delete m_asyncThread_rtxio;
  }

  static ManagedTexture::State processManagedTextureState(ManagedTexture* tex) {
    assert(tex != nullptr);
    if (tex->m_state == ManagedTexture::State::kFailed) {
      tex->requestMips(0);
      return ManagedTexture::State::kFailed;
    }
    return tex->m_state;
  }

  void RtxTextureManager::scheduleTextureLoad(const Rc<ManagedTexture>& texture, bool async, bool forceUnload) {
    if (!texture.ptr()) {
      return;
    }

    const auto managedState = processManagedTextureState(texture.ptr());
    if (managedState == ManagedTexture::State::kQueuedForUpload) {
      // Texture is in the async thread processing queue, leave it
      return;
    }
    // If not forced, we can early-out if mip count is already satisfied
    if (!forceUnload) {
      if (managedState == ManagedTexture::State::kVidMem) {
        // If uploaded to GPU, check if requested amount of mips is the same
        if (texture->hasUploadedMips(texture->m_requestedMips, true)) {
          return;
        }
      }
    }

    if (RtxOptions::alwaysWaitForAsyncTextures()) {
      async = false;
    }

    texture->m_state = ManagedTexture::State::kQueuedForUpload;
    if (m_asyncThread) {
      m_asyncThread->queueAdd(texture, async);
    } else if (m_asyncThread_rtxio) {
      m_asyncThread_rtxio->queueAdd(texture, async);
    } else {
      assert(0);
    }
  }

  void RtxTextureManager::submitTexturesToDeviceLocal(DxvkContext* ctx,
                                                      DxvkBarrierSet& execBarriers,
                                                      DxvkBarrierSet& execAcquires) {
    ScopedCpuProfileZoneN("Textures: upload to device");

    if (m_asyncThread) {
      for (const ReadyToCopy& ready : m_asyncThread->retrieveReadyToUploadTextures()) {
        const Rc<ManagedTexture>& tex = ready.dstTexture;

        tex->m_currentMipView = allocDeviceImage(m_device,
                                                 tex->m_assetData,
                                                 tex->imageCreateInfo(),
                                                 ready.mip_begin,
                                                 ready.mip_end);
        tex->m_currentMip_begin = ready.mip_begin;
        tex->m_currentMip_end   = ready.mip_end;

        copyStagingToDevice(ctx, execBarriers, execAcquires, ready);
        if (ready.stagingbuf) {
          ready.stagingbuf->onSliceSubmitToCmd();
        }

        tex->m_state = ManagedTexture::State::kVidMem;
      }
    } else if (m_asyncThread_rtxio) {
      m_asyncThread_rtxio->syncPoint(RtxOptions::alwaysWaitForAsyncTextures());
      m_asyncThread_rtxio->finalizeReadyRtxioTextures(ctx);
    }
  }

  void RtxTextureManager::addTexture(const TextureRef& inputTexture, uint16_t associatedFeedbackStamp, bool async, uint32_t& textureIndexOut) {
    // If theres valid texture backing this ref, then skip
    if (!inputTexture.isValid()) {
      return;
    }

    // Track this texture to make a linear table for this frame
    textureIndexOut = m_textureCache.track(inputTexture);
    useTexture(textureIndexOut, associatedFeedbackStamp, async);
  }

  void RtxTextureManager::useTexture(uint32_t textureIndex, uint16_t associatedFeedbackStamp, bool async) {
    if (textureIndex >= m_textureCache.getTotalCount()) return;
    const TextureRef& texture = m_textureCache.at(textureIndex);
    if (!texture.isValid()) return;

    const Rc<ManagedTexture>& tex = texture.getManagedTexture();
    if (tex == nullptr) {
      m_gameTextureRetention.touch(textureIndex, texture.getUniqueKey(), m_device->getCurrentFrameId());
      return;
    }

    const auto curframe = m_device->getCurrentFrameId();
    tex->m_frameLastUsed = curframe;

    // If async is not allowed, schedule immediately on this thread, and never demote
    if (!async || RtxOptions::TextureManager::neverDowngradeTextures()) {
      tex->m_canDemote = false;
      tex->requestMips(MAX_MIPS);
      scheduleTextureLoad(tex, false);
      return;
    }

    bool streamableWithVariableMips = m_sf.associate(
      RtxOptions::TextureManager::samplerFeedbackEnable() ? associatedFeedbackStamp : SAMPLER_FEEDBACK_INVALID,
      tex->m_samplerFeedbackStamp
    );
    if (!streamableWithVariableMips) {
      // If mip-specific streaming is NOT possible, then the 'm_frameLastUsed' heuristic is used,
      // i.e. if N frames has passed for a texture that was not used in a scene, then remove it from VRAM.
      tex->m_frameLastUsedWithoutFeedback = curframe;
      return;
    }
    tex->m_frameLastUsedForSamplerFeedback = curframe;
  }

  void RtxTextureManager::keepTextureAlive(uint32_t textureIndex) {
    if (textureIndex >= m_textureCache.getTotalCount()) {
      return;
    }
    const Rc<ManagedTexture>& tex = m_textureCache.at(textureIndex).getManagedTexture();
    m_gameTextureRetention.keepAlive(textureIndex, m_device->getCurrentFrameId());
    if (tex != nullptr) {
      tex->m_frameLastUsed = m_device->getCurrentFrameId();
    }
  }

  void RtxTextureManager::clear() {
    ScopedCpuProfileZone();

    // Only demote textures when we're actually over budget.
    // If we're under budget, there's no reason to demote - keep textures in VRAM
    // so they're ready when the scene returns (e.g., after closing a menu).
    if (isOverTextureBudget(m_device)) {
      manageBudgetWithPriority();
    }

    m_textureCache.clear();
    m_gameTextureRetention.clear();
  }

  void RtxTextureManager::markTerrainTexture(uint32_t index) {
    if (index >= m_textureCache.getTotalCount()) return;
    const auto& texture = m_textureCache.at(index);
    if (texture.isValid() && texture.getManagedTexture() == nullptr)
      m_gameTextureRetention.touch(index, texture.getUniqueKey(), m_device->getCurrentFrameId(), true);
  }

  void RtxTextureManager::collectUnusedTerrainTextures(uint32_t protectionUs) {
    const auto sweepStart = std::chrono::steady_clock::now();
    // Protection must finish atomically on the scene thread. This is a soft total
    // budget; preserve 25us of sweep progress even if marking already exceeded it.
    const auto deadline = sweepStart + std::chrono::microseconds(
      protectionUs < 175u ? 200u - protectionUs : 25u);
    struct Stats { const DxvkDevice* owner = nullptr; uint64_t passes = 0, scanned = 0,
      terrain = 0, other = 0, totalUs = 0, limited = 0; uint32_t maxUs = 0, maxMarkUs = 0; };
    static thread_local Stats stats;
    if (stats.owner != m_device) { stats = {}; stats.owner = m_device; }
    const uint32_t frame = m_device->getCurrentFrameId();
    const uint32_t count = m_textureCache.getTotalCount();
    uint32_t released = 0, scanned = 0, terrainReleased = 0;
    // Caller has marked all retained instances, not just this frame's draws. Age also covers prior-scene
    // history. Exact published views remain owned by their commands until completion; old descriptor sets
    // are not edited.
    for (uint32_t work = 0; work < std::min(count, 1024u) && released < 32u; ++work) {
      if (work && (work % 8u == 0u) && std::chrono::steady_clock::now() >= deadline) break;
      ++scanned;
      if (m_gameTextureRetention.cursor >= count) m_gameTextureRetention.cursor = 0;
      const uint32_t index = m_gameTextureRetention.cursor++;
      const auto& texture = m_textureCache.at(index);
      if (!texture.isValid() || texture.getManagedTexture() != nullptr) continue;
      if (!m_gameTextureRetention.eligible(index, texture.getUniqueKey(), frame)) continue;
      // free() erases both owning copies. Do not pass an alias into its vector.
      const TextureRef retired = texture;
      if (m_gameTextureRetention.slots[index].terrain) ++terrainReleased;
      m_textureCache.free(retired);
      m_gameTextureRetention.forget(index);
      ++released;
    }
    m_gameTextureRetention.released += terrainReleased;
    if (!kenshi_telemetry::enabled()) return;
    const uint32_t sweepUs = uint32_t(std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now() - sweepStart).count());
    ++stats.passes; stats.scanned += scanned; stats.terrain += terrainReleased;
    stats.other += released - terrainReleased; stats.totalUs += uint64_t(protectionUs) + sweepUs;
    stats.maxUs = std::max(stats.maxUs, protectionUs + sweepUs);
    stats.maxMarkUs = std::max(stats.maxMarkUs, protectionUs);
    if (scanned < std::min(count, 1024u)) ++stats.limited;
    if (kenshi_telemetry::enabled() && frame % 600u == 0u) {
      KENSHI_DIAGNOSTIC_INFO(str::format("[CacheMaintenance V780] frame=", frame,
        " phase=textures passes=", stats.passes, " scanned=", stats.scanned,
        " terrainReleased=", stats.terrain, " otherReleased=", stats.other,
        " avgUs=", stats.totalUs / stats.passes, " maxUs=", stats.maxUs,
        " maxMarkUs=", stats.maxMarkUs, " limitedPasses=", stats.limited,
        " scanDeferred=", count - scanned, " cursor=", m_gameTextureRetention.cursor));
      VkDeviceSize appTextures = 0, allocated = 0, used = 0;
      const auto& memory = m_device->adapter()->memoryProperties();
      for (uint32_t i = 0; i < memory.memoryHeapCount; ++i) {
        if (!(memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
        const auto& stats = m_device->getMemoryStats(i);
        appTextures += stats.usedByCategory(DxvkMemoryStats::Category::AppTexture);
        allocated += stats.totalAllocated(); used += stats.totalUsed();
      }
      KENSHI_DIAGNOSTIC_INFO(str::format("[TerrainMemory V776] frame=", frame,
        " textureSlots=", m_textureCache.getActiveCount(), "/", count,
        " terrainSlotsReleased=", m_gameTextureRetention.released,
        " appTexMiB=", appTextures >> 20, " allocatorUsedMiB=", used >> 20,
        " allocatorReservedMiB=", (allocated - std::min(allocated, used)) >> 20));
      // Bounded CPU metadata census. Last use includes retained material roots
      // marked by the caller, so cold is conservative, not proof of sole ownership.
      const auto censusStart = std::chrono::steady_clock::now();
      TextureOwnerCensus census;
      const uint32_t scanned = std::min(count, 8192u);
      for (uint32_t i = 0; i < scanned; ++i) {
        const auto& texture = m_textureCache.at(i);
        if (!texture.isValid() || texture.getManagedTexture() != nullptr) continue;
        const auto* view = texture.getImageView();
        if (!view) continue;
        const bool known = i < m_gameTextureRetention.slots.size()
          && m_gameTextureRetention.slots[i].key == texture.getUniqueKey()
          && frame >= m_gameTextureRetention.slots[i].lastUsed;
        const bool terrain = known && m_gameTextureRetention.slots[i].terrain;
        const bool recent = known && frame - m_gameTextureRetention.slots[i].lastUsed <= 600u;
        census.add(view->image().ptr(), view->image()->memSize(), terrain ? 1u : 2u, recent, known);
      }
      const auto rows = census.summarize();
      const auto censusUs = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - censusStart).count();
      for (uint32_t mask = 1; mask < rows.size(); ++mask) {
        const auto& row = rows[mask];
        if (!row.images) continue;
        KENSHI_DIAGNOSTIC_INFO(str::format("[TextureOwners V779] frame=", frame, " source=direct mask=", mask,
          " images=", row.images, " backingKiB=", row.bytes >> 10,
          " cold600KiB=", row.coldBytes >> 10, " unknownAgeKiB=", row.unknownBytes >> 10));
      }
      KENSHI_DIAGNOSTIC_INFO(str::format("[TextureOwners V779] frame=", frame, " source=direct scanned=", scanned,
        " slots=", count, " complete=", scanned == count, " sampleUs=", censusUs));
      // Optional census only; never retain an Rc in diagnostic state. A shared
      // array is counted once even when dozens of descriptors address slices.
      static const bool ownershipCensus = env::getEnvVar("DXVK_KENSHI_VRAM_OWNERSHIP_DIAGNOSTICS") == "1";
      if (ownershipCensus) {
        struct ImageOwners { VkDeviceSize bytes = 0; bool terrain = false, other = false, recent = false; };
        std::unordered_map<const DxvkImage*, ImageOwners> images;
        for (uint32_t i = 0; i < count; ++i) {
          const auto& texture = m_textureCache.at(i);
          if (!texture.isValid() || texture.getManagedTexture() != nullptr) continue;
          const auto* view = texture.getImageView();
          if (!view) continue;
          auto& image = images[view->image().ptr()];
          image.bytes = view->image()->memSize();
          const bool terrain = i < m_gameTextureRetention.slots.size()
            && m_gameTextureRetention.slots[i].key == texture.getUniqueKey()
            && m_gameTextureRetention.slots[i].terrain;
          image.terrain |= terrain; image.other |= !terrain;
          image.recent |= terrain && !m_gameTextureRetention.eligible(i, texture.getUniqueKey(), frame);
        }
        VkDeviceSize terrainBytes = 0, overlapBytes = 0, coldBytes = 0;
        for (const auto& item : images) {
          const auto& image = item.second;
          if (!image.terrain) continue;
          terrainBytes += image.bytes;
          if (image.other) overlapBytes += image.bytes;
          if (!image.recent) coldBytes += image.bytes;
        }
        KENSHI_DIAGNOSTIC_INFO(str::format("[TerrainMemory V776] census directTerrainImageMiB=", terrainBytes >> 20,
          " otherDirectOverlapMiB=", overlapBytes >> 20, " coldTerrainImageMiB=", coldBytes >> 20,
          " note=overlapping-backings-not-exclusive-or-resident-bytes"));
      }
    }
  }

  void RtxTextureManager::requestHotReload(const Rc<ManagedTexture>& tex) {
    if (!RtxOptions::TextureManager::hotReload()) {
      return;
    }
    if (!m_asyncThread) {
      ONCE(Logger::err("filewatch: hot reload is not available with RTX IO. Only raw native filesystem is supported."));
      return;
    }
    if (!tex.ptr()) {
      return;
    }
    auto lockRequestsList = std::unique_lock{ m_hotreloadMutex };
    m_hotreloadRequests.insert(tex);
  }

  namespace {
    struct FileReadLock {
      explicit FileReadLock(const char* filepath) {
        m_handle = CreateFileA(
          filepath, //
          GENERIC_READ,
          FILE_SHARE_READ, // others can read
          nullptr,
          OPEN_EXISTING,
          FILE_ATTRIBUTE_NORMAL,
          nullptr
        );
      }
      ~FileReadLock() {
        if (m_handle && m_handle != INVALID_HANDLE_VALUE) {
          CloseHandle(m_handle);
        }
      }
      bool otherProcessIsWriting() const {
        return !m_handle || m_handle == INVALID_HANDLE_VALUE;
      }
    private:
      HANDLE m_handle{};
    };
  }

  void RtxTextureManager::processAllHotReloadRequests() {
    if (!RtxOptions::TextureManager::hotReload()) {
      return;
    }
    if (!m_asyncThread) {
      return;
    }
    auto lockRequestsList = std::unique_lock{ m_hotreloadMutex };
    if (m_hotreloadRequests.empty()) {
      return;
    }

    // stall async texture streaming thread while this thread
    // is patching up the file header information ('ManagedTexture::m_assetData')
    auto lockAssetInfo = std::unique_lock{ m_asyncThread->m_assetInfoMutex };

    // iterate destructively
    for (auto it = m_hotreloadRequests.begin(); it != m_hotreloadRequests.end();) {
      const Rc<ManagedTexture>& tex = *it;

      const char* filepath = tex->m_assetData->info().filename;
      if (!filepath || filepath[0] == '\0') {
        it = m_hotreloadRequests.erase(it); // pop request
        continue;
      }

      // try lock the file for reading, to ensure that other processes are not writing into it
      FileReadLock fileReadLock = FileReadLock{ filepath };
      if (fileReadLock.otherProcessIsWriting()) {
        // skip and try to check request in the next frame,
        // i.e. wait for full file write from other process
        // NOTE: this keeps the request in 'm_hotreloadRequests'
        ++it;
        continue;
      }

      // NOTE: FileReadLock opened a file FILE_SHARE_READ, so asset manager's 'fopen' call should succeed
      auto newAssetData = AssetDataManager::get().findAsset(filepath, true);
      if (!newAssetData.ptr()) {
        // file doesn't exist
        it = m_hotreloadRequests.erase(it); // pop request
        continue;
      }

      // replace information about the file
      tex->m_assetData = newAssetData;
      tex->requestMips(0);
      constexpr bool forceUnload = true; // do not check current mip count
      scheduleTextureLoad(tex, false, forceUnload );

      it = m_hotreloadRequests.erase(it); // pop request
    }
  }

  void RtxTextureManager::prepareSamplerFeedback(DxvkContext* ctx) {
    auto& res = ctx->getCommonObjects()->getResources().getRaytracingOutput();

    // reset device-local sampler feedback buffer
    const auto bytesToClear = m_sf.m_idToTexture_count.load() * sizeof(uint32_t);

    // Note: Only clear the buffer when a non-zero clear size is requested (as Vulkan
    // does not allow for zero-sized clears).
    if (bytesToClear != 0) {
      ctx->clearBuffer(
        res.m_samplerFeedbackDevice,
        0, 
        bytesToClear,
        UINT32_MAX  // to find min during the rendering
      );
    }
  }

  void RtxTextureManager::copySamplerFeedbackToHost(DxvkContext* ctx) {
    auto& res = ctx->getCommonObjects()->getResources().getRaytracingOutput();

    const auto frameid = m_device->getCurrentFrameId();

    const auto curframe = frameid % std::size(res.m_samplerFeedbackReadback);
    const auto prevframe = (frameid + (std::size(res.m_samplerFeedbackReadback) - 1)) % std::size(res.m_samplerFeedbackReadback);
    const auto bytesToCopy = m_sf.m_idToTexture_count.load() * sizeof(uint32_t);

    // Note: Only copy the buffer when a non-zero copy size is requested (as Vulkan
    // does not allow for zero-sized copies).
    if (bytesToCopy != 0) {
      ctx->copyBuffer(
        res.m_samplerFeedbackReadback[curframe],
        0,
        res.m_samplerFeedbackDevice,
        0,
        bytesToCopy);
    }

    {
      const uint32_t* gpuAccessedMips_safeToReadOnHost =
        (const uint32_t*)res.m_samplerFeedbackReadback[prevframe]->mapPtr(0); // approximately...

      garbageCollection(gpuAccessedMips_safeToReadOnHost);
    }
  }

  bool SamplerFeedback::associate(uint16_t stampWithList, uint16_t stampToAdd) {
    assert(stampToAdd != SAMPLER_FEEDBACK_INVALID);
    if (stampWithList == SAMPLER_FEEDBACK_INVALID) {
      return false;
    }
    // no need to add to itself
    if (stampWithList == stampToAdd) {
      return true;
    }
    uint16_t* listOfRelatedStamps = &m_related[ptrdiff_t{ stampWithList } * SAMPLER_FEEDBACK_RELATED_PER_TEX];
    for (uint8_t i = 0; i < SAMPLER_FEEDBACK_RELATED_PER_TEX; i++) {
      // if entry exists
      if (listOfRelatedStamps[i] == stampToAdd) {
        return true;
      }
      // add, if not
      if (listOfRelatedStamps[i] == SAMPLER_FEEDBACK_INVALID) {
        listOfRelatedStamps[i] = stampToAdd;
        return true;
      }
    }
    return false;
  }

  uint32_t SamplerFeedback::fetchNoisyMipCounts(const uint32_t* src_gpubuf) {
    uint32_t textureCount;
    {
      auto ls = std::unique_lock{ m_idToTexture_mutex };

      textureCount = uint32_t(m_idToTexture.size());
      if (textureCount == 0) {
        return 0;
      }

      // optimize access to asset's mipcount, to avoid pointer chase via ManagedTexture,
      // improves cache efficiency
      if (m_cachedAssetMipcount_length != textureCount) {
        memset(m_cachedAssetMipcount, 0, textureCount * sizeof(m_cachedAssetMipcount[0]));
        m_cachedAssetMipcount_length = uint32_t(textureCount);
        for (uint32_t stamp = 0; stamp < textureCount; stamp++) {
          const Rc<ManagedTexture>& tex = m_idToTexture[stamp];
          assert(stamp == tex->m_samplerFeedbackStamp);
          if (tex.ptr()) {
            const auto& info = tex->m_assetData->info();
            m_cachedAssetMipcount[stamp] = uint8_t(std::min(info.mipLevels, uint32_t(MAX_MIPS)));
            // The shader reports levels of a 4096 texture. Taken as they
            // are, a 1024 texture would always load two levels too few.
            uint32_t side = std::max(info.extent.width, info.extent.height), bias = 0;
            while (bias < 12 && side < 4096 && side > 0) { side *= 2; ++bias; }
            m_cachedAssetMipBias[stamp] = uint8_t(bias);
          }
        }
      }
    }

    // Shadow memory to reduce random access via DMA
    memcpy(m_cachedGpubuf, src_gpubuf, textureCount * sizeof(uint32_t));

    // Reset to zero to find a max value for each texture in 'src_gpubuf'
    memset(m_noisyMipcount, 0, textureCount * sizeof(m_noisyMipcount[0]));
    for (uint32_t stamp = 0; stamp < textureCount; stamp++) {
      uint8_t newMipCount;
      {
        const uint32_t assetMipCount = m_cachedAssetMipcount[stamp];

        const uint32_t reported = m_cachedGpubuf[stamp], bias = m_cachedAssetMipBias[stamp];
        const uint32_t mipAccessed = std::min(reported > bias ? reported - bias : 0u, assetMipCount);
        newMipCount = uint8_t(assetMipCount - mipAccessed);
      }
      m_noisyMipcount[stamp] = std::max(m_noisyMipcount[stamp], newMipCount);
    }

    // A single stamp can be associated with many other stamps (SAMPLER_FEEDBACK_RELATED_PER_TEX).
    // (Because sampler feedback is decided on an albedo texture,
    // so expand the mip count of albedo onto roughness, emissive and other textures)
    for (uint32_t stamp = 0; stamp < textureCount; stamp++) {
      uint16_t* listOfRelatedStamps = &m_related[stamp * SAMPLER_FEEDBACK_RELATED_PER_TEX];
      if (listOfRelatedStamps[0] == SAMPLER_FEEDBACK_INVALID) {
        continue;
      }
      const auto newMipCount = m_noisyMipcount[stamp];

      for (uint8_t i = 0; i < SAMPLER_FEEDBACK_RELATED_PER_TEX; i++) {
        uint16_t stampOfRelated = listOfRelatedStamps[i];
        if (stampOfRelated == SAMPLER_FEEDBACK_INVALID) {
          break; // end of list
        }
        m_noisyMipcount[stampOfRelated] = std::max(m_noisyMipcount[stampOfRelated], newMipCount);
      }
    }

    static_assert(SAMPLER_FEEDBACK_INVALID == UINT16_MAX, "must be 0xFF for memset");
    memset(m_related, 0xFF, textureCount * SAMPLER_FEEDBACK_RELATED_PER_TEX * sizeof(m_related[0]));

    return textureCount;
  }

#define FRAMES_TO_DETAIN 300

  void SamplerFeedback::accumulateMipCounts(uint32_t len, uint32_t curframe, bool canReset) {
    for (uint32_t stamp = 0; stamp < len; stamp++) {
      FeedbackAccum& accum = m_accumulatedMipcount[stamp];

      const auto new_mipcount = m_noisyMipcount[stamp];

      if (new_mipcount != 0) {
        if (new_mipcount >= accum.mipcount) {
          accum.frame = curframe;
          accum.mipcount = new_mipcount;
          accum.recent = 0;
        }
      }

      accum.recent = std::max(accum.recent, new_mipcount);

      if (canReset) {
        assert(curframe >= accum.frame);
        if (curframe - accum.frame > FRAMES_TO_DETAIN) {
          accum.frame = curframe;
          accum.mipcount = std::min(accum.recent, MAX_MIPS);
          accum.recent = 0;
        }
      }
    }
  }

  void RtxTextureManager::garbageCollection(const uint32_t* gpuAccessedMips) {
    ScopedCpuProfileZone();

    const auto curframe = m_device->getCurrentFrameId();
    const auto numFramesToKeepMaterialTextures = RtxOptions::numFramesToKeepMaterialTextures();

    uint32_t sfTextureCount = m_sf.fetchNoisyMipCounts(gpuAccessedMips);
    m_sf.accumulateMipCounts(sfTextureCount, curframe, m_wasTextureBudgetPressure);
    m_wasTextureBudgetPressure = false;

    
    static auto prioritylist = std::vector<ManagedTexture*>{};
    static auto checkonlyframes = std::vector<ManagedTexture*>{};
    {
      prioritylist.clear();
      checkonlyframes.clear();
      auto ls = std::unique_lock{ m_sf.m_idToTexture_mutex };
      for (const auto& tex : m_sf.m_idToTexture) {
        assert(tex != nullptr);
        if (tex != nullptr && tex->m_canDemote) {
          // One user that cannot report its detail is enough to need all of it.
          const bool blind = tex->m_frameLastUsedWithoutFeedback != UINT32_MAX && curframe - tex->m_frameLastUsedWithoutFeedback < 2;
          if (!blind && (tex->m_frameLastUsedForSamplerFeedback != UINT32_MAX) && (curframe - tex->m_frameLastUsedForSamplerFeedback < 2)) {
            assert(tex->m_samplerFeedbackStamp != SAMPLER_FEEDBACK_INVALID);
            prioritylist.push_back(tex.ptr());
          } else {
            checkonlyframes.push_back(tex.ptr());
          }
        }
      }
    }


    // For no-sampler-feedback textures, don't use the prioritization and budgeting (for now),
    // as we can't predict how draw call textures (sky, terrain, etc) are used
    for (ManagedTexture* tex : checkonlyframes) {
      assert(tex && tex->m_canDemote);
      tex->requestMips(
        (tex->m_frameLastUsed != UINT32_MAX) && (curframe - tex->m_frameLastUsed <= numFramesToKeepMaterialTextures)
        ? MAX_MIPS
        : 0);
      scheduleTextureLoad(tex, true);
    }

    
    // For sampler-feedback textures, make a list, so that the low priority textures are at the end.
    // If full list doesn't fit into the budget, demote the low priority ones.
    {
      const size_t budgetBytes = calcTextureMemoryBudgetBytes(m_device);
      auto mipsAt = [&](const ManagedTexture* tex, uint32_t halvings, uint32_t& allmipcount) {
        assert(tex && tex->m_canDemote && tex->m_samplerFeedbackStamp != SAMPLER_FEEDBACK_INVALID);
        const auto& info = tex->m_assetData->info();
        // for low memory GPUs we should do our best to not blow through all memory, lower the highest quality mip level
        // need to account for textures that dont have more than 1 mip level here too.
        allmipcount = info.mipLevels - ((RtxOptions::lowMemoryGpu() && info.mipLevels > 0) ? 1u : 0u);
        uint32_t tooLarge = 0;
        while (halvings && (std::max(info.extent.width, info.extent.height) >> tooLarge) > (8192u >> halvings)) ++tooLarge;
        return std::min(uint32_t(m_sf.m_accumulatedMipcount[tex->m_samplerFeedbackStamp].mipcount), allmipcount - std::min(tooLarge, allmipcount));
      };
      auto bytesAt = [&](uint32_t halvings) {
        size_t bytes = 0;
        for (const ManagedTexture* tex : prioritylist) {
          uint32_t allmipcount = 0;
          const uint32_t mipc = mipsAt(tex, halvings, allmipcount);
          bytes += calcSizeForAsset(*tex->m_assetData, allmipcount - mipc, allmipcount);
        }
        return bytes;
      };
      // Detail goes at once, and comes back only when there has been room for it for a while.
      static uint32_t halvings = 0, tightAt = 0;
      size_t usedBytes = bytesAt(halvings);
      while (usedBytes > budgetBytes && halvings < 7) {
        usedBytes = bytesAt(++halvings);
        tightAt = curframe;
    }
      if (halvings) {
        if (bytesAt(halvings - 1) > budgetBytes / 100 * 85) tightAt = curframe;
        else if (curframe - tightAt > 120) { usedBytes = bytesAt(--halvings); tightAt = curframe; }
          m_wasTextureBudgetPressure = true;
        }
      for (ManagedTexture* tex : prioritylist) {
        uint32_t allmipcount = 0;
        tex->requestMips(mipsAt(tex, halvings, allmipcount));
        scheduleTextureLoad(tex, true);
      }

      // for debug report
      g_streamedTextures_budgetBytes = budgetBytes;
      g_streamedTextures_usedBytes   = usedBytes;
    }
  }

  void RtxTextureManager::manageBudgetWithPriority() {
    ScopedCpuProfileZone();
    
    const size_t budgetBytes = calcTextureMemoryBudgetBytes(m_device);
    size_t currentUsage = calcCurrentTextureUsageBytes(m_device);
    
    if (currentUsage <= budgetBytes) {
      return;  // Already under budget
    }
    
    auto demoteTexture = [&](ManagedTexture* tex) {
      const uint32_t allmipcount = tex->m_assetData->info().mipLevels;
      const uint32_t currentMips = tex->m_requestedMips.load();
      
      if (currentMips > 0) {
        const size_t oldSize = calcSizeForAsset(*tex->m_assetData, allmipcount - currentMips, allmipcount);
        tex->requestMips(0);
        scheduleTextureLoad(tex, false);
        currentUsage -= oldSize;
        m_wasTextureBudgetPressure = true;
      }
    };
    
    // Demote textures that were previously rendered (old scene textures).
    // Textures with m_frameLastUsed == UINT32_MAX are newly loaded and haven't been
    // rendered yet - these are needed for the incoming scene and should be preserved.
    {
      auto ls = std::unique_lock{ m_sf.m_idToTexture_mutex };
      for (const auto& tex : m_sf.m_idToTexture) {
        if (currentUsage <= budgetBytes) {
          break;
        }
        if (tex != nullptr && tex->m_canDemote && tex->m_frameLastUsed != UINT32_MAX) {
          demoteTexture(tex.ptr());
        }
      }
    }
    
    // Update debug stats
    g_streamedTextures_budgetBytes = budgetBytes;
    g_streamedTextures_usedBytes = currentUsage;
  }

  XXH64_hash_t RtxTextureManager::getUniqueKey() {
    static uint64_t ID;
    XXH64_hash_t key;

    do {
#ifdef _DEBUG
      assert(ID + 1 > ID && "Texture hash key id rollover detected!");
#endif
      ++ID;
      key = XXH3_64bits(&ID, sizeof(ID));
    } while (key == kInvalidTextureKey);

    return key;
  }

  bool warnIfTextureSuboptimal(const AssetData& assetData) {
    const auto& extent = assetData.info().extent;

    // Large textures that have only a single mip level are considered suboptimal since they
    // may cause high pressure on memory and/or cause hitches when loaded at runtime.
    const bool result = (assetData.info().mipLevels == 1) && (extent.width * extent.height >= 512 * 512);
    if (result) {
      Logger::warn(str::format("A suboptimal replacement texture detected: ",
                                    assetData.info().filename,
                                    "! Please make sure all replacement textures have mip-maps."));
    }
    return result;
  }

  // TODO: handle large textures that exceed STAGING_BUDGET (e.g. 8k textures),
  //       at the moment, if this function returns true, the texture will not be considered for texture streaming
  bool WAR_doesAssetFitIntoFixedAllocator(const AssetData& assetData) {
    size_t byteSize = calcSizeForAsset(assetData, 0, assetData.info().mipLevels);
    if (byteSize <= stagingBufferSize_Bytes()) {
      return true;
    }
    Logger::err(str::format(
      "Texture (",
      assetData.info().extent.width,
      "x",
      assetData.info().extent.height,
      ") doesn't fit into STAGING memory for streaming (TEXTURE=",
      byteSize / Megabytes,
      "MB, but STAGING=",
      stagingBufferSize_Bytes() / Megabytes,
      "MB)"
      ". Forcing synchronous upload, disabling texture streaming on: ",
      assetData.info().filename));
    return false;
  }

  Rc<ManagedTexture> RtxTextureManager::preloadTextureAsset(const Rc<AssetData>& assetData,
                                                            ColorSpace colorSpace,
                                                            bool forceLoad) {

    const XXH64_hash_t hash = assetData->hash();

    {
      auto l = std::unique_lock{ m_assetHashToTextures_mutex };

      auto it = m_assetHashToTextures.find(hash);
      if (it != m_assetHashToTextures.end()) {
        // Is this truly the same asset?
        if (it->second->m_assetData->info().matches(assetData->info())) {
          return it->second;
        }

        // Else, clear out the old
        m_assetHashToTextures.erase(it);
      }
    }

    {
      VkFormatProperties properties = m_device->adapter()->formatProperties(assetData->info().format);

      if (!(properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) ||
          !(properties.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_DST_BIT)) {
        std::ostringstream formatStr;
        formatStr << assetData->info().format;

        Logger::err(str::format(
          "Ignoring replacement texture with unsupported format [", formatStr.str(), "]: ",
          assetData->info().filename));
        return {};
      }
    }

    warnIfTextureSuboptimal(*assetData);
    if (m_asyncThread && !WAR_doesAssetFitIntoFixedAllocator(*assetData)) {
      forceLoad = true;
    }

    Rc<ManagedTexture> texture = TextureUtils::createTexture(assetData, colorSpace);
    if (forceLoad) {
      texture->m_canDemote = false;
      texture->requestMips(MAX_MIPS);
      scheduleTextureLoad(texture, false);
    } else {
      texture->m_canDemote = true;
      texture->requestMips(1);
      scheduleTextureLoad(texture, false);
    }

    {
      auto ls = std::unique_lock{ m_sf.m_idToTexture_mutex };

      if (m_sf.m_idToTexture.size() < SAMPLER_FEEDBACK_MAX_TEXTURE_COUNT) {
        texture->m_samplerFeedbackStamp = m_sf.m_idToTexture_count.fetch_add(1);
        m_sf.m_idToTexture.push_back(texture);
      } else {
        assert(0);
        Logger::err("Sampler feedback stamp overflow!");
        texture->m_samplerFeedbackStamp = SAMPLER_FEEDBACK_INVALID;
      }
    }

    {
      FileWatch::get().watchTexture(texture);

      auto l = std::unique_lock{ m_assetHashToTextures_mutex };
      return m_assetHashToTextures.emplace(hash, texture).first->second;
    }
  }

  static size_t calcTextureMemoryBudget_Megabytes(DxvkDevice* device) {
    constexpr int MinBudgetMib = 32;

    if (RtxOptions::TextureManager::fixedBudgetEnable()) {
      return std::max(RtxOptions::TextureManager::fixedBudgetMiB(), MinBudgetMib);
    }


    // How much VRAM is free to use
    VkDeviceSize availableMemorySizeMib = 0;
    const VkPhysicalDeviceMemoryProperties memory = device->adapter()->memoryProperties();
    const DxvkAdapterMemoryInfo memHeapInfo = device->adapter()->getMemoryHeapInfo();
    for (uint32_t i = 0; i < memory.memoryHeapCount; i++) {
      bool isDeviceLocal = memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
      if (!isDeviceLocal) {
        continue;
      }

      VkDeviceSize remixFreeMemMib =
        (device->getMemoryStats(i).totalAllocated() >> 20) -
        (device->getMemoryStats(i).totalUsed() >> 20);

      VkDeviceSize memBudgetMib = memHeapInfo.heaps[i].memoryBudget >> 20;

      VkDeviceSize memUsedMib = (memHeapInfo.heaps[i].memoryAllocated >> 20) - remixFreeMemMib;

      if (memBudgetMib > memUsedMib) {
        availableMemorySizeMib = std::max(memBudgetMib - memUsedMib, availableMemorySizeMib);
      }
    }
    // Cap Remix's own footprint without taking VRAM away from the game.
    //
    // The driver reports the whole device-local heap as available, so the texture
    // budget grows to fill whatever the card has. This bounds what *Remix*
    // allocates - material textures plus its buffers, acceleration structures,
    // micromaps, render targets and replacement geometry - while leaving the rest
    // of the heap to the application's own resources, which are accounted
    // separately and are not touched here.
    VkDeviceSize textureCeilingMib = ~VkDeviceSize(0);
    if (RtxOptions::vramBudgetLimitMiB() > 0) {
      VkDeviceSize remixNonTextureMib = 0;
      for (uint32_t i = 0; i < memory.memoryHeapCount; i++) {
        if (!(memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) {
          continue;
        }
        const DxvkMemoryStats& stats = device->getMemoryStats(i);
        remixNonTextureMib +=
          (stats.usedByCategory(DxvkMemoryStats::Category::RTXBuffer) +
           stats.usedByCategory(DxvkMemoryStats::Category::RTXAccelerationStructure) +
           stats.usedByCategory(DxvkMemoryStats::Category::RTXOpacityMicromap) +
           stats.usedByCategory(DxvkMemoryStats::Category::RTXRenderTarget) +
           stats.usedByCategory(DxvkMemoryStats::Category::RTXReplacementGeometry)) >> 20;
      }

      // Whatever the ceiling leaves after Remix's non-texture allocations is all
      // the textures may claim; if those alone already exceed it, the texture
      // budget collapses to the floor below and textures get demoted.
      const VkDeviceSize limitMib = RtxOptions::vramBudgetLimitMiB();
      textureCeilingMib = limitMib > remixNonTextureMib ? limitMib - remixNonTextureMib : 0;
    }

    if (!device->getCommon()->getResources().isResourceReady()) {
      // Reserve space for various non-texture GPU resources (buffers, etc)

      const auto adaptiveResolutionReservedGPUMemoryMiB =
        static_cast<std::int32_t>(RtxOptions::adaptiveResolutionReservedGPUMemoryGiB() * MiBPerGiB);

      // Note: int32_t used for clamping behavior on underflow.
      availableMemorySizeMib = std::max(static_cast<std::int32_t>(availableMemorySizeMib) - adaptiveResolutionReservedGPUMemoryMiB, 0);
    }


    // How much VRAM is already allocated for existing textures
    VkDeviceSize currentUsageMib = 0;
    for (uint32_t i = 0; i < device->adapter()->memoryProperties().memoryHeapCount; i++) {
      bool isDeviceLocal = device->adapter()->memoryProperties().memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
      if (isDeviceLocal) {
        currentUsageMib += device->getMemoryStats(i).usedByCategory(DxvkMemoryStats::Category::RTXMaterialTexture) >> 20;
      }
    }


    // NOTE: the percentage needs to be a portion of the WHOLE range, not only the available mem
    VkDeviceSize wholeTextureBudgetMib = availableMemorySizeMib + currentUsageMib;


    float percentage = std::clamp(RtxOptions::TextureManager::budgetPercentageOfAvailableVram(), 0, 100) / 100.f;
    // Applied to the result. Taken off the free memory above, the textures in use would count on top
    // of the ceiling, and the budget would follow them up and down.
    return std::max(size_t(std::min(VkDeviceSize(wholeTextureBudgetMib * percentage), textureCeilingMib)), size_t(MinBudgetMib));
  }
}
