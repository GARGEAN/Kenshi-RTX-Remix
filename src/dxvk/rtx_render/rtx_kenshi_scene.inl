// Scatter, landmarks and buildings from the generated world, submitted as GPU
// instances. Included by rtx_scene_manager.cpp. Everything here runs on the
// scene worker except kenshi_world::World, which has its own thread.
namespace kenshi_scene {
  using namespace kenshi_direct;
  namespace world = kenshi_world;
  namespace fs = std::filesystem;
  using Clock = std::chrono::steady_clock;

  struct Shape {
    RasterGeometry geometry;
    uint64_t hash = 0;
  };

  struct Item {
    std::shared_ptr<const world::Model> model;
    RasterGeometry geometry;
    std::optional<MaterialData> material; // object materials
    uint64_t materialHash = 0;            // the same in every session, unlike the hash of its textures
    LegacyMaterialData terrain;           // landscape blend materials
    float originY = 0.f;
    bool ready = false, usable = false;
    std::shared_ptr<const world::Transforms> transforms;
    std::unique_ptr<DrawCallState> prepared;
    uint32_t submitted = 0; // the last frame it was, its geometry goes a frame later
    // Who holds it in the ray tracing scene, and for how many frames in a row
    // it has been submitted there with nothing changed.
    uint64_t identity = 0;
    uint32_t owner = 0, unchanged = 0;
    Shaping shaping;
    bool shown = false, leaving = false;
    // Plants and rocks: the list by area, which of the groups are drawn, and their places.
    std::shared_ptr<const world::Groups> groups;
    uint32_t firstGroup = 0;
    std::vector<uint8_t> drawn;
    std::shared_ptr<const std::vector<uint32_t>> places;
    bool unseen = false; // Parts of hidden floors, there for light only
  };

  // What the game last showed of a building. The files say what should stand
  // there, the game's own draws always win.
  struct Track {
    std::vector<uint32_t> seen;
    std::vector<uint8_t> hidden, misses;
    uint32_t lastSeen = 0;
    float absent = 0.f;
    // Which moving parts are shown at rest: none, only the small ones, or all.
    enum Rest : uint8_t { Unknown, Native, Small, All } rest = Unknown;
    uint8_t unseen = 0;
    int above = 4; // The lowest floor the game hides because of the chosen one, 4 for none, 0 on a hidden roof
    int listed = 4; // The same by the game's own list
    uint8_t doubt = 0; // frames in which the list named nothing, but whole floors were missing
    bool instanced = false;  // The game draws it as instances, not as single objects
    bool unfinished = false; // It is being taken down. The game shows that itself
  };

  // A part of a windmill or fan that turns. It is an object of its own, so that
  // the renderer knows how it moves.
  struct Turning {
    std::shared_ptr<const world::Building> building;
    uint32_t part = 0;
    std::unique_ptr<DrawCallState> prepared;
    std::array<float, 12> pose {};
  };

  struct Scene {
    SceneManager* owner = nullptr;
    std::unordered_map<const world::Mesh*, Shape> shapes;
    std::unordered_map<std::string, TextureRef> textures;
    std::vector<std::unique_ptr<Item>> items;
    std::unordered_map<const void*, Item*> owned; // lists and the item of each
    std::shared_ptr<const world::Selection> active, pending;
    std::shared_ptr<const structure::Catalog> catalog, drawn;
    std::unordered_map<const world::Building*, Track> tracks;
    std::vector<uint8_t> instanced; // by model: the game was seen drawing it as an instance
    std::unordered_map<int, Clock::time_point> zones; // last native draw
    std::unordered_set<uint64_t> counted; // kinds of parts that look alike, seen with all of them drawn
    std::vector<uint32_t> landscape, buildings; // items to draw
    std::map<const world::Mesh*, std::unique_ptr<Item>> unseen; // what hidden floors keep light out with
    struct Covered { std::shared_ptr<const world::Building> building; int above; std::vector<world::Cover> covers; bool used; };
    std::vector<Covered> covered; // these, by building
    std::shared_ptr<const kenshi_direct::Floors> floors; // as last applied
    std::shared_ptr<const kenshi_direct::Floors> asked;  // as last given to the generator
    bool closedRooms = false;
    std::vector<uint32_t> warming; // items of the next selection, out of sight
    bool buildingsDirty = true;
    const void* arranged = nullptr; // the catalog the building lists were made from
    Clock::time_point arrangedAt {};
    uint32_t hiddenParts = 0, visibleParts = 0, unseenParts = 0, settings = 0;
    Clock::time_point lastUpdate {}, lastRaise {};
    world::View requested {};
    bool haveRequest = false;
    bool arriving = false; // jumped somewhere else, not everything is loaded
    bool ground = false;   // all of the ground is loaded
    bool grass = false, landscapeReady = false;
    bool blend = KenshiTerrainOptions::biomeBlend();
    world::Sight sight;
    uint32_t listed = 0;   // plants and rocks with a place in the ray tracing scene
    std::vector<const world::Building*> mills;     // buildings with parts that turn
    std::vector<const world::Building*> spinning;  // of these, near enough to see it. Sorted
    std::vector<Turning> turning;                  // their parts that are drawn
    std::map<std::array<float, 5>, double> turned; // how far each kind has turned
    double clock = 0.;
    float vane = 0.f;                              // where windmills face, follows the wind slowly
    bool vaneKnown = false;
  };
  static thread_local std::unique_ptr<Scene> scene;
  static thread_local ReplacementInstance* lastSubmitted = nullptr; // by submitDrawState
  static thread_local bool observed = false; // something wants to see every submission of this frame
  // Deliberately not destroyed at process exit, where its thread is already
  // gone. Turning the feature off deletes it.
  static world::World* generator = nullptr;

  bool ownsTransforms(const void* ptr) {
    return scene && ptr && scene->owned.count(ptr) != 0;
  }

  const Shaping* shaping(const void* ptr) {
    if (!scene || !ptr) return nullptr;
    const auto it = scene->owned.find(ptr);
    return it != scene->owned.end() ? &it->second->shaping : nullptr;
  }

  std::shared_ptr<const std::vector<uint32_t>> places(const void* ptr) {
    if (!scene || !ptr) return nullptr;
    const auto it = scene->owned.find(ptr);
    return it != scene->owned.end() ? it->second->places : nullptr;
  }

  SeenBy seenBy(const void* ptr) {
    if (!scene || !ptr || !scene->closedRooms) return SeenBy::All;
    const auto it = scene->owned.find(ptr);
    if (it == scene->owned.end()) return SeenBy::All;
    return it->second->unseen ? SeenBy::Light : it->second->model->pane ? SeenBy::Camera : SeenBy::All;
  }

  static void publish(std::shared_ptr<const Supply> supply) {
    std::atomic_store(&available, std::move(supply));
  }

  static void reset(SceneManager* owner) {
    if (!scene || scene->owner != owner) return;
    publish(nullptr);
    scene.reset();
    published.store(Counts {});
  }

  // The ray tracing scene was emptied. What was loaded here still holds.
  static void cleared(SceneManager* owner) {
    if (!scene || scene->owner != owner) return;
    publish(nullptr);
    for (auto& item : scene->items) if (item) item->prepared.reset();
    for (auto& entry : scene->unseen) entry.second->prepared.reset();
    scene->tracks.clear();
    if (generator && scene->drawn) {
      generator->open({}, true);
      scene->asked.reset();
      scene->catalog.reset();
    }
    scene->zones.clear();
    scene->drawn = nullptr;
    scene->buildingsDirty = true;
    published.store(Counts {});
  }

  static void stop(SceneManager* owner) {
    reset(owner);
    delete std::exchange(generator, nullptr);
  }

  static Shape* shape(Scene& s, DxvkDevice* device, const std::shared_ptr<const world::Mesh>& mesh) {
    auto& entry = s.shapes[mesh.get()];
    if (entry.hash) return &entry;
    // Colours belong in the same vertex. In a stream of their own, Remix puts
    // both together on the CPU instead of just copying them on the GPU.
    const bool coloured = !mesh->colours.empty();
    const uint32_t stride = uint32_t(sizeof(world::Vertex)) + (coloured ? 4u : 0u);
    const size_t vb = mesh->vertices.size() * stride, ib = mesh->indices.size() * 4;
    const size_t indices = align(vb, 256);
    DxvkBufferCreateInfo info {};
    info.size = align(indices + ib, 256);
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT
      | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
      | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
    info.access = VK_ACCESS_TRANSFER_WRITE_BIT;
    // Read once, when the ray tracing geometry is made from it.
    const auto buffer = device->createBuffer(info, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
      DxvkMemoryStats::Category::RTXBuffer, "Kenshi direct mesh");
    if (buffer == nullptr) return nullptr;
    auto* data = static_cast<uint8_t*>(buffer->mapPtr(0));
    if (!coloured) std::memcpy(data, mesh->vertices.data(), vb);
    else for (size_t i = 0; i < mesh->vertices.size(); ++i) {
      std::memcpy(data + i * stride, &mesh->vertices[i], sizeof(world::Vertex));
      std::memcpy(data + i * stride + sizeof(world::Vertex), &mesh->colours[i], 4);
    }
    std::memcpy(data + indices, mesh->indices.data(), ib);

    auto& g = entry.geometry;
    const DxvkBufferSlice vertices(buffer, 0, vb);
    g.positionBuffer = RasterBuffer { vertices, 0, stride, VK_FORMAT_R32G32B32_SFLOAT };
    g.normalBuffer = RasterBuffer { vertices, 12, stride, VK_FORMAT_R32G32B32_SFLOAT };
    g.texcoordBuffer = RasterBuffer { vertices, 24, stride, VK_FORMAT_R32G32_SFLOAT };
    g.indexBuffer = RasterBuffer { DxvkBufferSlice(buffer, indices, ib), 0, 4, VK_INDEX_TYPE_UINT32 };
    if (coloured) g.color0Buffer = RasterBuffer { vertices, 32, stride, VK_FORMAT_B8G8R8A8_UNORM };
    g.vertexCount = uint32_t(mesh->vertices.size());
    g.indexCount = uint32_t(mesh->indices.size());
    g.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    g.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; // OGRE's index order
    for (int k = 0; k < 3; ++k) {
      g.boundingBox.minPos[k] = mesh->lower[k];
      g.boundingBox.maxPos[k] = mesh->upper[k];
    }
    entry.hash = XXH3_64bits_withSeed(mesh->indices.data(), ib, XXH3_64bits(mesh->vertices.data(), mesh->vertices.size() * sizeof(world::Vertex))) | 1u;
    return &entry;
  }

