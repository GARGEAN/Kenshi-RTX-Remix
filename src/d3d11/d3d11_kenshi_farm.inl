// V821. Included inside dxvk. Only farm_vs enters this adapter; shared skinning
// consumes its output unchanged. Constants/rotation match shipped foliage.hlsl.
namespace kenshi_farm {
  constexpr uint32_t plantCount = 128u;
  constexpr size_t constantsBytes = 4240u;

  static bool plantIndex(float value, uint8_t& result) {
    if (!std::isfinite(value) || value < 0.f || value >= float(plantCount)
     || value != std::floor(value)) return false;
    result = uint8_t(value);
    return true;
  }

  static Matrix4 plantMatrix(const float* data, const float* centre) {
    const float scale = data[4], dx = data[6], dz = data[7];
    // HLSL rows: (dx,0,dz), (0,1,0), (-dz,0,dx).
    Matrix4 matrix;
    matrix[0] = Vector4(dx * scale, 0.f, -dz * scale, 0.f);
    matrix[1] = Vector4(0.f, scale, 0.f, 0.f);
    matrix[2] = Vector4(dz * scale, 0.f, dx * scale, 0.f);
    matrix[3] = Vector4(centre[0] + data[0], centre[1] + data[1] + data[3],
      centre[2] + data[2], 1.f);
    return matrix;
  }

  // The game never initialises the size and height of a plant that has not grown yet, so after loading a save
  // an empty field carries random memory. A rasterizer clips such a plant away; here it would stretch the
  // acceleration structure and slow every ray. Real sizes stay below 3.
  static bool plantPlausible(const float* data) {
    for (uint32_t i = 0; i < 8u; ++i) if (!std::isfinite(data[i])) return false;
    // Random memory can also be a mere hundred times too large, which would cover the whole view.
    if (std::abs(data[0]) > 2000.f || std::abs(data[1]) > 2000.f || std::abs(data[2]) > 2000.f || std::abs(data[3]) > 200.f) return false;
    return std::abs(data[4]) <= 10.f && std::abs(data[6]) <= 1.1f && std::abs(data[7]) <= 1.1f;
  }

  static uint32_t plantColour(float random, const float* colourDeath) {
    const float death = random < 0.f ? 0.f : std::clamp(colourDeath[3], 0.f, 1.f);
    uint32_t bgra = 0xff000000u;
    for (uint32_t channel = 0; channel < 3u; ++channel) {
      const float value = 1.f + (colourDeath[channel] - 1.f) * death + random;
      const uint32_t quantized = uint32_t(std::clamp(value, 0.f, 1.f) * 255.f + 0.5f);
      bgra |= quantized << ((2u - channel) * 8u);
    }
    return bgra;
  }

  static void includePoint(AxisAlignedBoundingBox& box, const Vector3& p) {
    for (uint32_t axis = 0; axis < 3u; ++axis) {
      box.minPos[axis] = std::min(box.minPos[axis], p[axis]);
      box.maxPos[axis] = std::max(box.maxPos[axis], p[axis]);
    }
  }

  static AxisAlignedBoundingBox transformBounds(const AxisAlignedBoundingBox& box,
      const Matrix4& matrix) {
    AxisAlignedBoundingBox result;
    for (uint32_t corner = 0; corner < 8u; ++corner) {
      const Vector4 p((corner & 1u) ? box.maxPos.x : box.minPos.x,
        (corner & 2u) ? box.maxPos.y : box.minPos.y,
        (corner & 4u) ? box.maxPos.z : box.minPos.z, 1.f);
      includePoint(result, (matrix * p).xyz());
    }
    return result;
  }

  struct Entry {
    std::array<uint64_t, 12> key {};
    std::vector<uint8_t> indices;
    std::array<AxisAlignedBoundingBox, plantCount> bounds;
    std::array<uint32_t, plantCount> colours {};
    // CPU-only cache: GPU snapshots belong to the existing per-context helper
    // pool and draw payloads, so TLS teardown cannot outlive their Vulkan device.
    std::vector<uint8_t> attributes;
    uint64_t streamHash = 0;
    uint32_t lastUsed = 0;
  };
  struct Cache {
    const void* owner = nullptr;
    std::unordered_map<uint64_t, Entry> entries;
    size_t bytes = 0;
  };
  static thread_local Cache cache;

  static void sweep(const void* owner, uint32_t frame) {
    if (cache.owner != owner) return;
    for (auto it = cache.entries.begin(); it != cache.entries.end();) {
      if (frame - it->second.lastUsed > 600u) {
        cache.bytes -= it->second.indices.size() * 12u;
        it = cache.entries.erase(it);
      } else ++it;
    }
  }

