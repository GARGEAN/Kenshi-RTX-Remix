// Included inside namespace dxvk. Readbacks use normal command submission and
// a polled completion fence: never flush, wait, rebuild, or invalidate geometry.
namespace terrain_probe_gpu {
  struct Readback { terrain_probe::Stream layout; Rc<DxvkBuffer> buffer; uint64_t address = 0; };
  struct Tile {
    std::shared_ptr<const terrain_probe::Sample> cpu;
    uint64_t instance = 0, owner = 0;
    Matrix4 resolvedObjectToWorld;
    Readback nativePosition, nativeIndex, cachedPosition, cachedIndex;
  };
  struct Batch {
    uint32_t frame = 0, ticket = 0;
    uint64_t bytes = 0, signalValue = 0;
    Rc<sync::Fence> fence = new sync::Fence();
    std::vector<Tile> tiles;
  };
  // Explicitly drained by SceneManager::onDestroy while its device is alive.
  // The empty registry itself must not run a static GPU-resource destructor.
  auto& batches() {
    static auto* registry = new std::map<DxvkDevice*, std::unique_ptr<Batch>>;
    return *registry;
  }
  template<typename Buffer>
  Readback copy(Rc<DxvkContext> ctx, Batch& batch, const Buffer& source, uint32_t count, bool position) {
    Readback r; r.layout = terrain_probe::describe(source, count, position);
    if (!source.defined() || !r.layout.bytes) return r;
    const auto& info = source.buffer()->info();
    if (!(info.usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT)
        || r.layout.offset > info.size || r.layout.bytes > info.size - r.layout.offset
        || r.layout.bytes > terrain_probe::maxBytes - batch.bytes) return r;
    if (info.usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
      r.address = source.buffer()->getDeviceAddress() + r.layout.offset;
    DxvkBufferCreateInfo desc {};
    desc.size = r.layout.bytes;
    desc.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    desc.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT;
    desc.access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
    r.buffer = ctx->getDevice()->createBuffer(desc,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
      DxvkMemoryStats::Category::RTXBuffer, "Kenshi terrain capture readback");
    ctx->copyBuffer(r.buffer, 0, source.buffer(), r.layout.offset, r.layout.bytes);
    batch.bytes += r.layout.bytes;
    return r;
  }
  void capture(Rc<DxvkContext> ctx, const DrawCallState& input, RtInstance* instance, uint64_t owner) {
    const auto sample = terrain_probe::current;
    if (!sample || !instance || !instance->getBlas() || sample->draw != input.drawCallID) return;
    const uint32_t frame = ctx->getDevice()->getCurrentFrameId();
    auto& batch = batches()[ctx->getDevice().ptr()];
    if (!batch) {
      batch = std::make_unique<Batch>(); batch->frame = frame; batch->ticket = sample->ticket;
    }
    if (batch->ticket != sample->ticket || batch->frame != frame || batch->tiles.size() >= terrain_probe::maxTiles) {
      KENSHI_DIAGNOSTIC_INFO(str::format("[TerrainProbe V822] declined pending/cap ticket=", sample->ticket, " draw=", sample->draw));
      return;
    }
    if (terrain_probe::selectedFrame != frame) { terrain_probe::selected.clear(); terrain_probe::selectedFrame = frame; }
    terrain_probe::selected.push_back({instance->getId(), sample->ticket, sample->draw});
    Tile tile; tile.cpu = sample; tile.instance = instance->getId(); tile.owner = owner;
    tile.resolvedObjectToWorld = instance->surface.objectToWorld;
    const auto* blas = instance->getBlas();
    const auto& native = input.getGeometryData();
    const auto& cached = blas->modifiedGeometryData;
    tile.nativePosition = copy(ctx, *batch, native.positionBuffer, native.vertexCount, true);
    tile.nativeIndex = copy(ctx, *batch, native.indexBuffer, native.indexCount, false);
    tile.cachedPosition = copy(ctx, *batch, cached.positionBuffer, cached.vertexCount, true);
    tile.cachedIndex = copy(ctx, *batch, cached.indexBuffer, cached.indexCount, false);
    KENSHI_DIAGNOSTIC_INFO(str::format("[TerrainProbe V822] queued ticket=", sample->ticket,
      " frame=", frame, " sourceFrame=", sample->frame, " draw=", sample->draw,
      " owner=", owner, " instance=", tile.instance, " geometryUpdated=", blas->frameLastUpdated,
      " nativePositionAddress=", tile.nativePosition.address, " nativeIndexAddress=", tile.nativeIndex.address,
      " cachedPositionAddress=", tile.cachedPosition.address, " cachedIndexAddress=", tile.cachedIndex.address,
      " copied=", tile.nativePosition.buffer != nullptr, ",", tile.nativeIndex.buffer != nullptr, ",",
      tile.cachedPosition.buffer != nullptr, ",", tile.cachedIndex.buffer != nullptr,
      " physicalFog=", KenshiOptions::kenshiPhysicalFogVolumes()));
    batch->tiles.push_back(std::move(tile));
    ctx->emitMemoryBarrier(0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
      VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    ctx->signal(batch->fence, ++batch->signalValue);
  }
  void writeStream(std::ofstream& json, const std::string& base, const char* name,
                   const terrain_probe::Stream& s, const void* data, uint32_t vertices, bool position) {
    const std::string file = base + "-" + name + ".bin";
    bool saved = false;
    uint64_t hash = 14695981039346656037ull;
    uint32_t invalid = 0;
    float lo[3] {FLT_MAX, FLT_MAX, FLT_MAX}, hi[3] {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    if (data && s.bytes) {
      std::ofstream output(file, std::ios::binary);
      output.write(static_cast<const char*>(data), s.bytes); output.close(); saved = bool(output);
      const auto* p = static_cast<const uint8_t*>(data);
      for (uint32_t i = 0; i < s.count; ++i) {
        const auto* element = p + uint64_t(i) * s.stride;
        for (uint32_t j = 0; j < s.width; ++j) hash = (hash ^ element[j]) * 1099511628211ull;
        if (position) {
          float xyz[3]; std::memcpy(xyz, element, 12);
          for (uint32_t j = 0; j < 3; ++j) {
            if (!std::isfinite(xyz[j])) ++invalid;
            else { lo[j] = std::min(lo[j], xyz[j]); hi[j] = std::max(hi[j], xyz[j]); }
          }
        } else {
          uint32_t index = 0; std::memcpy(&index, element, s.width);
          if (index >= vertices) ++invalid;
        }
      }
    }
    json << ",\n\"" << name << "\":{\"count\":" << s.count << ",\"stride\":" << s.stride
      << ",\"width\":" << s.width << ",\"format\":" << s.format << ",\"offset\":" << s.offset
      << ",\"bytes\":" << s.bytes << ",\"saved\":" << (saved ? "true" : "false") << "}";
    KENSHI_DIAGNOSTIC_INFO(str::format("[TerrainProbe V822] stream file=", file, " saved=", saved,
      " available=", data != nullptr, " count=", s.count, " stride=", s.stride,
      " canonicalHash=", hash, " invalid=", invalid,
      " min=", lo[0], ",", lo[1], ",", lo[2], " max=", hi[0], ",", hi[1], ",", hi[2]));
  }
  void poll(DxvkDevice* device) {
    auto it = batches().find(device);
    if (it == batches().end()) return;
    const auto& batch = *it->second;
    if (device->getCurrentFrameId() == batch.frame || batch.fence->value() < batch.signalValue) return;
    std::error_code error;
    std::filesystem::create_directories("Screenshots", error);
    for (const auto& tile : batch.tiles) {
      const auto& s = *tile.cpu;
      const std::string base = str::format("Screenshots/terrainProbe-", _getpid(), "-", s.ticket,
        "-f", batch.frame, "-d", s.draw);
      std::ofstream json(base + ".json"); json << std::setprecision(9);
      json << "{\"ticket\":" << s.ticket << ",\"frame\":" << batch.frame << ",\"draw\":" << s.draw
        << ",\"owner\":" << tile.owner << ",\"instance\":" << tile.instance << ",\"topology\":" << s.topology;
      auto array = [&](const char* name, const float* data, uint32_t count) {
        json << ",\n\"" << name << "\":[";
        for (uint32_t i = 0; i < count; ++i) { if (i) json << ','; json << data[i]; }
        json << ']';
      };
      array("origin", s.origin, 3); array("direction", s.direction, 3);
      array("objectToWorld", s.objectToWorld, 16);
      array("resolvedObjectToWorld", &tile.resolvedObjectToWorld[0][0], 16);
      writeStream(json, base, "cpuPosition", s.position, s.position.cpu.empty() ? nullptr : s.position.cpu.data(), s.position.count, true);
      writeStream(json, base, "cpuIndex", s.index, s.index.cpu.empty() ? nullptr : s.index.cpu.data(), s.position.count, false);
      auto write = [&](const char* name, const Readback& r, uint32_t vertices, bool position) {
        writeStream(json, base, name, r.layout, r.buffer != nullptr ? r.buffer->mapPtr(0) : nullptr, vertices, position);
      };
      write("nativePosition", tile.nativePosition, tile.nativePosition.layout.count, true);
      write("nativeIndex", tile.nativeIndex, tile.nativePosition.layout.count, false);
      write("cachedPosition", tile.cachedPosition, tile.cachedPosition.layout.count, true);
      write("cachedIndex", tile.cachedIndex, tile.cachedPosition.layout.count, false);
      json << "\n}\n"; json.close();
      KENSHI_DIAGNOSTIC_INFO(str::format("[TerrainProbe V822] manifest=", base, ".json saved=", bool(json)));
    }
    KENSHI_DIAGNOSTIC_INFO(str::format("[TerrainProbe V822] complete ticket=", batch.ticket,
      " frame=", batch.frame, " tiles=", batch.tiles.size(), " gpuBytes=", batch.bytes));
    batches().erase(it);
  }
  void ordered(DxvkDevice* device, const std::vector<RtInstance*>& instances) {
    const uint32_t frame = device->getCurrentFrameId();
    if (!terrain_probe::active(frame)) return;
    for (const auto& s : terrain_probe::selected) {
      bool found = false;
      for (const auto* instance : instances) if (instance->getId() == s.instance) {
        found = true;
        // Origin repair runs after draw resolution. Persist the final transform
        // used by this frame's AS, not the earlier resolved copy.
        const auto batch = batches().find(device);
        if (batch != batches().end()) for (auto& tile : batch->second->tiles)
          if (tile.instance == s.instance) tile.resolvedObjectToWorld = instance->surface.objectToWorld;
        const auto* blas = instance->getBlas();
        for (size_t i = 0; blas && i < blas->buildGeometries.size() && i < blas->buildRanges.size(); ++i) {
          const auto& t = blas->buildGeometries[i].geometry.triangles;
          const auto& r = blas->buildRanges[i];
          KENSHI_DIAGNOSTIC_INFO(str::format("[TerrainProbe V822] buildInput ticket=", s.ticket,
            " frame=", frame, " draw=", s.draw, " instance=", s.instance, " geometry=", i,
            " vertexAddress=", t.vertexData.deviceAddress, " indexAddress=", t.indexData.deviceAddress,
            " transformAddress=", t.transformData.deviceAddress, " stride=", t.vertexStride,
            " maxVertex=", t.maxVertex, " indexType=", t.indexType, " primitives=", r.primitiveCount,
            " primitiveOffset=", r.primitiveOffset, " firstVertex=", r.firstVertex, " transformOffset=", r.transformOffset));
        }
        break;
      }
      KENSHI_DIAGNOSTIC_INFO(str::format("[TerrainProbe V822] ordered ticket=", s.ticket,
        " frame=", frame, " draw=", s.draw, " instance=", s.instance, " found=", found));
    }
  }
  void destroy(DxvkDevice* device) {
    poll(device);
    if (batches().erase(device)) KENSHI_DIAGNOSTIC_INFO("[TerrainProbe V822] discarded incomplete readback on scene destruction");
  }
}