  static TextureRef texture(Scene& s, DxvkDevice* device, const std::string& path, bool keep = false) {
    if (path.empty()) return {};
    auto& entry = s.textures[path];
    if (entry.isValid()) return entry;
    const auto asset = AssetDataManager::get().findAsset(fs::u8path(path).string());
    if (asset == nullptr) return {};
    // Cutout masks must stay complete for their opacity micromaps.
    const auto managed = device->getCommon()->getTextureManager().preloadTextureAsset(asset, ColorSpace::AUTO, keep);
    if (managed != nullptr) entry = TextureRef { managed };
    return entry;
  }

  static uint32_t materialSettings() {
    return uint32_t(KenshiOptions::kenshiNormalMaps()) | uint32_t(KenshiOptions::kenshiNormalInvertGreen()) << 1
      | uint32_t(KenshiOptions::kenshiGameMetalness()) << 2 | uint32_t(KenshiOptions::kenshiObjectGlossMultiplier() > 0.f) << 3
      | uint32_t(KenshiOptions::honourGameCullMode()) << 4;
  }

  // Same inputs the bridge recovers from the game's object shaders.
  static bool objectMaterial(Scene& s, DxvkDevice* device, Item& item) {
    const auto& model = *item.model;
    const bool grass = model.family == world::Grass; // clips on its own alpha
    const TextureRef diffuse = texture(s, device, model.diffuse, grass);
    if (!diffuse.isValid()) return false;
    const bool normals = KenshiOptions::kenshiNormalMaps();
    auto mat = LegacyMaterialData::createDefault();
    mat.setAlbedoOpacityTexture(diffuse);
    if (!grass && (normals || model.threshold)) {
      const TextureRef normal = texture(s, device, model.normal, model.threshold != 0);
      if (normal.isValid()) {
        if (normals) mat.setNormalTexture(normal);
        // The game clips on normal.a and keeps gloss in diffuse.a.
        if (model.threshold) mat.setSecondaryTexture(normal);
      } else if (model.threshold) return false;
    }
    const bool dual = model.mode == world::Mode::Dual || model.mode == world::Mode::DualTriplanar;
    if (dual) {
      const TextureRef second = texture(s, device, model.diffuse2);
      if (!second.isValid()) return false;
      mat.setSecondaryTexture(second);
    }
    if (KenshiOptions::kenshiGameMetalness()) {
      const TextureRef metal = texture(s, device, model.metal);
      if (metal.isValid()) mat.setMetallicTexture(metal);
      else mat.setMetallicConstant(0.f);
    }
    if (grass) mat.setRoughnessConstant(1.f);
    if (model.gloss > 0.f && KenshiOptions::kenshiObjectGlossMultiplier() > 0.f) mat.setRoughnessConstant(model.gloss);
    mat.setUseLegacyAlphaState(false);
    mat.setIgnoreAlphaChannel(!model.threshold);
    if (model.threshold) {
      mat.setAlphaTestType(AlphaTestType::kGreaterOrEqual);
      mat.setAlphaTestReferenceValue(model.threshold);
    }
    item.material.emplace(mat);
    auto& out = *item.material;
    item.materialHash = materialSettings();
    for (const auto* path : { &model.diffuse, &model.normal, &model.metal, &model.diffuse2, &model.normal2, &model.metal2 })
      item.materialHash = XXH3_64bits_withSeed(path->data(), path->size(), item.materialHash + 1u);
    const uint32_t rest[] = { uint32_t(model.mode), uint32_t(model.threshold) | uint32_t(model.twoSided) << 8 | uint32_t(grass) << 9, model.dust };
    const float numbers[] = { model.gloss, model.tile[0], model.tile[1] };
    item.materialHash = XXH3_64bits_withSeed(rest, sizeof(rest), item.materialHash);
    item.materialHash = XXH3_64bits_withSeed(numbers, sizeof(numbers), item.materialHash) | 1u;
    if (dual) {
      out.setKenshiDualTextureSet(true);
      if (normals) out.setKenshiDualNormalTexture(texture(s, device, model.normal2));
      if (KenshiOptions::kenshiGameMetalness()) out.setKenshiDualMetalTexture(texture(s, device, model.metal2));
    }
    out.setUseSecondaryTextureForOpacity(model.threshold != 0 && !grass);
    out.setKenshiGlossInAlpha(model.gloss > 0.f);
    if (normals && !grass) {
      out.setKenshiNormalEncoding(1u);
      if (KenshiOptions::kenshiNormalInvertGreen()) out.setKenshiCharacterHairChannels(1u << 9u);
    }
    if (model.dust) {
      auto channel = [&](int shift) { return float((model.dust >> shift) & 255u) / 255.f; };
      out.setKenshiDustColour(Vector4(channel(16), channel(8), channel(0), 1.f));
      out.setKenshiDustNoiseTexture(texture(s, device, fs::absolute("data/materials/Turbulent.dds").u8string()));
    }
    return true;
  }

  static bool terrainLayers(Scene& s, DxvkDevice* device, const world::Biome& biome,
      std::array<TextureRef, 6>& layers, std::array<TextureRef, 6>& normals, std::array<Vector2, 6>& scales) {
    for (uint32_t i = 0; i < 6; ++i) {
      // A biome without a layer falls back to its ground texture.
      layers[i] = texture(s, device, biome.layers[i].empty() ? biome.layers[0] : biome.layers[i]);
      if (!layers[i].isValid()) return false;
      normals[i] = texture(s, device, biome.normals[i]);
      scales[i] = Vector2(biome.scales[i][0], biome.scales[i][1]);
    }
    return true;
  }

  // One material per biome and region, as in the game. The ground adds the
  // biomes that blend into it.
  static bool terrainMaterial(Scene& s, DxvkDevice* device, Item& item) {
    const auto& model = *item.model;
    const bool ground = model.mode == world::Mode::Ground;
    const auto biome = generator->biome(model.biome);
    const auto maps = generator->regionMaps(model.region);
    if (!biome) return false;
    const TextureRef colour = texture(s, device, model.fineMaps ? maps.fineColour : maps.colour);
    const TextureRef overlay = texture(s, device, model.fineMaps ? maps.fineOverlay : maps.overlay);
    if (!colour.isValid() || !overlay.isValid()) return false;
    LegacyMaterialData& mat = item.terrain;
    mat = LegacyMaterialData {};
    SceneManager::setKenshiMaterialColour(mat, colour);
    std::array<TextureRef, LegacyMaterialData::kKenshiTerrainLayerCount> normals = {};
    if (!terrainLayers(s, device, *biome, mat.kenshiTerrainLayers, normals, mat.kenshiTerrainLayerScales)) return false;
    constexpr float unit = .0002f;
    const float x = float(model.region % world::regionCount) * world::regionSize - 147456.f - 18.f;
    const float z = float(model.region / world::regionCount) * world::regionSize - 147456.f - 18.f;
    mat.kenshiTerrainBlend = ground ? 1 : 2;
    mat.kenshiTerrainDetailScale = Vector2(36900.f * unit, 36900.f * unit);
    mat.kenshiTerrainDetailOffset = Vector2(x * unit, z * unit);
    mat.kenshiTerrainOverlay = overlay;
    mat.kenshiTerrainSlopeMin = Vector4(biome->slopeMin[0], biome->slopeMin[1], 0.f, 0.f);
    mat.kenshiTerrainSlopeMax = Vector4(biome->slopeMax[0], biome->slopeMax[1], 0.f, 0.f);
    mat.kenshiTerrainSlopeBlend = Vector4(biome->slopeBlend[0], biome->slopeBlend[1], 0.f, 0.f);
    const auto& m = biome->overlayMult;
    mat.kenshiTerrainOverlayMult = Vector4(m[0], m[1], m[2], m[3]);
    mat.kenshiTerrainBrightnessFix = biome->brightness;
    mat.kenshiTerrainHeightWarp = Vector2(biome->warp[0], biome->warp[1]);
    const auto& f = biome->fade;
    SceneManager::registerKenshiTerrainNormals(mat, normals, Vector4(f[0], f[1], f[2], f[3]));
    if (!ground || !model.channels || !KenshiTerrainOptions::biomeBlend()) return true;
    const TextureRef blend = texture(s, device, generator->blendMap());
    if (!blend.isValid()) return false;
    std::array<LegacyMaterialData::KenshiTerrainBiomeSet, LegacyMaterialData::kKenshiTerrainBiomeSetCount> sets = {};
    uint64_t key = model.channels;
    for (size_t i = 0; i < sets.size() && model.neighbours[i] >= 0; ++i) {
      const auto other = generator->biome(model.neighbours[i]);
      auto& set = sets[i];
      if (!other || !terrainLayers(s, device, *other, set.layers, set.normals, set.layerScales)) return false;
      set.slopeMin = Vector4(other->slopeMin[0], other->slopeMin[1], 0.f, 0.f);
      set.slopeMax = Vector4(other->slopeMax[0], other->slopeMax[1], 0.f, 0.f);
      set.slopeBlend = Vector4(other->slopeBlend[0], other->slopeBlend[1], 0.f, 0.f);
      set.overlayMult = Vector4(other->overlayMult[0], other->overlayMult[1], other->overlayMult[2], other->overlayMult[3]);
      set.brightnessFix = other->brightness;
      set.textureFade = Vector4(other->fade[0], other->fade[1], other->fade[2], other->fade[3]);
      set.heightWarp = Vector2(other->warp[0], other->warp[1]);
      for (uint32_t k = 0; k < 6; ++k) {
        const uint64_t pair[2] = { set.layers[k].getUniqueKey(), set.normals[k].isValid() ? set.normals[k].getUniqueKey() : 0u };
        key = XXH3_64bits_withSeed(pair, sizeof(pair), key);
        key = XXH3_64bits_withSeed(&set.layerScales[k], sizeof(Vector2), key);
      }
      for (const Vector4* v : { &set.slopeMin, &set.slopeMax, &set.slopeBlend, &set.overlayMult, &set.textureFade }) key = XXH3_64bits_withSeed(v, sizeof(Vector4), key);
      const float rest[3] = { set.brightnessFix, set.heightWarp.x, set.heightWarp.y };
      key = XXH3_64bits_withSeed(rest, sizeof(rest), key);
    }
    key |= 1u;
    SceneManager::registerKenshiTerrainBiomeSets(mat, key, sets);
    mat.kenshiTerrainBiomeKey = key;
    mat.kenshiTerrainBiomeBlend = blend;
    mat.kenshiTerrainBlendChannelMask = model.channels;
    mat.kenshiTerrainBiomeScale = Vector2(5000.f / 294912.f, 5000.f / 294912.f);
    mat.kenshiTerrainBiomeOffset = Vector2(.5f, .5f);
    return true;
  }