  // Read existing upload shadows. No GPU readback or writes to game buffers.
  static const uint8_t* stream(const D3D11ContextState& state,
      const D3D11RtxSemantic* semantic, int64_t first, uint32_t count,
      uint32_t elementBytes, uint64_t* key, uint32_t& stride) {
    if (!semantic || semantic->perInstance || first < 0 || count == 0u
     || semantic->inputSlot >= D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT) return nullptr;
    const auto& binding = state.ia.vertexBuffers[semantic->inputSlot];
    if (binding.buffer == nullptr || binding.stride < elementBytes) return nullptr;
    const uint64_t revision = prepared_terrain::revision(binding.buffer.ptr());
    if (revision == UINT64_MAX) return nullptr;
    const auto& desc = *binding.buffer->Desc();
    if (desc.BindFlags & (D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_STREAM_OUTPUT)) return nullptr;
    const uint64_t offset = uint64_t(binding.offset) + uint64_t(first) * binding.stride
      + semantic->byteOffset;
    const uint64_t length = uint64_t(count - 1u) * binding.stride + elementBytes;
    if (offset > desc.ByteWidth || length > desc.ByteWidth - offset) return nullptr;
    key[0] = revision;
    key[1] = binding.buffer->GetVertexShadowRevision();
    key[2] = offset;
    key[3] = binding.stride;
    key[4] = uint32_t(semantic->format);
    stride = binding.stride;
    return static_cast<const uint8_t*>(binding.buffer->GetVertexShadow(size_t(offset), size_t(length)));
  }

