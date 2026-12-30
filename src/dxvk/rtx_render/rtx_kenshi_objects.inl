// Included in rtx_context.cpp, inside namespace dxvk. Finds objects with a
// broken shape: vertices at absurd distances or that are no numbers. One is
// enough to make the acceleration structure useless. Runs only while the GPU
// cost is measured, and only names them. It reads back what the GPU builds
// from, which can differ from what the game handed over.
namespace kenshi_objects {
  static constexpr float tooFar = 2e6f; // the map is 295,000 wide
  static constexpr size_t mostListed = 12;

  struct Texture {
    uint64_t key = 0; // 0: no texture
    uint32_t width = 0, height = 0;
    Rc<DxvkImage> image;
  };

  // What the same broken object is recognised by, as the game may hand over a new
  // copy of it every frame. Most textures of the game have no content hash.
  static std::vector<uint64_t> brokenKinds; // belongs to the thread that records the frame
  static uint64_t kindOf(const RtInstance& instance) {
    const BlasEntry* blas = instance.getBlas();
    if (!blas) return 0;
    const auto& draw = blas->input;
    const auto& texture = draw.getMaterialData().getColorTexture();
    const bool varies = draw.testCategoryFlags(InstanceCategories::Particle) || draw.testCategoryFlags(InstanceCategories::AnimatedWater)
      || draw.testCategoryFlags(DECAL_CATEGORY_FLAGS);
    const uint64_t parts[] = { draw.programmableVertexShaderBytecodeHash, texture.isValid() ? uint64_t(texture.getUniqueKey()) : 0u,
      varies ? 0u : uint64_t(draw.getGeometryData().indexCount) };
    return XXH3_64bits(parts, sizeof(parts)) | 1u;
  }