  // The geometry of a model. Models can share a mesh, so each has an identity of its own for tracking.
  static void describe(Item& item, const Shape& source, uint64_t identity) {
    auto& g = item.geometry = source.geometry;
    g.opacityMicromapLayout = item.model->opacity;
    // Some parts of hidden floors are only one-sided, and no light may pass from either side.
    g.cullMode = !item.unseen && !item.model->twoSided && KenshiOptions::honourGameCullMode() ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    const uint64_t position = XXH3_64bits_withSeed(&source.hash, 8, identity);
    g.hashes[HashComponents::Indices] = XXH3_64bits_withSeed(&source.hash, 8, position);
    g.hashes[HashComponents::VertexPosition] = position;
    g.hashes[HashComponents::VertexTexcoord] = position;
    g.hashes[HashComponents::GeometryDescriptor] = XXH3_64bits_withSeed(&g.vertexCount, 4, g.indexCount);
    g.hashes[HashComponents::VertexLayout] = g.color0Buffer.defined() ? XXH3_64bits("KDS5-P3N3T2C4", 13) : XXH3_64bits("KDS1-P3N3T2", 11);
    g.hashes.precombine();
  }

  // Loads one model. Returns false only if it has to be tried again.
  static void load(Scene& s, DxvkDevice* device, uint32_t index) {
    auto& item = *s.items[index];
    item.ready = true;
    item.usable = false;
    try {
      const Shape* source = shape(s, device, item.model->mesh);
      if (!source) return;
      if (item.model->mode == world::Mode::Terrain || item.model->mode == world::Mode::Ground ? !terrainMaterial(s, device, item) : !objectMaterial(s, device, item)) return;
      describe(item, *source, 0x4b44530000000000ull + index + (uint64_t(item.model->region + 1) << 32));
      item.usable = true;
    } catch (const std::exception& e) {
      Logger::warn(str::format("[Kenshi direct] model ", index, ": ", e.what()));
    }
  }

  // Lists of the same mesh keep their ray tracing geometry to themselves.
  static void separate(RasterGeometry& geometry, uint64_t seed) {
    auto& hashes = geometry.hashes;
    const uint64_t position = XXH3_64bits_withSeed(&hashes[HashComponents::VertexPosition], 8, seed);
    hashes[HashComponents::Indices] = XXH3_64bits_withSeed(&position, 8, hashes[HashComponents::Indices]);
    hashes[HashComponents::VertexPosition] = position;
    hashes[HashComponents::VertexTexcoord] = position;
    hashes.precombine();
  }

  static void assign(Scene& s, Item& item, std::shared_ptr<const world::Transforms> transforms) {
    if (item.transforms == transforms) return;
    if (item.transforms) s.owned.erase(item.transforms.get());
    item.transforms = std::move(transforms);
    item.unchanged = 0;
    item.groups.reset();
    item.places.reset();
    item.drawn.clear();
    if (item.transforms) s.owned.insert_or_assign(item.transforms.get(), &item);
    if (!item.transforms) item.prepared.reset();
  }

  static void assign(Scene& s, uint32_t index, std::shared_ptr<const world::Transforms> transforms) {
    assign(s, *s.items[index], std::move(transforms));
  }

  static void stopWarming(Scene& s, const world::Selection* next) {
    if (s.warming.empty()) return;
    std::unordered_set<uint32_t> wanted;
    if (next) for (const auto& batch : next->batches) wanted.insert(batch.model);
    s.warming.erase(std::remove_if(s.warming.begin(), s.warming.end(), [&](uint32_t index) {
      if (wanted.count(index)) return false;
      if (s.items[index]) assign(s, index, nullptr);
      return true;
    }), s.warming.end());
  }

  // Everything new would have its ray tracing geometry built in the frame that
  // first shows it. So it is submitted ahead of that, a little per frame, as a
  // speck below the ground. Returns whether all of it has been.
  static bool warm(Scene& s, uint32_t frame) {
    constexpr uint32_t trianglesPerFrame = 80000, itemsPerFrame = 10;
    uint32_t triangles = 0, count = 0;
    bool done = true;
    for (const auto& batch : s.pending->batches) {
      auto& item = *s.items[batch.model];
      if (!item.usable || item.transforms) continue; // drawn already, or on its way
      done = false;
      if (count >= itemsPerFrame || triangles >= trianglesPerFrame) break;
      ++count;
      triangles += item.geometry.indexCount / 3;
      Matrix4 speck;
      for (int k = 0; k < 3; ++k) speck[k][k] = .001f;
      const auto& at = batch.transforms->front()[3];
      speck[3] = Vector4(at.x, -500.f, at.z, 1.f);
      assign(s, batch.model, std::make_shared<const world::Transforms>(world::Transforms { speck }));
      s.warming.push_back(batch.model);
    }
    // The last ones are built in the frame that submits them.
    for (uint32_t index : s.warming) done &= s.items[index]->submitted + 1 >= frame && s.items[index]->submitted != 0;
    return done;
  }

  // Grass and ground are kept for as long as the generator knows them. The
  // camera often comes back to where it was a moment ago.
  static void drop(Scene& s, uint32_t index) {
    auto& item = s.items[index];
    assign(s, index, nullptr);
    item->shown = item->leaving = false;
    item->shaping = Shaping {};
    if ((item->model->family != world::Grass && item->model->family != world::Ground) || generator->model(index) == item->model) return;
    s.shapes.erase(item->model->mesh.get());
    item.reset();
  }

  // The height of every patch of grass follows the camera, see Fade::up.
  static void raiseGrass(Scene& s, const Vector3& eye, InstanceManager& manager) {
    // A patch that comes or goes too late to be out of sight, or whose
    // neighbour does, still takes its time.
    constexpr float perSecond = 2.5f;
    const auto now = Clock::now();
    const float passed = std::min(.1f, std::chrono::duration<float>(now - s.lastRaise).count());
    s.lastRaise = now;
    bool dropped = false;
    for (uint32_t& index : s.landscape) {
      auto& item = *s.items[index];
      if (item.model->family != world::Grass) continue;
      auto& shape = item.shaping;
      const world::Fade::Slope to = item.leaving ? world::Fade::Slope { 0.f } : shape.fade.slope(eye.x, eye.z);
      auto& at = shape.now;
      shape.before = at;
      const float off = std::max(std::abs(to.up - at.up), shape.fade.half * (std::abs(to.x - at.x) + std::abs(to.z - at.z)));
      const float part = off > passed * perSecond && !s.arriving ? passed * perSecond / off : 1.f;
      at.up += (to.up - at.up) * part;
      at.x += (to.x - at.x) * part;
      at.z += (to.z - at.z) * part;
      shape.gone = !(at.highest(shape.fade.half) > .002f);
      if (item.leaving && shape.gone) {
        drop(s, index);
        index = UINT32_MAX;
        dropped = true;
      }
    }
    if (!dropped) return;
    s.landscape.erase(std::remove(s.landscape.begin(), s.landscape.end(), UINT32_MAX), s.landscape.end());
    manager.notifySceneChanged();
  }