  template<typename Allocate>
  static bool prepare(const void* owner, uint32_t frame, const D3D11ContextState& state,
      const D3D11RtxSemantic* position, const D3D11RtxSemantic* plant,
      int64_t first, uint32_t vertices, RasterGeometry& geometry, SkinningData& skin,
      Allocate allocate) {
    if (!position || !plant || vertices == 0u || vertices > 262144u
     || plant->format != VK_FORMAT_R32_SFLOAT
     || (position->format != VK_FORMAT_R32G32B32_SFLOAT
      && position->format != VK_FORMAT_R32G32B32A32_SFLOAT)
     || !geometry.normalBuffer.defined()
     || (geometry.normalBuffer.vertexFormat() != VK_FORMAT_R32G32B32_SFLOAT
      && geometry.normalBuffer.vertexFormat() != VK_FORMAT_R32G32B32A32_SFLOAT)) return false;
    const auto& cb = state.vs.constantBuffers[0];
    if (cb.buffer == nullptr) return false;
    const size_t cbBase = size_t(cb.constantOffset) * 16u;
    const size_t cbEnd = cb.constantCount
      ? std::min(cbBase + size_t(cb.constantCount) * 16u, size_t(cb.buffer->Desc()->ByteWidth))
      : size_t(cb.buffer->Desc()->ByteWidth);
    const auto mapped = cb.buffer->GetMappedSlice();
    if (!mapped.mapPtr || cbBase > cbEnd || constantsBytes > cbEnd - cbBase) return false;
    float constants[1060];
    std::memcpy(constants, static_cast<const uint8_t*>(mapped.mapPtr) + cbBase, sizeof(constants));
    // Colours/death and the only worldMatrix column farm_vs reads.
    for (uint32_t i : { 1024u, 1025u, 1026u, 1027u, 1040u, 1041u, 1042u })
      if (!std::isfinite(constants[i])) return false;

    std::array<uint64_t, 12> key {};
    uint32_t posStride = 0, plantStride = 0;
    const auto* posBytes = stream(state, position, first, vertices, 12u, key.data(), posStride);
    const auto* plantBytes = stream(state, plant, first, vertices, 4u, key.data() + 5u, plantStride);
    if (!posBytes || !plantBytes) return false;
    key[10] = vertices;
    key[11] = prepared_terrain::attributeEpoch.load(std::memory_order_relaxed);
    const uint64_t hash = XXH3_64bits(key.data(), sizeof(key));
    if (cache.owner != owner) { cache = {}; cache.owner = owner; }
    auto found = cache.entries.find(hash);
    if (found != cache.entries.end() && found->second.key != key) return false;
    Entry fresh;
    Entry& entry = found == cache.entries.end() ? fresh : found->second;
    if (found == cache.entries.end()) {
      entry.key = key;
      entry.indices.resize(vertices);
      for (uint32_t i = 0; i < vertices; ++i) {
        float index, p[3];
        std::memcpy(&index, plantBytes + size_t(i) * plantStride, sizeof(index));
        std::memcpy(p, posBytes + size_t(i) * posStride, sizeof(p));
        if (!plantIndex(index, entry.indices[i]) || !std::isfinite(p[0])
         || !std::isfinite(p[1]) || !std::isfinite(p[2])) return false;
        includePoint(entry.bounds[entry.indices[i]], Vector3(p[0], p[1], p[2]));
        entry.streamHash = XXH3_64bits_withSeed(p, sizeof(p), entry.streamHash);
      }
      entry.streamHash = XXH3_64bits_withSeed(entry.indices.data(), vertices, entry.streamHash);
    }

    SkinningData result;
    result.pBoneMatrices.resize(plantCount, Matrix4());
    result.numBones = plantCount;
    result.numBonesPerVertex = 1u; // implicit unit weight; dispatch still requires a weight buffer
    result.minBoneIndex = plantCount;
    std::array<uint32_t, plantCount> colours {};
    AxisAlignedBoundingBox worldBounds;
    uint64_t poseHash = entry.streamHash;
    for (uint32_t i = 0; i < plantCount; ++i) {
      if (!entry.bounds[i].isValid()) continue;
      // Such a plant shrinks to nothing at the farm's centre; the others stay as they are.
      static constexpr float ungrown[8] = { 0.f, 0.f, 0.f, 0.f, 1.e-4f, 0.f, 1.f, 0.f };
      const float* data = plantPlausible(constants + i * 8u) ? constants + i * 8u : ungrown;
      result.minBoneIndex = std::min(result.minBoneIndex, i);
      auto& matrix = result.pBoneMatrices[i];
      matrix = plantMatrix(data, constants + 1040u);
      for (uint32_t c = 0; c < 4u; ++c)
        for (uint32_t r = 0; r < 4u; ++r)
          if (!std::isfinite(matrix[c][r])) return false;
      worldBounds.unionWith(transformBounds(entry.bounds[i], matrix));
      colours[i] = plantColour(data[5], constants + 1024u);
      poseHash = XXH3_64bits_withSeed(&matrix, sizeof(matrix), poseHash);
    }
    if (!worldBounds.isValid() || result.minBoneIndex == plantCount) return false;
    // A colour-only update must also re-interleave the existing geometry.
    result.boneHash = XXH3_64bits_withSeed(colours.data(), sizeof(colours), poseHash);
    result.paletteHash = result.boneHash;

    const size_t bytes = size_t(vertices) * 12u;
    if (entry.attributes.empty() || entry.colours != colours) {
      entry.attributes.resize(bytes);
      auto* output = entry.attributes.data();
      for (uint32_t i = 0; i < vertices; ++i) {
        const float weight = 1.f;
        const uint32_t index = entry.indices[i];
        std::memcpy(output + size_t(i) * 12u, &weight, 4u);
        std::memcpy(output + size_t(i) * 12u + 4u, &index, 4u);
        std::memcpy(output + size_t(i) * 12u + 8u, &colours[index], 4u);
      }
      entry.colours = colours;
    }
    Rc<DxvkBuffer> buffer = allocate(bytes);
    void* output = buffer != nullptr ? buffer->mapPtr(0) : nullptr;
    if (!output) return false;
    std::memcpy(output, entry.attributes.data(), bytes);
    const DxvkBufferSlice slice(buffer, 0, bytes);
    geometry.blendWeightBuffer = RasterBuffer(slice, 0u, 12u, VK_FORMAT_R32_SFLOAT);
    geometry.blendIndicesBuffer = RasterBuffer(slice, 4u, 12u, VK_FORMAT_R8G8B8A8_UINT);
    geometry.color0Buffer = RasterBuffer(slice, 8u, 12u, VK_FORMAT_B8G8R8A8_UNORM);
    geometry.numBonesPerVertex = result.numBonesPerVertex;
    geometry.boundingBox = worldBounds;
    geometry.futureBoundingBox = Future<AxisAlignedBoundingBox>();
    skin = std::move(result);
    entry.lastUsed = frame;
    if (found == cache.entries.end()) {
      while (!cache.entries.empty() && (cache.entries.size() >= 128u || cache.bytes + bytes > (16u << 20))) {
        auto oldest = std::min_element(cache.entries.begin(), cache.entries.end(),
          [](const auto& a, const auto& b) { return a.second.lastUsed < b.second.lastUsed; });
        cache.bytes -= oldest->second.indices.size() * 12u;
        cache.entries.erase(oldest);
      }
      cache.bytes += bytes;
      cache.entries.emplace(hash, std::move(fresh));
    }
    return true;
  }
}