  // A strip from the middle of a texture, as the GPU has it. The files of the
  // game are searched for the same bytes.
  struct Sample {
    uint64_t key;
    uint32_t width, height, block, bytes; // of its blocks
    uint32_t row, rows;                   // in blocks
    std::vector<uint8_t> data;
    bool plain() const { // nothing to tell it from others by
      for (size_t i = bytes; i < data.size(); ++i) if (data[i] != data[i - bytes]) return false;
      return true;
    }
  };
  struct Names {
    std::atomic<bool> done { false };
    std::unordered_map<uint64_t, std::vector<std::string>> files;
  };
  // Bytes per block of the formats the game's files have. 0: some other.
  static uint32_t blockBytes(const uint32_t* header, uint32_t dxgi) {
    const auto code = [](const char* c) { return uint32_t(c[0]) | uint32_t(c[1]) << 8 | uint32_t(c[2]) << 16 | uint32_t(c[3]) << 24; };
    if (!(header[20] & 4u)) return header[22] == 32 ? 4u : 0u;
    const uint32_t c = header[21];
    if (c == code("DXT1") || c == code("ATI1") || c == code("BC4U")) return 8;
    if (c == code("DXT2") || c == code("DXT3") || c == code("DXT4") || c == code("DXT5") || c == code("ATI2") || c == code("BC5U")) return 16;
    if (c != code("DX10")) return 0;
    if ((dxgi >= 70 && dxgi <= 72) || (dxgi >= 79 && dxgi <= 81)) return 8;
    if ((dxgi >= 73 && dxgi <= 78) || (dxgi >= 82 && dxgi <= 84) || (dxgi >= 94 && dxgi <= 99)) return 16;
    return (dxgi >= 27 && dxgi <= 32) || (dxgi >= 87 && dxgi <= 93) ? 4u : 0u;
  }
  static bool sameAsDds(std::ifstream& file, const Sample& s, std::vector<uint8_t>& data) {
    uint32_t header[37] {};
    file.clear(); file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(header), 128) || header[0] != 0x20534444u) return false;
    const bool extended = (header[20] & 4u) && header[21] == 0x30315844u;
    if (extended && !file.read(reinterpret_cast<char*>(header + 32), 20)) return false;
    if (blockBytes(header, header[32]) != s.bytes) return false;
    uint64_t at = extended ? 148 : 128;
    // The game may have been told to leave out the finest levels.
    for (uint32_t level = 0, w = header[4], h = header[3]; level < 4 && w >= s.width && h >= s.height; ++level, w = std::max(1u, w / 2), h = std::max(1u, h / 2)) {
      const uint64_t row = uint64_t((w + s.block - 1) / s.block) * s.bytes;
      if (w == s.width && h == s.height) {
        data.resize(s.data.size());
        file.seekg(std::streamoff(at + row * s.row));
        return file.read(reinterpret_cast<char*>(data.data()), data.size()) && data == s.data;
      }
      at += row * ((h + s.block - 1) / s.block);
    }
    return false;
  }
  static bool sameAsPicture(const std::filesystem::path& path, const Sample& s) {
    std::ifstream file(path, std::ios::binary);
    uint8_t h[24];
    if (s.block != 1 || s.bytes != 4 || !file.read(reinterpret_cast<char*>(h), sizeof(h)) || h[0] != 0x89 || h[1] != 'P') return false;
    const auto number = [&](int i) { return uint32_t(h[i]) << 24 | uint32_t(h[i + 1]) << 16 | uint32_t(h[i + 2]) << 8 | h[i + 3]; };
    if (number(16) != s.width || number(20) != s.height) return false;
    file.close();
    std::vector<uint8_t> rgba;
    uint32_t width = 0, height = 0;
    if (!kenshi_world::decodePicture(path, rgba, width, height) || width != s.width || height != s.height) return false;
    const uint8_t* p = rgba.data() + size_t(s.row) * width * 4;
    bool same = true, swapped = true;
    for (size_t i = 0; i + 3 < s.data.size() && (same || swapped); i += 4) {
      same = same && p[i] == s.data[i] && p[i + 1] == s.data[i + 1] && p[i + 2] == s.data[i + 2];
      swapped = swapped && p[i] == s.data[i + 2] && p[i + 1] == s.data[i + 1] && p[i + 2] == s.data[i];
    }
    return same || swapped;
  }
  static void findNames(Names& names, const std::vector<Sample>& samples) {
    namespace fs = std::filesystem;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    std::vector<uint8_t> data;
    for (const char* root : { "data", "mods", "../../workshop/content/233860" }) {
      std::error_code ec;
      for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        if (std::chrono::steady_clock::now() > until) return;
        auto type = it->path().extension().string();
        std::transform(type.begin(), type.end(), type.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        const bool dds = type == ".dds";
        if (!dds && type != ".png") continue;
        std::ifstream file;
        if (dds) file.open(it->path(), std::ios::binary);
        for (const auto& s : samples)
          if (dds ? sameAsDds(file, s, data) : sameAsPicture(it->path(), s)) names.files[s.key].push_back(it->path().generic_u8string());
      }
    }
  }

  class Scan {
  public:
    void start() {
      m_copy = nullptr;
      m_items.clear(); m_seen.clear(); m_placed.clear(); m_broken.clear(); m_widest.clear();
      m_names = nullptr;
      m_samples.clear();
      m_sampling = false;
      m_more = true;
      m_rounds = m_checked = m_unread = 0;
      brokenKinds.clear();
    }
    bool found() const { return !m_broken.empty(); }

    // Once per frame. True when everything has been looked at.
    bool frame(RtxContext& ctx, DxvkDevice& device) {
      if (m_copy != nullptr) {
        if (m_copyFrame == device.getCurrentFrameId() || m_copy->isInUse()) return false;
        if (m_sampling) readSamples(); else read(ctx);
        m_copy = nullptr;
      }
      if (!m_sampling) {
        // Further rounds only for what did not fit into the last one. The game
        // makes some objects anew every frame, so there is always something new.
        if (m_more && ++m_rounds <= 120 && collect(ctx, device)) return false;
        for (const auto& f : m_broken) brokenKinds.push_back(f.kind);
        m_sampling = true;
        if (sample(ctx, device)) return false;
      }
      for (auto* list : { &m_broken, &m_widest }) for (auto& f : *list) f.texture.image = nullptr;
      m_samples.erase(std::remove_if(m_samples.begin(), m_samples.end(), [](const Sample& s) { return s.data.empty() || s.plain(); }), m_samples.end());
      m_names = std::make_shared<Names>();
      std::thread([names = m_names, samples = std::move(m_samples)] { try { findNames(*names, samples); } catch (...) { } names->done = true; }).detach();
      m_samples.clear();
      return true;
    }

    // For the report, once the rest of the measurement is over.
    std::vector<std::string> lines() const {
      std::vector<std::string> out;
      out.push_back(str::format("Objects with a broken shape (over 2 million units away or no numbers): ", m_broken.size(), " of ", m_checked,
        m_unread ? str::format(" (", m_unread, " could not be read)") : std::string()));
      for (const auto& f : m_broken) out.push_back("  " + describe(f));
      out.push_back("Widest of the others, plants and other parts of the direct scene not counted:");
      for (const auto& f : m_widest) out.push_back("  " + describe(f));
      return out;
    }

  private:
    struct Found {
      std::string what;
      uint64_t kind = 0;
      Texture texture;
      float width = 0.f, reach = 0.f;             // reach of the broken vertices
      uint32_t triangles = 0, broken = 0, invalid = 0; // vertices that are no numbers
      bool placed = false;                        // has intact triangles
      float x = 0.f, y = 0.f, z = 0.f, distance = 0.f;
    };
    struct Item {
      Found base;
      VkTransformMatrixKHR place;
      uint32_t stride, vertices, indices;
      bool wide;
      VkDeviceSize vertexAt, indexAt;
    };

    static Found identify(const RtInstance& instance) {
      const BlasEntry& blas = *instance.getBlas();
      const auto& draw = blas.input;
      Found f;
      f.kind = kindOf(instance);
      const auto& texture = draw.getMaterialData().getColorTexture();
      if (const auto* view = texture.getImageView()) {
        const auto extent = view->image()->info().extent;
        f.texture = { uint64_t(texture.getUniqueKey()), extent.width, extent.height, view->image() };
      }
      f.what = kenshi_scene::ownsTransforms(draw.getTransformData().instancesToObject.get()) ? "direct scene"
        : draw.getSkinningState().numBones || draw.hasSkinnedWorldAnchor() ? "character or animal"
        : draw.testCategoryFlags(InstanceCategories::Particle) ? "particles"
        : draw.testCategoryFlags(InstanceCategories::AnimatedWater) ? "water"
        : draw.testCategoryFlags(InstanceCategories::Terrain) ? "ground"
        : draw.testCategoryFlags(DECAL_CATEGORY_FLAGS) ? "decal"
        : "object";
      if (instance.usesUnorderedApproximations()) f.what += " (in the separate structure for dust and decals)";
      char shader[64];
      std::snprintf(shader, sizeof(shader), ", vertex shader %016llx", (unsigned long long)draw.programmableVertexShaderBytecodeHash);
      f.what += shader;
      return f;
    }

    static bool sound(const VkTransformMatrixKHR& m) {
      for (const auto& row : m.matrix) for (float v : row) if (!(std::abs(v) < tooFar)) return false;
      return true;
    }

    // Copies the next part of the scene. False when nothing is left.
    bool collect(RtxContext& ctx, DxvkDevice& device) {
      constexpr VkDeviceSize most = 32u << 20;
      struct Copy { DxvkBufferSlice from; VkDeviceSize to, size; };
      std::vector<Copy> copies;
      VkDeviceSize size = 0;
      m_items.clear();
      m_more = false;
      for (const RtInstance* instance : ctx.getSceneManager().getInstanceTable()) {
        if (instance->isHidden() || instance->isMarkedForGC() || !instance->getVkInstance().mask || !instance->getBlas()) continue;
        const BlasEntry* blas = instance->getBlas();
        const auto& places = blas->input.getTransformData().instancesToObject;
        const bool own = kenshi_scene::ownsTransforms(places.get());
        if (m_placed.insert(instance->getId()).second) {
          ++m_checked;
          uint32_t bad = sound(instance->getVkInstance().transform) ? 0u : 1u;
          if (places) for (const auto& m : *places) for (uint32_t c = 0; c < 4 && bad < 1000000u; ++c)
            if (!(std::abs(m[c].x) < tooFar && std::abs(m[c].y) < tooFar && std::abs(m[c].z) < tooFar)) ++bad;
          if (bad) {
            Found f = identify(*instance);
            f.what += str::format(", ", bad, " broken placements");
            keep(std::move(f), true);
            continue;
          }
        }
        // Meshes of the direct scene come from files and are checked offline.
        if (own || m_seen.count(blas)) continue;
        const auto& g = blas->modifiedGeometryData;
        const auto& p = g.positionBuffer;
        const bool readable = p.defined() && g.vertexCount && p.stride() >= 12 && p.length() > p.offsetFromSlice()
          && (p.vertexFormat() == VK_FORMAT_R32G32B32_SFLOAT || p.vertexFormat() == VK_FORMAT_R32G32B32A32_SFLOAT);
        const uint32_t indexSize = !g.usesIndices() ? 0u : g.indexBuffer.indexType() == VK_INDEX_TYPE_UINT32 ? 4u : 2u;
        const VkDeviceSize vertexBytes = readable ? std::min<VkDeviceSize>(VkDeviceSize(g.vertexCount) * p.stride(), p.length() - p.offsetFromSlice()) : 0;
        const VkDeviceSize indexBytes = indexSize ? std::min<VkDeviceSize>(VkDeviceSize(g.indexCount) * indexSize, g.indexBuffer.length()) : 0;
        const VkDeviceSize bytes = align(vertexBytes, 16) + align(indexBytes, 16);
        if (!readable || bytes > most) { m_seen.insert(blas); ++m_unread; continue; }
        if (size + bytes > most) { m_more = true; continue; } // in one of the next frames
        m_seen.insert(blas);
        Item item { identify(*instance), instance->getVkInstance().transform, p.stride(), uint32_t((vertexBytes + p.stride() - 12) / p.stride()),
          indexSize ? uint32_t(indexBytes / indexSize) : 0u, indexSize == 4u, size, size + align(vertexBytes, 16) };
        copies.push_back({ DxvkBufferSlice(p.buffer(), p.offset() + p.offsetFromSlice(), vertexBytes), item.vertexAt, vertexBytes });
        if (indexBytes) copies.push_back({ DxvkBufferSlice(g.indexBuffer.buffer(), g.indexBuffer.offset(), indexBytes), item.indexAt, indexBytes });
        size += bytes;
        m_items.push_back(std::move(item));
      }
      if (copies.empty()) return false;
      if (!allocate(device, size)) return false;
      for (const auto& c : copies) ctx.copyBuffer(m_copy, c.to, c.from.buffer(), c.from.offset(), c.size);
      submitted(ctx, device);
      return true;
    }

    // Copies a strip of each listed texture. False when there is none.
    bool sample(RtxContext& ctx, DxvkDevice& device) {
      std::vector<std::pair<Rc<DxvkImage>, VkDeviceSize>> images;
      VkDeviceSize size = 0;
      for (const auto* list : { &m_broken, &m_widest }) for (const auto& f : *list) {
        const auto& t = f.texture;
        if (t.image == nullptr || std::any_of(m_samples.begin(), m_samples.end(), [&](const Sample& s) { return s.key == t.key; })) continue;
        const auto* format = imageFormatInfo(t.image->info().format);
        const uint32_t block = format->blockSize.width, bytes = uint32_t(format->elementSize);
        if (format->aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || t.image->info().type != VK_IMAGE_TYPE_2D || t.image->info().sampleCount != VK_SAMPLE_COUNT_1_BIT
          || !((block == 4 && (bytes == 8 || bytes == 16)) || (block == 1 && bytes == 4)) || !(t.image->info().usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) continue;
        const uint32_t row = (t.width + block - 1) / block * bytes, all = (t.height + block - 1) / block;
        Sample s { t.key, t.width, t.height, block, bytes };
        s.rows = std::clamp(65536u / row, 1u, all);
        s.row = (all - s.rows) / 2;
        s.data.resize(size_t(row) * s.rows);
        images.push_back({ t.image, size });
        size += align(VkDeviceSize(s.data.size()), 16);
        m_samples.push_back(std::move(s));
      }
      if (images.empty() || !allocate(device, size)) { m_samples.clear(); return false; }
      for (size_t i = 0; i < images.size(); ++i) {
        const Sample& s = m_samples[i];
        ctx.copyImageToBuffer(m_copy, images[i].second, 0, 0, images[i].first, VkImageSubresourceLayers { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
          VkOffset3D { 0, int32_t(s.row * s.block), 0 }, VkExtent3D { s.width, std::min(s.rows * s.block, s.height - s.row * s.block), 1 });
      }
      submitted(ctx, device);
      return true;
    }
    void readSamples() {
      const auto* data = static_cast<const uint8_t*>(m_copy->mapPtr(0));
      for (auto& s : m_samples) {
        if (!data) { s.data.clear(); continue; }
        std::memcpy(s.data.data(), data, s.data.size());
        data += align(VkDeviceSize(s.data.size()), 16);
      }
    }

    bool allocate(DxvkDevice& device, VkDeviceSize size) {
      DxvkBufferCreateInfo info;
      info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT;
      info.access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
      info.size = size;
      m_copy = device.createBuffer(info, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
        DxvkMemoryStats::Category::RTXBuffer, "Kenshi object check");
      return m_copy != nullptr;
    }
    void submitted(RtxContext& ctx, DxvkDevice& device) {
      ctx.emitMemoryBarrier(0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
      m_copyFrame = device.getCurrentFrameId();
    }

    void read(RtxContext& ctx) {
      const auto* data = static_cast<const uint8_t*>(m_copy->mapPtr(0));
      if (!data) { m_unread += uint32_t(m_items.size()); return; }
      const Vector3 eye = ctx.getSceneManager().getCamera().getPosition();
      const auto& origin = kenshi_origin::state.snapshot.origin; // of the game's moving coordinates
      for (auto& item : m_items) {
        Found& f = item.base;
        const auto& m = item.place.matrix;
        float low[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, high[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
        const uint32_t count = item.indices ? item.indices : item.vertices;
        for (uint32_t t = 0; t + 2 < count; t += 3) {
          float at[3][3];
          bool broken = false, outside = false;
          for (uint32_t k = 0; k < 3; ++k) {
            uint32_t i = t + k;
            if (item.indices) {
              if (item.wide) std::memcpy(&i, data + item.indexAt + size_t(i) * 4, 4);
              else { uint16_t s; std::memcpy(&s, data + item.indexAt + size_t(i) * 2, 2); i = s; }
            }
            if (i >= item.vertices) { outside = true; break; }
            float p[3];
            std::memcpy(p, data + item.vertexAt + size_t(i) * item.stride, sizeof(p));
            for (uint32_t c = 0; c < 3; ++c) {
              const float v = at[k][c] = m[c][0] * p[0] + m[c][1] * p[1] + m[c][2] * p[2] + m[c][3];
              if (std::abs(v) < tooFar) continue;
              broken = true;
              if (std::isfinite(v)) f.reach = std::max(f.reach, std::abs(v)); else ++f.invalid;
            }
          }
          if (outside) continue;
          ++f.triangles;
          if (broken) { ++f.broken; continue; }
          for (const auto& v : at) for (uint32_t c = 0; c < 3; ++c) { low[c] = std::min(low[c], v[c]); high[c] = std::max(high[c], v[c]); }
        }
        if (low[0] <= high[0]) {
          f.placed = true;
          f.width = std::max({ high[0] - low[0], high[1] - low[1], high[2] - low[2] });
          const float x = (low[0] + high[0]) * .5f, y = (low[1] + high[1]) * .5f, z = (low[2] + high[2]) * .5f;
          f.distance = length(Vector3(x, y, z) - eye);
          f.x = x + origin[0]; f.y = y + origin[1]; f.z = z + origin[2];
        }
        const bool broken = f.broken != 0;
        keep(std::move(f), broken);
      }
      m_items.clear();
    }

    void keep(Found&& f, bool broken) {
      auto& list = broken ? m_broken : m_widest;
      list.push_back(std::move(f));
      if (!broken) std::sort(list.begin(), list.end(), [](const Found& a, const Found& b) { return a.width > b.width; });
      if (list.size() > mostListed) list.pop_back();
    }

    std::string describe(const Found& f) const {
      std::string s = f.what;
      char text[192];
      if (f.texture.key) {
        s += str::format(", texture ", f.texture.width, "x", f.texture.height);
        const auto it = m_names && m_names->done ? m_names->files.find(f.texture.key) : decltype(m_names->files.end()) {};
        if (!m_names || !m_names->done) s += " (its file is still being looked for)";
        else if (it == m_names->files.end()) s += " (no file has this picture)";
        else {
          s += " " + it->second.front();
          if (it->second.size() > 1) s += str::format(" (the same picture is in ", it->second.size() - 1, " other files)");
        }
      }
      if (f.broken) {
        std::snprintf(text, sizeof(text), ", %u of %u triangles broken, up to %.2g units, %u coordinates are no numbers", f.broken, f.triangles, f.reach, f.invalid);
        s += text;
      } else if (f.triangles) s += str::format(", ", f.triangles, " triangles");
      if (f.placed) {
        std::snprintf(text, sizeof(text), ", %.0f wide at %.0f, %.0f, %.0f, %.0f from the camera", f.width, f.x, f.y, f.z, f.distance);
        s += text;
      }
      return s;
    }

    Rc<DxvkBuffer> m_copy;
    uint32_t m_copyFrame = 0, m_rounds = 0, m_checked = 0, m_unread = 0;
    std::vector<Item> m_items;
    std::unordered_set<const void*> m_seen;
    std::unordered_set<uint64_t> m_placed;
    std::vector<Found> m_broken, m_widest;
    std::vector<Sample> m_samples;
    bool m_sampling = false, m_more = true;
    std::shared_ptr<Names> m_names;
  };
}

bool kenshi_scene::leftOut(const RtInstance& instance) {
  if (!KenshiOptions::kenshiLeaveOutBroken() || kenshi_objects::brokenKinds.empty()) return false;
  const auto& kinds = kenshi_objects::brokenKinds;
  return std::find(kinds.begin(), kinds.end(), kenshi_objects::kindOf(instance)) != kinds.end();
}