  // Loads what a new selection needs, a little per frame. The current one stays
  // on screen until the new one is complete. After a jump there is nothing
  // worth keeping nearby, so the new place fills in as it loads.
  static void adopt(Scene& s, DxvkDevice* device, const Vector3& eye, InstanceManager& manager) {
    constexpr int arrivingMs = 8, movingMs = 2; // per frame
    if (s.active) {
      const float dx = eye.x - s.active->view.x, dz = eye.z - s.active->view.z;
      s.arriving = s.arriving || dx * dx + dz * dz > 2500.f * 2500.f;
    }
    if (auto latest = generator->selection(); latest && latest != s.active && latest != s.pending) {
      s.pending = std::move(latest);
      stopWarming(s, s.pending.get());
    }
    if (!s.pending) return;
    const float reach = *std::max_element(s.pending->view.range.begin(), s.pending->view.range.begin() + world::Buildings);
    const float useful = std::min(s.arriving ? 2500.f : 6500.f, reach);
    if (s.pending->complete < useful) {
      stopWarming(s, nullptr);
      s.pending.reset();
      return;
    }
    const auto start = Clock::now();
    bool complete = true;
    auto need = [&](uint32_t index) {
      if (index >= s.items.size()) s.items.resize(size_t(index) + 64);
      if (!s.items[index]) {
        auto model = generator->model(index);
        if (!model) { complete = false; return; }
        s.items[index] = std::make_unique<Item>();
        s.items[index]->model = std::move(model);
      }
      if (s.items[index]->ready) {
        // A rock's ground map can turn out to be another region's. Grass and
        // ground reuse the places of patches that were left behind.
        auto& item = *s.items[index];
        if (item.model->region < 0 && item.model->family != world::Grass) return;
        auto model = generator->model(index);
        if (!model || model == item.model) return;
        if (item.model->mesh != model->mesh) {
          if (Clock::now() - start > std::chrono::milliseconds(s.arriving ? arrivingMs : movingMs)) { complete = false; return; }
          s.shapes.erase(item.model->mesh.get());
        }
        if (item.leaving) { // its last moments do not matter any more
          assign(s, index, nullptr);
          item.shown = item.leaving = false;
        }
        item.model = std::move(model);
        item.prepared.reset();
        load(s, device, index);
        return;
      }
      if (Clock::now() - start > std::chrono::milliseconds(s.arriving ? arrivingMs : movingMs)) { complete = false; return; }
      load(s, device, index);
    };
    for (size_t i = 0; i < s.pending->batches.size(); ++i) {
      need(s.pending->batches[i].model);
      // The ground comes first in the list. Never show part of it.
      if (!complete && i < s.pending->parts[world::Ground]) return;
    }
    const bool newStructures = s.pending->structures && (!s.catalog || s.catalog->source != s.pending->structures);
    if (newStructures)
      for (const auto& building : s.pending->structures->buildings)
        for (const auto& part : building->parts) need(part.model);
    if (!s.arriving && s.active && (!complete || !warm(s, device->getCurrentFrameId()))) return;
    bool ground = s.pending->ground && s.pending->view.range[world::Ground] > 0.f;
    bool grass = !s.pending->nativeGrass && s.pending->view.range[world::Grass] > 0.f;
    bool landscape = s.pending->coverage != nullptr;
    for (const auto& batch : s.pending->batches) {
      const auto& item = s.items[batch.model];
      if (!item || !item->ready || item->usable) continue;
      if (item->model->family == world::Ground) ground = false;
      else if (item->model->family == world::Grass) grass = false;
      else landscape = false;
    }
    // Keep the old selection until the bridge has stopped rejecting native draws.
    if (s.active && worker.supply && ((!ground && worker.supply->ground)
        || (!grass && worker.supply->grass) || (!landscape && worker.supply->coverage))) {
      s.ground &= ground;
      s.grass &= grass;
      s.landscapeReady &= landscape;
      return;
    }
    s.warming.clear(); // all of them are part of what follows

    const bool first = !s.active;
    s.active = s.pending;
    s.landscape.clear();
    s.ground = ground;
    s.grass = grass;
    s.landscapeReady = landscape;
    std::vector<uint8_t> used(s.items.size());
    for (const auto& batch : s.active->batches) {
      if (!s.items[batch.model] || !s.items[batch.model]->usable) {
        if (s.items[batch.model] && s.items[batch.model]->model->family == world::Ground) s.ground = false;
        continue;
      }
      used[batch.model] = 1;
      assign(s, batch.model, batch.transforms);
      s.landscape.push_back(batch.model);
      auto& item = *s.items[batch.model];
      item.shaping.fade = batch.fade;
      item.groups = batch.groups;
      item.firstGroup = batch.firstGroup;
      if (item.model->family != world::Grass) continue;
      if (!item.shown) {
        item.shaping.now = s.arriving || first ? batch.fade.slope(eye.x, eye.z) : world::Fade::Slope { 0.f };
      }
      item.shown = true;
      item.leaving = false;
    }
    for (uint32_t i = 0; i < s.items.size(); ++i) {
      if (!s.items[i] || used[i] || s.items[i]->model->family == world::Buildings) continue;
      auto& item = *s.items[i];
      if (item.model->family == world::Grass && item.shown && item.transforms && !s.arriving && !item.shaping.gone) {
        item.leaving = true;
        s.landscape.push_back(i);
        continue;
      }
      drop(s, i);
    }
    manager.notifySceneChanged();
    if (!complete) return;
    s.pending.reset();
    s.arriving = false;

    const auto& structures = s.active->structures;
    if (!structures || structures->buildings.empty() || !(s.active->view.range[world::Buildings] > 0.f)) s.catalog = nullptr;
    else if (newStructures) {
      auto made = std::make_shared<structure::Catalog>();
      made->device = device;
      made->x = s.active->view.x;
      made->z = s.active->view.z;
      made->range = s.active->view.range[world::Buildings];
      made->build(structures, [&](uint32_t index) { return s.items[index]->usable ? s.items[index]->model->mesh.get() : nullptr; });
      s.catalog = std::move(made);
    }
  }

  // Takes plants and rocks that cannot be seen off the list of the ray tracing
  // scene. Their lists stay as they are, only the places in them that are drawn
  // change.
  static void leaveOut(Scene& s, DxvkDevice* device, const RtCamera& camera, const std::array<float, 3>& origin, InstanceManager& manager) {
    s.listed = 0;
    if (!s.active || !s.active->crowd) return;
    const bool on = KenshiOptions::kenshiDirectLeaveOut();
    // Only our own ground is known exactly.
    const bool hills = KenshiOptions::kenshiDirectHills() && s.ground && worker.supply && worker.supply->ground;
    world::SightView view;
    std::array<Vector4, 4> sides;
    view.focal = RtxPointInstancerSystem::viewSides(camera, device->getCommon()->getResources().getTargetDimensions(), sides);
    const auto eye = camera.getPosition();
    for (int c = 0; c < 3; ++c) view.eye[c] = eye[c] + origin[c];
    for (int k = 0; k < 4; ++k)
      view.planes[k] = { sides[k].x, sides[k].y, sides[k].z, sides[k].w - sides[k].x * origin[0] - sides[k].y * origin[1] - sides[k].z * origin[2] };
    view.offscreenPixels = on ? KenshiOptions::kenshiDirectOffscreenPixels() : 0.f;
    view.keep = std::max(KenshiOptions::kenshiDirectKeepDistance(), 0.f);
    view.hills = hills;
    // In steps of a degree, so that the sun's own movement does not make every
    // frame a new one. Lower means longer shadows.
    constexpr float degree = float(M_PI) / 180.f;
    const float sun = RtxOptions::sunElevation(), rotation = std::round(RtxOptions::sunRotation()) * degree;
    const float elevation = sun > 0.f ? std::max(std::floor(sun), .5f * std::min(sun, 1.f)) * degree : 0.f;
    view.shadowReach = RtxPointInstancerSystem::shadowReach(elevation);
    if (elevation > 0.f) {
      const float away = 1.4f / std::tan(std::min(elevation, 1.5f)); // more than on flat ground, for ground that falls away
      view.shadow = { -std::sin(rotation) * away, -std::cos(rotation) * away };
    } else view.shadowAround = 2.5f;
    const bool changed = s.sight.update(s.active->crowd, s.active->skyline, view);
    bool different = false;
    for (uint32_t index : s.landscape) {
      auto& item = *s.items[index];
      if (!item.groups || !item.transforms) continue;
      const auto& groups = *item.groups;
      const uint8_t* wanted = s.sight.wanted.data() + item.firstGroup;
      if ((changed || item.drawn.size() != groups.size()) && (item.drawn.size() != groups.size() || std::memcmp(item.drawn.data(), wanted, groups.size()) != 0)) {
        item.drawn.assign(wanted, wanted + groups.size());
        size_t count = 0;
        for (size_t i = 0; i < groups.size(); ++i) if (wanted[i]) count += groups[i].count;
        if (count == item.transforms->size()) item.places.reset();
        else {
          auto made = std::make_shared<std::vector<uint32_t>>();
          made->reserve(std::max<size_t>(count, 1));
          for (size_t i = 0; i < groups.size(); ++i)
            if (wanted[i]) for (uint32_t k = 0; k < groups[i].count; ++k) made->push_back(groups[i].first + k);
          // One always stays, for the opacity micromap that is made from it.
          if (made->empty()) made->push_back(0);
          item.places = std::move(made);
        }
        different = true;
      }
      s.listed += uint32_t(item.places ? item.places->size() : item.transforms->size());
    }
    if (different) manager.notifySceneChanged();
  }

  // Applies the floors the game has chosen itself. They come and go at once, whatever was drawn.
  static void chooseFloors(Scene& s, const kenshi_direct::Floors& floors) {
    auto same = [](const std::array<float, 3>& a, float x, float y, float z) {
      return std::abs(a[0] - x) < .1f && std::abs(a[2] - z) < .1f && std::abs(a[1] - y) < 5.f;
    };
    for (const auto& pointer : s.drawn->source->buildings) {
      const auto& building = *pointer;
      const auto& at = building.position;
      int above = 4;
      bool close = false;
      for (const auto& opened : floors.opened) {
        close |= std::abs(opened.position[0] - at[0]) < 3000.f && std::abs(opened.position[2] - at[2]) < 3000.f;
        if (same(opened.position, at[0], at[1], at[2])) above = std::min(above, std::clamp(opened.floor + 1, 1, 4));
      }
      // Something of its own that stands on a hidden floor, or on the roof.
      if (close && above == 4)
        for (const auto& part : building.parts)
          if (!part.moving && std::any_of(floors.standing.begin(), floors.standing.end(), [&](const auto& p) { return same(p, part.pose[9], part.pose[10], part.pose[11]); })) {
            above = 0;
            break;
          }
      auto& track = s.tracks[&building];
      if (track.listed == above) continue;
      for (size_t i = 0; i < building.parts.size(); ++i) {
        const auto& part = building.parts[i];
        if (part.moving) continue;
        if (part.floor >= above || track.unfinished) track.hidden[i] = 1;
        else if (part.floor >= track.above) track.hidden[i] = track.misses[i] = 0;
      }
      track.above = track.listed = above;
      s.arranged = nullptr; // floor choices must reach the submitted lists this frame
      track.doubt = 0;
      s.buildingsDirty = true;
    }
  }

  // Applies what the game drew this frame to the building parts.
  static void observe(Scene& s, const RtCamera& camera, const Vector3& eye, const std::array<float, 3>& origin, uint32_t frame) {
    const auto now = Clock::now();
    const float elapsed = std::min(.1f, std::chrono::duration<float>(now - s.lastUpdate).count());
    s.lastUpdate = now;
    const auto supplied = worker.supply ? worker.supply->structures : nullptr;
    const bool other = s.drawn != supplied;
    if (other) {
      s.drawn = supplied;
      s.buildingsDirty = true;
      s.mills.clear();
      s.spinning.clear();
      if (s.drawn) for (const auto& b : s.drawn->source->buildings) if (!b->joints.empty()) s.mills.push_back(b.get());
      std::unordered_map<const world::Building*, Track> kept;
      if (s.drawn)
        for (const auto& b : s.drawn->source->buildings) {
          const auto old = s.tracks.find(b.get());
          Track track;
          if (old != s.tracks.end()) track = std::move(old->second);
          else {
            track.seen.resize(b->parts.size());
            track.hidden.resize(b->parts.size());
            track.misses.resize(b->parts.size());
          }
          kept.emplace(b.get(), std::move(track));
        }
      s.tracks = std::move(kept);
    }
    if (!s.drawn) return;
    // Which floors are shown is only told from the draws where it cannot be read.
    const bool known = worker.floors != nullptr;
    if (known && (other || s.floors != worker.floors)) chooseFloors(s, *worker.floors);
    s.floors = worker.floors;
    const auto& catalog = *s.drawn;
    auto seen = [&](uint32_t id, bool sure, bool alone) {
      const uint32_t b = uint32_t(std::upper_bound(catalog.first.begin(), catalog.first.end(), id) - catalog.first.begin()) - 1;
      const auto& building = *catalog.source->buildings[b];
      auto& track = s.tracks[&building];
      const uint32_t part = id - catalog.first[b];
      // The game does not draw what it hides. This was something else then.
      if (known && !sure && building.parts[part].floor >= track.listed) return;
      track.seen[part] = frame;
      track.lastSeen = frame;
      track.absent = 0.f;
      track.misses[part] = 0;
      const uint32_t model = building.parts[part].model;
      if (!alone) {
        if (model >= s.instanced.size()) s.instanced.resize(size_t(model) + 1);
        s.instanced[model] = 1;
        track.instanced = true;
      } else if (model < s.instanced.size() && s.instanced[model]) track.instanced = false; // others of its kind are
      if (track.unfinished) { // or it was, and now it stands again
        track.unfinished = false;
        s.arranged = nullptr;
        for (size_t i = 0; i < building.parts.size(); ++i) {
          track.hidden[i] = !building.parts[i].moving && building.parts[i].floor >= track.above;
          track.misses[i] = 0;
        }
        s.buildingsDirty = true;
      }
      if (track.hidden[part]) { track.hidden[part] = 0; s.buildingsDirty = true; }
      s.zones[building.zone] = now;
    };
    std::map<std::pair<uint32_t, bool>, uint32_t> alike; // groups and how often the game drew one of each
    for (uint32_t entry : worker.matched) {
      const uint32_t id = entry & ~(structure::unsure | structure::alone);
      const bool alone = (entry & structure::alone) != 0;
      if (id < catalog.parts) seen(id, !(entry & structure::unsure), alone); else ++alike[{ id - catalog.parts, alone }];
    }
    // What is being taken down gives way at once, or both would be drawn.
    for (uint32_t entry : worker.unfinished) {
      const uint32_t* first = &entry;
      const uint32_t* last = first + 1;
      if (entry >= catalog.parts) {
        const auto& group = catalog.alike[entry - catalog.parts].parts;
        first = group.data();
        last = first + group.size();
      }
      for (; first != last; ++first) {
        const auto& building = *catalog.source->buildings[size_t(std::upper_bound(catalog.first.begin(), catalog.first.end(), *first) - catalog.first.begin()) - 1];
        auto& track = s.tracks[&building];
        if (track.unfinished) continue;
        track.unfinished = true;
        s.arranged = nullptr;
        std::fill(track.hidden.begin(), track.hidden.end(), uint8_t(1));
        s.buildingsDirty = true;
      }
    }
    if (!worker.world) return; // the game drew no world this frame
    const Matrix4 clip = Matrix4(camera.getViewToProjection()) * Matrix4(camera.getWorldToView());
    auto inView = [&](const world::Building::Part& part) {
      const Vector4 p = clip * Vector4(part.centre[0] - origin[0], part.centre[1] - origin[1], part.centre[2] - origin[2], 1.f);
      return p.w > 1.f && std::abs(p.x) < p.w * .95f && std::abs(p.y) < p.w * .95f;
    };
    // What the game would send now: all in view, and its instances a little around the camera. Less far than
    // it says, because the camera may be a frame or two ahead. Single objects have a smaller range.
    const float around = .9f * worker.around - 50.f;
    auto sent = [&](const world::Building::Part& part, const Track& track) {
      if (inView(part)) return true;
      if (!(around > 0.f) || !track.instanced || part.model >= s.instanced.size() || !s.instanced[part.model]) return false;
      const float x = part.centre[0] - eye.x, y = part.centre[1] - eye.y, z = part.centre[2] - eye.z;
      return x * x + y * y + z * z < around * around;
    };
    // The game hides the floors above the chosen one. So of parts that look
    // alike, those it drew are the lowest that are not accounted for otherwise.
    struct Which { Track* track; const world::Building::Part* part; uint32_t id, index; };
    for (const auto& drawn : alike) {
      const auto& group = catalog.alike[drawn.first.first];
      const bool alone = drawn.first.second;
      if (known) { // a missing one could be any of those that are shown
        for (uint32_t id : group.parts) seen(id, false, alone);
        continue;
      }
      std::vector<Which> open;
      for (uint32_t id : group.parts) {
        const uint32_t b = uint32_t(std::upper_bound(catalog.first.begin(), catalog.first.end(), id) - catalog.first.begin()) - 1;
        const auto& building = *catalog.source->buildings[b];
        const uint32_t index = id - catalog.first[b];
        auto& track = s.tracks[&building];
        if (track.seen[index] != frame) open.push_back({ &track, &building.parts[index], id, index });
      }
      // Only once the game was seen drawing every one of them itself.
      const bool every = open.size() <= drawn.second;
      if (every) s.counted.insert(group.kind);
      const int top = every || !s.counted.count(group.kind) ? 3 : open[drawn.second - 1].part->floor;
      bool certain = true; // or a lower one may be out of view instead
      for (const auto& w : open) {
        if (w.part->floor <= top) { seen(w.id, true, alone); certain &= sent(*w.part, *w.track); }
        else if (!certain) w.track->seen[w.index] = frame; // stays as it is
      }
    }
    // The game always has everything within this distance loaded.
    constexpr float loaded = 2500.f;
    const float smallRange = generator->smallPartRange(), nearby = .8f * smallRange;
    for (const auto& pointer : catalog.source->buildings) {
      const auto& building = *pointer;
      const float dx = building.position[0] - eye.x, dz = building.position[2] - eye.z, distance = std::sqrt(dx * dx + dz * dz);
      auto& track = s.tracks[&building];
      if (track.unfinished) continue;
      const bool present = track.lastSeen == frame;
      // Doors, rotors and turrets are shown at rest only while the game draws
      // none of the building, or draws it without its small parts.
      if (track.rest == Track::Unknown) track.rest = distance < loaded ? Track::Native : Track::All;
      const auto before = track.rest;
      const bool visible = !present && (before != Track::All || distance < loaded)
        && std::any_of(building.parts.begin(), building.parts.end(), [&](const auto& part) {
             return !part.moving && part.floor < track.above && (part.distant || distance < nearby) && sent(part, track);
           });
      if (present) {
        track.unseen = 0;
        track.rest = distance < smallRange * (before == Track::Native ? 1.02f : 1.f) ? Track::Native : Track::Small;
      } else if (visible && before != Track::All && ++track.unseen >= 3) track.rest = Track::All;
      if (track.rest != before) s.buildingsDirty = true;
      if (distance > 2 * world::zoneSize) continue;
      if (present) {
        // Other parts of this building were drawn, so a missing one that would
        // be sent is gone: a roof lifted away, a wall destroyed or replaced.
        int highest = 0, gone = 4; // floors: the highest one drawn, the lowest one with something hidden
        for (size_t i = 0; i < building.parts.size(); ++i) {
          const auto& part = building.parts[i];
          if (part.moving) continue;
          if (track.seen[i] == frame) { highest = std::max(highest, part.floor); continue; }
          if (known && part.floor >= track.listed) {
            if (!track.hidden[i]) { track.hidden[i] = 1; s.buildingsDirty = true; }
            continue;
          }
          if (!track.hidden[i]) {
            if ((!part.distant && distance > nearby) || !sent(part, track)) { track.misses[i] = 0; continue; }
            if (++track.misses[i] < 2) continue;
            track.hidden[i] = 1;
            s.buildingsDirty = true;
          }
          if (part.floor) gone = std::min(gone, part.floor);
        }
        if (known && track.listed < 4) continue;
        // The list has the last word, unless the draws disagree for a while.
        track.doubt = gone > highest && gone < 4 ? uint8_t(std::min(track.doubt + 1, 200)) : uint8_t(0);
        if (known && track.doubt < 10) gone = 4;
        // Floors go as a whole, so this holds for what is out of view as well.
        if (gone < 4 && gone > highest)
          for (size_t i = 0; i < building.parts.size(); ++i)
            if (building.parts[i].floor >= gone && !building.parts[i].moving && !track.hidden[i] && track.seen[i] != frame) {
              track.hidden[i] = 1;
              s.buildingsDirty = true;
            }
        const int above = gone > highest ? gone : 4;
        if (track.above != above) { track.above = above; s.buildingsDirty = true; }
        continue;
      }
      // Nothing of it was drawn. Give a zone time to load first.
      const auto zone = s.zones.find(building.zone);
      const bool settled = distance < loaded && zone != s.zones.end() && now - zone->second < std::chrono::seconds(1);
      if (!settled) track.absent = 0.f;
      else if (visible && (track.absent += elapsed) > 3.f)
        for (auto& hidden : track.hidden) if (!hidden) { hidden = 1; s.buildingsDirty = true; }
    }
  }

  // How far each kind of windmill or fan has turned by now.
  static void turn(Scene& s) {
    using Joint = world::Building::Joint;
    float x = worker.wind[0], z = worker.wind[1];
    double clock = worker.clock;
    if (!worker.windKnown) { // an unknown version of the game: a steady wind
      x = 15.f; z = 0.f;
      clock = std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
    }
    // Loading a save sets the clock anywhere.
    const double passed = clock - s.clock, seconds = passed > 0. && passed < 2. ? passed : 0.;
    s.clock = clock;
    const float wind = std::sqrt(x * x + z * z);
    if (wind > 1e-3f) {
      constexpr float full = 2.f * float(M_PI);
      const float to = std::atan2(z, x), away = std::remainder(to - s.vane, full), most = full * 25.f / 360.f * float(seconds);
      s.vane = s.vaneKnown ? std::remainder(s.vane + std::clamp(away, -most, most), full) : to;
      s.vaneKnown = true;
    }
    for (auto& t : s.turning)
      for (const auto& j : t.building->joints)
        if (j.kind == Joint::Steady || j.kind == Joint::Blades) s.turned.try_emplace({ float(j.kind), j.slow, j.fast, j.windLow, j.windHigh }, 0.);
    for (auto& kind : s.turned) {
      Joint j;
      j.kind = int(kind.first[0]); j.slow = kind.first[1]; j.fast = kind.first[2]; j.windLow = kind.first[3]; j.windHigh = kind.first[4];
      kind.second += j.speed(wind) * seconds;
    }
    const float east = std::cos(s.vane), south = std::sin(s.vane);
    for (auto& t : s.turning)
      t.pose = t.building->turn(t.building->parts[t.part].joint, east, south, [&](const Joint& j) {
        const auto it = s.turned.find({ float(j.kind), j.slow, j.fast, j.windLow, j.windHigh });
        return j.start + (it == s.turned.end() ? 0.f : float(std::fmod(it->second * j.factor, 2. * M_PI)));
      });
  }

  static Matrix4 placed(const std::array<float, 12>& pose) {
    Matrix4 t;
    for (int r = 0; r < 4; ++r) t[r] = Vector4(pose[r * 3], pose[r * 3 + 1], pose[r * 3 + 2], r == 3 ? 1.f : 0.f);
    return t;
  }

  // Which windmills and fans are large enough on screen to see them turn.
  static void chooseTurning(Scene& s, const Vector3& eye, uint32_t frame) {
    if (!s.buildingsDirty && frame % 32 != 0) return;
    std::vector<std::pair<float, const world::Building*>> found;
    if (KenshiOptions::kenshiDirectTurning())
      for (const auto* b : s.mills) {
        float radius = 0.f;
        for (const auto& part : b->parts) if (part.joint >= 0) radius = std::max(radius, part.radius);
        const float dx = b->position[0] - eye.x, dy = b->position[1] - eye.y, dz = b->position[2] - eye.z;
        const float pixels = 2.f * radius * s.requested.focal / std::max(std::sqrt(dx * dx + dy * dy + dz * dz), 1.f);
        if (pixels >= (std::binary_search(s.spinning.begin(), s.spinning.end(), b) ? 3.f : 4.f)) found.push_back({ -pixels, b });
      }
    std::sort(found.begin(), found.end());
    if (found.size() > 96) found.resize(96);
    std::vector<const world::Building*> next;
    for (const auto& f : found) next.push_back(f.second);
    std::sort(next.begin(), next.end());
    if (next == s.spinning) return;
    s.spinning = std::move(next);
    s.buildingsDirty = true;
  }

  // What closes the rooms of a building with these floors hidden. Finding out
  // takes some milliseconds, so it is kept while the building is open.
  static const std::vector<world::Cover>& covers(Scene& s, const std::shared_ptr<const world::Building>& building, int above) {
    for (auto& c : s.covered)
      if (c.building == building && c.above == above) { c.used = true; return c.covers; }
    s.covered.push_back({ building, above, world::makeCover(*building, above, [&](uint32_t index) -> const world::Model* {
      return s.items[index]->usable ? s.items[index]->model.get() : nullptr;
    }), true });
    return s.covered.back().covers;
  }

  static void arrangeBuildings(Scene& s, DxvkDevice* device, InstanceManager& manager) {
    const bool closed = KenshiOptions::kenshiClosedRooms();
    if (s.closedRooms != closed) {
      s.closedRooms = closed;
      s.arranged = nullptr;
      s.buildingsDirty = true;
      for (uint32_t index : s.buildings) if (s.items[index]->model->pane) s.items[index]->prepared.reset();
    }
    if (!s.buildingsDirty) return;
    // Turning towards a town changes many buildings within a few frames.
    const auto now = Clock::now();
    if (s.drawn && s.arranged == s.drawn.get() && now - s.arrangedAt < std::chrono::milliseconds(100)) return;
    s.buildingsDirty = false;
    s.arranged = s.drawn.get();
    s.arrangedAt = now;
    std::map<uint32_t, world::Transforms> lists, opened;
    struct Unseen { std::shared_ptr<const world::Mesh> mesh; const world::Building* building; uint32_t part; };
    std::map<const world::Mesh*, Unseen> unseen;
    for (auto& c : s.covered) c.used = false;
    s.turning.clear();
    s.hiddenParts = s.visibleParts = s.unseenParts = 0;
    if (s.drawn)
      for (const auto& building : s.drawn->source->buildings) {
        const auto& track = s.tracks[building.get()];
        const bool spins = !building->joints.empty() && std::binary_search(s.spinning.begin(), s.spinning.end(), building.get());
        bool gone = true;
        for (size_t i = 0; i < building->parts.size(); ++i) gone &= building->parts[i].moving || track.hidden[i];
        for (size_t i = 0; i < building->parts.size(); ++i) {
          const auto& part = building->parts[i];
          if (part.moving ? gone : track.hidden[i] != 0) {
            ++s.hiddenParts;
            continue;
          }
          if (part.moving && track.rest != Track::All && (part.distant || track.rest != Track::Small)) continue;
          if (!s.items[part.model]->usable) continue;
          ++s.visibleParts;
          if (spins && part.joint >= 0) {
            s.turning.push_back({ building, uint32_t(i) });
            continue;
          }
          // Where a building is cut open, the hidden floors would leave the cut
          // itself pitch black. The sky lights its shell as if they were not there.
          const bool cut = closed && !gone && !part.moving && track.above < 4 && !s.items[part.model]->model->inner;
          (cut ? opened : lists)[part.model].push_back(placed(part.pose));
        }
        // The ceiling of a room belongs to the floor above it. For its shadows
        // the game shows all floors again, so they stay for all rays but the
        // camera's.
        if (closed && !gone && track.above > 0 && track.above < 4)
          for (const auto& c : covers(s, building, track.above))
            if (track.hidden[c.part]) {
              ++s.unseenParts;
              unseen.emplace(c.mesh.get(), Unseen { c.mesh, building.get(), c.part });
            }
      }
    for (auto& entry : opened) {
      auto& list = lists[entry.first];
      list.insert(list.begin(), entry.second.begin(), entry.second.end());
    }
    auto update = [&](Item& item, world::Transforms&& list) {
      const auto& old = item.transforms;
      if (old && old->size() == list.size() && !std::memcmp(old->data(), list.data(), old->size() * sizeof(Matrix4))) return;
      assign(s, item, std::make_shared<const world::Transforms>(std::move(list)));
    };
    for (uint32_t index : s.buildings) if (!lists.count(index)) assign(s, index, nullptr);
    s.buildings.clear();
    for (auto& entry : lists) {
      s.buildings.push_back(entry.first);
      update(*s.items[entry.first], std::move(entry.second));
      const auto cut = opened.find(entry.first);
      s.items[entry.first]->shaping.opened = cut != opened.end() ? uint32_t(cut->second.size()) : 0u;
    }
    for (auto it = s.unseen.begin(); it != s.unseen.end();) {
      if (unseen.count(it->first)) { ++it; continue; }
      assign(s, *it->second, nullptr);
      s.shapes.erase(it->first);
      it = s.unseen.erase(it);
    }
    if (s.covered.size() > 8)
      s.covered.erase(std::remove_if(s.covered.begin(), s.covered.end(), [](const auto& c) { return !c.used; }), s.covered.end());
    for (auto& entry : unseen) {
      auto& item = s.unseen[entry.first];
      const auto& at = entry.second.building->position;
      const auto& part = entry.second.building->parts[entry.second.part];
      if (!item) {
        const Shape* source = shape(s, device, entry.second.mesh);
        if (!source) { s.unseen.erase(entry.first); continue; }
        const Item& own = *s.items[part.model];
        item = std::make_unique<Item>();
        auto model = std::make_shared<world::Model>(*own.model);
        model->mesh = entry.second.mesh;
        model->opacity = nullptr; // was made for the whole mesh
        item->model = std::move(model);
        item->material = own.material;
        item->materialHash = own.materialHash;
        item->ready = item->usable = item->unseen = true;
        // The same cover can stand in several places, and in one as two parts.
        const float place[4] = { at[0], at[1], at[2], float(entry.second.part) };
        describe(*item, *source, XXH3_64bits_withSeed(place, sizeof(place), 0x4b4453554e5345ull));
      }
      update(*item, world::Transforms { placed(part.pose) });
    }
    manager.notifySceneChanged();
  }

  // Returns the scene when this frame's native draws were dropped for it.
  static Scene* prepare(SceneManager* owner, DxvkDevice* device, const RtCamera& camera, InstanceManager& manager) {
    working = Counts {};
    working.dropped = worker.dropped;
    working.matched = uint32_t(worker.matched.size());
    working.standIns = worker.standIns;
    working.status = Status::Loading;
    if (!generator) {
      const auto game = fs::current_path();
      generator = new world::World(game, game / "rtx-remix/cache/kenshi-world");
    }
    if (scene && (scene->owner != owner || scene->settings != materialSettings())) reset(scene->owner);
    if (!scene) {
      scene = std::make_unique<Scene>();
      scene->owner = owner;
      scene->settings = materialSettings();
    }
    Scene& s = *scene;
    if (generator->state() == world::World::State::Failed) {
      ONCE(Logger::err("[Kenshi direct] " + generator->error()));
      working.status = Status::Failed;
      publish(nullptr);
      return nullptr;
    }
    if (generator->state() != world::World::State::Ready) return nullptr;
    const auto& origin = kenshi_origin::state;
    const uint32_t frame = device->getCurrentFrameId();
    working.status = Status::Waiting;
    if (origin.owner != device || !kenshi_origin::finite(origin.snapshot)
        || origin.snapshotFrame != frame || camera.getLastUpdateFrame() != frame) return nullptr;
    const auto& o = origin.snapshot.origin;
    const auto position = camera.getPosition();
    const Vector3 eye(position.x + o[0], position.y + o[1], position.z + o[2]);

    world::View view;
    view.x = eye.x; view.z = eye.z; view.y = eye.y;
    const auto ranges = kenshi_ranges::inEffect();
    if (worker.profileRadius >= 0) {
      view.range.fill(std::min(float(worker.profileRadius), 300000.f));
      view.range[world::Grass] = std::min(view.range[world::Grass], 15000.f);
    }
    else { view.range = ranges.range; view.least = ranges.least; }
    eyeX.store(eye.x, std::memory_order_relaxed);
    eyeZ.store(eye.z, std::memory_order_relaxed);
    const auto& output = device->getCommon()->getResources().getTargetDimensions();
    const auto& projection = camera.getViewToProjection();
    view.focal = .5f * std::max(std::abs(float(projection[0][0])) * output.width, std::abs(float(projection[1][1])) * output.height);
    view.height = float(output.height);
    view.pixels = ranges.pixels;
    view.budget = uint32_t(std::clamp(KenshiOptions::kenshiDirectMaxObjects(), 1000, 400000));
    view.slack = 400.f;
    view.shape = ranges.shape;
    if (!(view.focal > 1.f) || !std::isfinite(view.focal)) return nullptr;
    const auto& last = s.requested;
    const float mx = view.x - last.x, my = view.y - last.y, mz = view.z - last.z, moved = std::sqrt(mx * mx + my * my + mz * mz);
    // Turning moves the camera on a circle around what it looks at. Following
    // it on a long leash brings this point to rest inside the circle.
    if (s.haveRequest && moved < 4.f * view.slack) {
      const float follow = moved > view.slack ? 1.f - .5f * view.slack / moved : 0.f;
      view.x = last.x + mx * follow;
      view.y = last.y + my * follow;
      view.z = last.z + mz * follow;
    }
    if (!s.haveRequest || view.x != last.x || view.y != last.y || view.z != last.z || view.height != last.height || view.range != last.range || view.pixels != last.pixels || view.least != last.least
        || view.budget != last.budget || view.shape != last.shape || std::abs(view.focal - last.focal) > .02f * last.focal) {
      s.requested = view;
      s.haveRequest = true;
      generator->request(view);
    }
    if (!worker.rocks.empty()) generator->report(worker.rocks);
    // A building the player looks into need not be in any file yet.
    if (const auto floors = KenshiOptions::kenshiClosedRooms() ? worker.floors : nullptr; floors != s.asked) {
      s.asked = floors;
      std::vector<world::LiveBuilding> open;
      if (floors) for (const auto& o : floors->opened) if (o.record[0]) open.push_back({ o.record, o.position, o.rotation, o.destroyed });
      generator->open(std::move(open));
    }
    if (s.blend != KenshiTerrainOptions::biomeBlend()) {
      s.blend = !s.blend;
      for (uint32_t index = 0; index < s.items.size(); ++index) {
        auto& item = s.items[index];
        if (!item || !item->ready || item->model->family != world::Ground || !item->model->channels) continue;
        item->prepared.reset();
        load(s, device, index);
        if (!item->usable && item->transforms) s.ground = false;
      }
      manager.notifySceneChanged();
    }
    adopt(s, device, eye, manager);
    raiseGrass(s, eye, manager);
    leaveOut(s, device, camera, o, manager);

    if (s.active) {
      const auto current = std::atomic_load(&available);
      const bool grass = s.grass;
      const auto coverage = s.landscapeReady ? s.active->coverage : nullptr;
      // After a long jump the game's ground fills in until ours has followed.
      const float gx = eye.x - s.active->view.x, gz = eye.z - s.active->view.z, reach = .4f * s.active->view.range[world::Ground];
      const bool ground = s.ground && gx * gx + gz * gz < reach * reach;
      if (!current || current->device != device || current->structures != s.catalog
          || current->coverage != coverage || current->grass != grass || current->ground != ground)
        publish(std::make_shared<const Supply>(Supply { device, s.catalog, coverage, grass, ground }));
    }

    // The game also skipped what it knew to be supplied a frame ago.
    if ((!worker.supply && !worker.hiding) || !s.active) return nullptr;
    observe(s, camera, eye, o, frame);
    chooseTurning(s, eye, frame);
    arrangeBuildings(s, device, manager);
    turn(s);
    working.status = Status::Ready;
    working.vegetation = s.active->parts[world::Vegetation];
    working.rocks = s.active->parts[world::Rocks];
    working.features = s.active->parts[world::Features];
    working.grass = s.active->parts[world::Grass];
    working.ground = s.active->parts[world::Ground];
    working.groundDropped = worker.ground;
    working.hiding = worker.hiding;
    working.buildings = s.visibleParts;
    working.hidden = s.hiddenParts;
    working.unseen = s.unseenParts;
    for (const auto& track : s.tracks)
      if (track.second.above > 0 && track.second.above < 4) {
        ++working.opened;
        working.guessed += !s.floors || track.second.listed == 4;
      }
    for (uint32_t id : worker.matched) {
      working.unsure += (id & structure::unsure) != 0;
      working.alone += (id & structure::alone) != 0;
    }
    working.tooSmall = s.active->tooSmall;
    working.listed = s.listed;
    working.hiddenAreas = s.sight.hiddenAreas;
    working.pixels = s.active->pixels;
    working.most = s.active->most;
    working.cut = s.active->cut;
    working.live = s.active->live;
    for (const auto& batch : s.active->batches)
      if (s.items[batch.model] && s.items[batch.model]->ready && !s.items[batch.model]->usable) ++working.missing;
    return &s;
  }
}

namespace kenshi_scene {
  // The nearest triangle along a ray through the current scene.
  static void identifyAlong(const Scene& s, const Vector3& eye, const Vector3& direction) {
    const Item* found = nullptr;
    float nearest = 1e30f;
    Matrix4 where;
    auto test = [&](uint32_t index, const world::Transforms* own = nullptr) {
      const Item& item = *s.items[index];
      if (!own) own = item.transforms.get();
      if (!item.usable || !own) return;
      const auto& mesh = *item.model->mesh;
      const Vector3 middle((mesh.lower[0] + mesh.upper[0]) * .5f, (mesh.lower[1] + mesh.upper[1]) * .5f, (mesh.lower[2] + mesh.upper[2]) * .5f);
      for (const Matrix4& t : *own) {
        const Vector4 centre4 = t * Vector4(middle.x, middle.y, middle.z, 1.f);
        const Vector3 to = Vector3(centre4.x, centre4.y, centre4.z) - eye;
        const float scale = std::sqrt(std::max({ lengthSqr(t[0].xyz()), lengthSqr(t[1].xyz()), lengthSqr(t[2].xyz()) }));
        const float radius = .5f * mesh.diameter * scale, along = dot(to, direction);
        if (along < -radius || along - radius > nearest || lengthSqr(to) - along * along > radius * radius) continue;
        const Matrix4 back = inverse(t);
        const Vector4 o4 = back * Vector4(eye.x, eye.y, eye.z, 1.f), d4 = back * Vector4(direction.x, direction.y, direction.z, 0.f);
        const Vector3 o(o4.x, o4.y, o4.z), d(d4.x, d4.y, d4.z);
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
          const float* p[3];
          for (int k = 0; k < 3; ++k) p[k] = mesh.vertices[mesh.indices[i + k]].position;
          const Vector3 a(p[0][0], p[0][1], p[0][2]), u = Vector3(p[1][0], p[1][1], p[1][2]) - a, v = Vector3(p[2][0], p[2][1], p[2][2]) - a;
          const Vector3 n = cross(d, v);
          const float det = dot(u, n);
          if (std::abs(det) < 1e-12f) continue;
          const Vector3 r = o - a, q = cross(r, u);
          const float b = dot(r, n) / det, c = dot(d, q) / det, hit = dot(v, q) / det;
          if (b < 0.f || c < 0.f || b + c > 1.f || hit <= 0.f || hit >= nearest) continue;
          nearest = hit; found = &item; where = t;
        }
      }
    };
    for (uint32_t index : s.landscape) test(index);
    for (uint32_t index : s.buildings) test(index);
    for (const auto& t : s.turning) {
      const world::Transforms pose { placed(t.pose) };
      test(t.building->parts[t.part].model, &pose);
    }
    std::string text = "nothing of the direct scene";
    if (found) {
      static const char* const families[] = { "Vegetation", "Rocks", "Terrain Features", "Buildings", "Grass", "Ground" };
      const auto& model = *found->model;
      const Vector3 at = eye + direction * nearest;
      std::ostringstream out;
      out << families[model.family] << (model.name.empty() ? "" : ": ") << model.name << "\n" << std::fixed << std::setprecision(0)
        << nearest << " units away, at " << at.x << ", " << at.y << ", " << at.z;
      if (model.farClass >= 0) {
        const float own = generator->scatterRange(model.farClass);
        out << "\nThe game itself shows it up to ";
        if (own > 0.f) out << own << " units.";
        else out << "an unknown distance (class " << int(model.farClass) << ").";
      }
      text = out.str();
    }
    std::lock_guard<std::mutex> lock(identifiedMutex);
    if (text != identified) Logger::info(str::format("[kenshi-direct] centre of the screen: ", text));
    identified = std::move(text);
  }
}

void SceneManager::setKenshiMaterialColour(LegacyMaterialData& material, const TextureRef& colour) {
  material.colorTextures[0] = colour;
}

void SceneManager::submitKenshiDirectScene(Rc<DxvkContext> ctx) {
  using namespace kenshi_scene;
  if (!kenshi_direct::worker.requested) {
    if (generator) stop(this);
    return;
  }
  terrain_profile::Scope directPrepare(terrain_profile::Stage::DirectPrepare);
  const auto& camera = getCamera();
  Scene* prepared = prepare(this, m_device, camera, m_instanceManager);
  directPrepare.finish();
  if (!prepared) return;
  terrain_profile::Scope directSubmit(terrain_profile::Stage::DirectSubmit);
  terrain_profile::count(terrain_profile::DirectParts, working.vegetation + working.rocks + working.features + working.grass + working.buildings);
  terrain_profile::count(terrain_profile::DirectCulled, working.tooSmall);
  terrain_profile::count(terrain_profile::DirectRigidParts, working.buildings);
  const auto& origin = kenshi_origin::state.snapshot.origin;
  const Matrix4 view(camera.getWorldToView()), projection(camera.getViewToProjection());
  const auto repeat = getOrCreateExternalSampler();
  const auto clamped = patchSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VkClearColorValue {});
  const bool baked = !KenshiOptions::kenshiVertexTint();

  // What all of them are submitted with. While that stays the same, a settled
  // object is left as it is: only what would otherwise remove it or its
  // textures is told that it is still in use. Now and then each one still goes
  // the long way, which picks up changed material settings.
  constexpr uint32_t settled = 3, refresh = 64;
  struct Inputs { const void* owner; float x, y, z; uint32_t flags, frame; };
  static thread_local Inputs last {};
  const uint32_t frame = m_device->getCurrentFrameId();
  const Inputs now { this, origin[0], origin[1], origin[2], uint32_t(baked) | uint32_t(kenshi_direct::worker.interiorClip) << 1, frame };
  const bool steady = last.owner == now.owner && last.x == now.x && last.y == now.y && last.z == now.z && last.flags == now.flags && last.frame + 1 == frame;
  last = now;
  const bool reuse = steady && !observed && KenshiOptions::kenshiDirectReuse() && KenshiOptions::kenshiRetrackKeptInstanceBuffers();
  auto& textures = m_device->getCommon()->getTextureManager();
  static thread_local MaintenanceMarks usedMaterials, usedTerrain;
  usedMaterials.begin(m_surfaceMaterialCache.getTotalCount());
  usedTerrain.begin(m_kenshiTerrainArgs.size());
  auto useTerrain = [&](uint32_t set) {
    if (set >= m_kenshiTerrainArgs.size() || !usedTerrain.first(set)) return;
    forEachKenshiTerrainTextureUse(m_kenshiTerrainArgs[set], [&](uint32_t texture, uint16_t stamp) { textures.useTexture(texture, stamp); });
  };
  auto useMaterial = [&](uint32_t index) {
    if (index >= m_surfaceMaterialCache.getTotalCount() || !usedMaterials.first(index)) return;
    const auto& opaque = m_surfaceMaterialCache.at(index).getOpaqueSurfaceMaterial();
    opaque.forEachTextureIndex([&](uint32_t texture) { textures.useTexture(texture, opaque.getSamplerFeedbackStamp()); });
    const uint32_t set = opaque.isKenshiTerrain() ? opaque.getKenshiTerrainSetIndex() : UINT32_MAX;
    if (set >= m_kenshiTerrainArgs.size()) return;
    useTerrain(set);
    const auto& args = m_kenshiTerrainArgs[set];
    uint32_t neighbours = 0;
    for (uint32_t mask = args.blendMask; mask; mask >>= 1u) neighbours += mask & 1u;
    if (neighbours > 0u) useTerrain(args.blendSet0);
    if (neighbours > 1u) useTerrain(args.blendSet1);
    if (neighbours > 2u) useTerrain(args.blendSet2);
  };
  auto leave = [&](Item& item) {
    if (!reuse || !item.prepared || item.unchanged < settled || item.submitted + 1 != frame || (frame + item.owner) % refresh == 0) return false;
    auto* owner = m_drawCallTracker.findReplacementInstanceByIdentity(item.identity);
    if (!owner || owner->id != item.owner || owner->frameLastSeen + 1 != frame || owner->activeReplacements || owner->prims.size() != 1) return false;
    auto* instance = owner->prims[0].getInstance();
    auto* blas = instance && !instance->isMarkedForGC() ? instance->getBlas() : nullptr;
    if (!blas || instance->getFrameLastUpdated() + 1 != frame || instance->getMaterialType() != MaterialDataType::Opaque
        || instance->surface.hasMaterialChanged || !instance->surface.isStatic) return false;
    instance->setFrameLastUpdated(frame);
    instance->registerCamera(CameraType::Main, frame);
    blas->frameLastTouched = frame;
    owner->frameLastSeen = frame;
    owner->dirtyFlags = ReplacementInstance::DirtyFlags();
    item.submitted = frame;
    useMaterial(instance->surface.surfaceMaterialIndex);
    return true;
  };

  auto submit = [&](Item& item, bool landscape, bool warming = false) {
    if (!item.transforms || !item.usable) return;
    if (landscape && !warming) {
      const auto& supply = kenshi_direct::worker.supply;
      const auto family = item.model->family;
      if (!supply || !(family == kenshi_world::Ground ? supply->ground :
          family == kenshi_world::Grass ? supply->grass : supply->coverage != nullptr)) return;
    }
    if (leave(item)) {
      terrain_profile::count(terrain_profile::DirectBatches);
      terrain_profile::count(terrain_profile::DirectCached);
      return;
    }
    item.submitted = frame;
    terrain_profile::count(terrain_profile::DirectBatches);
    const auto& model = *item.model;
    const bool ground = model.mode == kenshi_world::Mode::Ground;
    const bool terrain = model.mode == kenshi_world::Mode::Terrain || ground;
    const bool triplanar = model.mode == kenshi_world::Mode::Triplanar || model.mode == kenshi_world::Mode::DualTriplanar;
    // Only the immutable inputs persist. Every batch still goes through the
    // normal tracker for its lifetime, descriptors and opacity micromaps.
    if (!item.prepared) {
      item.prepared = std::make_unique<DrawCallState>();
      item.unchanged = 0;
      auto& base = *item.prepared;
      base.geometryData = item.geometry;
      base.cameraType = CameraType::Main;
      base.setCategory(InstanceCategories::IgnoreAntiCulling, true);
      base.setCategory(InstanceCategories::IgnoreOpacityMicromap, !model.threshold || item.unseen);
      if (terrain) {
        base.materialData = item.terrain;
        base.materialData.setHashOverride(item.geometry.hashes[HashComponents::VertexPosition]
          ^ (ground && model.channels && prepared->blend ? 0x4b424c454e440001ull : 0ull));
      } else {
        base.materialData.setHashOverride(item.materialHash);
        base.materialData.modulateVertexColor = item.geometry.color0Buffer.defined();
      }
      base.materialData.samplers[0] = terrain ? clamped : repeat;
      base.materialData.samplers[1] = repeat;
      if (triplanar) base.materialData.kenshiWetMode = KenshiWetMode::None;
      if (model.family == kenshi_world::Grass) base.materialData.kenshiWetMode = KenshiWetMode::Grass;
    } else {
      terrain_profile::count(terrain_profile::DirectCached);
    }
    auto& draw = *item.prepared;
    auto& xf = draw.transformData;
    xf.instancesToObject = item.transforms;
    if (terrain) {
      draw.materialData.kenshiTerrainHeightOffset = -origin[1];
      if (!ground) { // the ground has its own map coordinates
        xf.texgenMode = TexGenMode::KenshiTerrainFeature;
        for (int j = 0; j < 3; ++j) xf.textureTransform.data[j].x = origin[j];
      }
    } else {
      // Grass takes its hue from the ground this way, which is no lighting.
      if (item.geometry.color0Buffer.defined()) draw.materialData.isVertexColorBakedLighting = baked && model.family != kenshi_world::Grass;
      if (triplanar) {
        xf.texgenMode = TexGenMode::KenshiTriplanar;
        xf.textureTransform.data[0].x = xf.textureTransform.data[1].x = model.tile[0];
        xf.textureTransform.data[2].x = model.tile[1];
        xf.textureTransform.data[3].x = origin[0];
        xf.textureTransform.data[0].y = origin[1];
        xf.textureTransform.data[1].y = origin[2];
      } else {
        xf.textureTransform.data[0].x = model.tile[0];
        xf.textureTransform.data[1].y = model.tile[1];
      }
    }
    xf.enableClipPlane = landscape && kenshi_direct::worker.interiorClip;
    xf.objectToWorld[3] = Vector4(-origin[0], -origin[1], -origin[2], 1.f);
    xf.worldToView = view;
    xf.viewToProjection = projection;
    xf.objectToView = xf.worldToView * xf.objectToWorld;
    lastSubmitted = nullptr;
    submitDrawState(ctx, draw, item.material ? &*item.material : nullptr);
    const bool same = steady && lastSubmitted && lastSubmitted->id == item.owner;
    item.unchanged = same ? std::min(item.unchanged + 1u, settled) : 0u;
    item.identity = lastSubmitted ? lastSubmitted->identityHash : 0u;
    item.owner = lastSubmitted ? lastSubmitted->id : 0u;
  };
  if (KenshiOptions::kenshiDirectIdentify() && frame % 15 == 0) {
    const auto position = camera.getPosition();
    const Matrix4 fromView(camera.getViewToWorld());
    // Forward is where the projection puts the centre of the screen.
    const float side = projection[2][3] < 0.f ? -1.f : 1.f;
    const Vector3 direction = normalize(Vector3(fromView[2].x, fromView[2].y, fromView[2].z) * side);
    identifyAlong(*prepared, Vector3(position.x + origin[0], position.y + origin[1], position.z + origin[2]), direction);
  }
  for (uint32_t index : prepared->landscape) submit(*prepared->items[index], true);
  for (uint32_t index : prepared->warming) submit(*prepared->items[index], true, true);
  for (uint32_t index : prepared->buildings) submit(*prepared->items[index], false);
  for (auto& entry : prepared->unseen) submit(*entry.second, false);
  for (auto& t : prepared->turning) {
    const Item& item = *prepared->items[t.building->parts[t.part].model];
    if (!item.usable) continue;
    if (!t.prepared) {
      t.prepared = std::make_unique<DrawCallState>();
      auto& base = *t.prepared;
      base.geometryData = item.geometry;
      separate(base.geometryData, 0x4b44535455524eull);
      base.cameraType = CameraType::Main;
      base.setCategory(InstanceCategories::IgnoreAntiCulling, true);
      base.setCategory(InstanceCategories::IgnoreOpacityMicromap, !item.model->threshold);
      base.materialData.setHashOverride(item.materialHash);
      base.materialData.modulateVertexColor = item.geometry.color0Buffer.defined();
      base.materialData.samplers[0] = base.materialData.samplers[1] = repeat;
      base.transformData.textureTransform.data[0].x = item.model->tile[0];
      base.transformData.textureTransform.data[1].y = item.model->tile[1];
    }
    auto& draw = *t.prepared;
    if (item.geometry.color0Buffer.defined()) draw.materialData.isVertexColorBakedLighting = baked;
    auto& xf = draw.transformData;
    xf.objectToWorld = placed(t.pose);
    for (int c = 0; c < 3; ++c) xf.objectToWorld[3][c] -= origin[c];
    xf.worldToView = view;
    xf.viewToProjection = projection;
    xf.objectToView = xf.worldToView * xf.objectToWorld;
    submitDrawState(ctx, draw, item.material ? &*item.material : nullptr);
  }
}
