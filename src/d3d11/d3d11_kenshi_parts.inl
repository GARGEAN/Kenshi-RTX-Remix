// Included inside namespace dxvk, immediately before SubmitDraw. The parts of the game's characters: which one a
// draw belongs to, and the short way for a part whose draw equals an earlier one in everything but its pose and
// the camera.
namespace kenshi_parts {
  using prepared_terrain::Key;
  using kenshi_cpu::Parts;

  // The game's engine notes what it is about to draw. Nothing of the game is changed, only read.
  struct Engine {
    const void* (*root)() = nullptr;
    const uint8_t* (*manager)(const void*) = nullptr;
    const void* (*item)(const void*) = nullptr;
    const void* table = nullptr; // of a character part; null if this is not the known engine
  };

  static Engine findEngine() {
    Engine e;
    const HMODULE dll = GetModuleHandleW(L"OgreMain_x64.dll");
    if (dll == nullptr) return e;
    const auto find = [&](const char* name) { return reinterpret_cast<const uint8_t*>(GetProcAddress(dll, name)); };
    const auto* draw = find("?renderSingleObject@SceneManager@Ogre@@IEAAXPEAVRenderable@2@PEBVPass@2@_N2@Z");
    const auto* item = find("?getCurrentRenderable@AutoParamDataSource@Ogre@@QEBAPEBVRenderable@2@XZ");
    const auto* root = find("?getSingletonPtr@Root@Ogre@@SAPEAV12@XZ");
    const auto* manager = find("?_getCurrentSceneManager@Root@Ogre@@QEBAPEAVSceneManager@2@XZ");
    const auto* table = find("??_7SubEntity@Ogre@@6B@");
    // Where it stores the part, its matrices and their number, as read below.
    static constexpr uint8_t expected[] = {
      0x48, 0x8b, 0x97, 0xc8, 0x48, 0x00, 0x00, 0x48, 0x8d, 0x87, 0x40, 0x07, 0x00, 0x00, 0x48, 0x89, 0x82, 0x18, 0x40, 0x00, 0x00,
      0x41, 0x0f, 0xb7, 0xc6, 0x48, 0x89, 0x82, 0x10, 0x40, 0x00, 0x00 };
    if (!draw || !item || !root || !manager || !table || std::memcmp(draw + 0x196, expected, sizeof(expected)) != 0) return e;
    e.root = reinterpret_cast<decltype(e.root)>(root);
    e.manager = reinterpret_cast<decltype(e.manager)>(manager);
    e.item = reinterpret_cast<decltype(e.item)>(item);
    e.table = table;
    return e;
  }

  // The reference counts only if its matrices are the ones this draw was given.
  static uint64_t readReference(const Engine& e, const uint8_t* palette, uint32_t bones) {
    __try {
      const void* root = e.root();
      const uint8_t* manager = root != nullptr ? e.manager(root) : nullptr;
      const uint8_t* source = manager != nullptr ? *reinterpret_cast<const uint8_t* const*>(manager + 0x48c8) : nullptr;
      const void* item = source != nullptr ? e.item(source) : nullptr;
      if (item == nullptr || *static_cast<const void* const*>(item) != e.table) return 0;
      const uint8_t* matrices = *reinterpret_cast<const uint8_t* const*>(source + 0x4018);
      const uint64_t count = *reinterpret_cast<const uint64_t*>(source + 0x4010);
      if (matrices == nullptr || count == 0 || count > bones) return 0;
      const uint64_t last = count - 1;
      return std::memcmp(matrices, palette, 48) == 0 && std::memcmp(matrices + last * 64, palette + last * 48, 48) == 0
        ? uint64_t(uintptr_t(item)) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
  }

  // What is needed of a vertex shader that poses characters.
  struct Shader {
    struct Value { uint32_t offset, size; const char* name; };
    Com<D3D11VertexShader> owner;
    bool usable = false;
    uint32_t palette = 0, bones = 0, camera = 0;
    std::vector<Value> values; // all but pose and camera
  };

  static const Shader* shaderOf(const D3D11ContextState& s) {
    static std::unordered_map<const D3D11VertexShader*, Shader> known;
    static const D3D11VertexShader* last = nullptr;
    static const Shader* lastFound = nullptr;
    const D3D11VertexShader* vs = s.vs.shader.ptr();
    if (vs == last) return lastFound;
    auto [at, fresh] = known.try_emplace(vs);
    Shader& out = at->second;
    if (fresh) {
      out.owner = s.vs.shader;
      const auto* common = s.vs.shader->GetCommonShader();
      const auto* reflection = common->GetReflection();
      const auto& layouts = deriveKenshiOgreB0Layouts(common);
      if (layouts.bonePaletteOffset != SIZE_MAX && !isKenshiFarmShader(common) && reflection && reflection->isValid()) {
        const auto* binding = reflection->findBinding(DxbcResourceKind::CBuffer, 0);
        bool other = binding == nullptr, camera = false;
        for (const auto& b : reflection->resourceBindings()) other |= b.kind != DxbcResourceKind::CBuffer || b.bindPoint != 0 || b.bindCount != 1;
        if (!other) for (const auto& block : reflection->constantBuffers()) if (block.name == binding->name)
          for (const auto& v : block.variables) {
            if (v.name == "viewProjectionMatrix" && v.size == 64) { camera = true; out.camera = v.offset; }
            // waterLine is read afresh for every draw. worldMatrix is the first bone and not used by these shaders.
            else if (v.offset != layouts.bonePaletteOffset && v.name != "worldMatrix" && v.name != "waterLine")
              out.values.push_back({ v.offset, v.size, v.name.c_str() });
          }
        out.palette = uint32_t(layouts.bonePaletteOffset);
        out.bones = layouts.bonePaletteBones;
        out.usable = camera;
      }
    }
    last = vs;
    return lastFound = &out;
  }

  // The part's own mesh data, to find the bones it uses.
  struct Streams {
    const D3D11Buffer* weights = nullptr;
    const D3D11Buffer* indices = nullptr;
    size_t weightOffset = 0, indexOffset = 0;
    uint32_t weightStride = 0, indexStride = 0, vertices = 0, influences = 0;
    bool explicitWeights = false;
  };

  struct Entry {
    Key input;
    prepared_terrain_detail::Dependencies dependencies;
    DrawCallState draw; // without bones
    DrawParameters params {};
    Streams streams;
    bool restorable = false;
    uint32_t lastUsed = 0;
  };

  // Worked out in full by the first part of every frame.
  struct FrameCamera {
    uint32_t frame = UINT32_MAX;
    uint8_t raw[64] {};
    const void* target = nullptr;
    D3D11_VIEWPORT viewport {};
    DrawCallTransforms transforms;
  };

  using Marks = std::vector<std::pair<size_t, std::string>>;

  struct State {
    const void* owner = nullptr;
    uint64_t epoch = 0;
    uint32_t frame = UINT32_MAX, swept = 0, added = 0, hits = 0;
    bool names = false, wanted = false, clip = false;
    Parts mode = Parts::Normal;
    FrameCamera camera;
    std::unordered_map<uint64_t, Entry> entries;
    std::unordered_set<uint64_t> distrusted; // always prepared in full, after a check found a difference
    uint32_t checks = 0, alarms = 0;
    std::unordered_map<uint64_t, std::pair<Key, Marks>> before; // while comparing: what each part was drawn with
    Key key; // of the draw at hand
    Marks marks;
  };
  static State state; // the game's own drawing thread only

  static uint64_t nanoseconds() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }

  static void changed(const std::string& what) {
    std::lock_guard<std::mutex> lock(kenshi_cpu::drawMutex);
    ++kenshi_cpu::partChanges[what];
  }

  // All the game sets for a draw, but pose and camera. Null, or why the draw cannot take the short way.
  static const char* describe(Key& k, Marks* marks, const D3D11ContextState& s, const Shader& shader,
                              const uint8_t* constants, size_t size, UINT count, UINT start, INT base, VkExtent2D output) {
    const auto mark = [&](const std::string& name) { if (marks) marks->emplace_back(k.bytes.size(), name); };
    if (s.gs.shader.ptr() || s.hs.shader.ptr() || s.ds.shader.ptr() || s.pr.predicateObject.ptr()) return "other stages";
    for (const auto& target : s.so.targets) if (target.buffer.ptr()) return "other stages";
    for (const auto& view : s.ps.unorderedAccessViews) if (view.ptr()) return "other stages";
    if (marks) mark("shaders");
    k.add(s.vs.shader.ptr()); k.add(s.ps.shader.ptr()); k.add(s.ia.inputLayout.ptr()); k.add(s.ia.primitiveTopology);
    if (marks) mark("mesh");
    k.add(count); k.add(start); k.add(base);
    const auto stream = [&](D3D11Buffer* b) {
      return b != nullptr && b->GetMapMode() == D3D11_COMMON_BUFFER_MAP_MODE_NONE && terrain_dependencies::source(k, b);
    };
    const uint32_t slots = terrain_dependencies::vertexSlots(s);
    for (uint32_t slot = 0; slot < s.ia.vertexBuffers.size(); ++slot) {
      if (!(slots >> slot & 1u)) continue;
      const auto& vb = s.ia.vertexBuffers[slot];
      if (!stream(vb.buffer.ptr())) return "mesh the game rewrites";
      k.add(vb.offset); k.add(vb.stride);
    }
    if (!stream(s.ia.indexBuffer.buffer.ptr())) return "mesh the game rewrites";
    k.add(s.ia.indexBuffer.offset); k.add(s.ia.indexBuffer.format);

    for (const auto& v : shader.values) {
      if (v.offset > size || v.size > size - v.offset) return "values out of reach";
      if (marks) mark(v.name);
      k.data(constants + v.offset, v.size);
    }
    const auto& pixel = terrain_dependencies::psKeyLayout(s);
    const auto& cb = s.ps.constantBuffers[0];
    if (!pixel.valid || pixel.extraConstantBufferSlot != UINT32_MAX || cb.buffer == nullptr) return "pixel shader";
    const size_t all = cb.buffer->Desc()->ByteWidth, from = size_t(cb.constantOffset) * 16;
    const size_t end = cb.constantCount ? std::min(all, from + size_t(cb.constantCount) * 16) : all;
    const auto* values = static_cast<const uint8_t*>(cb.buffer->GetMappedSlice().mapPtr);
    if (values == nullptr || from >= end) return "values out of reach";
    for (const auto& [offset, bytes] : pixel.variables) {
      if (offset > end - from || bytes > end - from - offset) return "values out of reach";
      if (marks) {
        std::string name = "pixel shader value";
        for (const auto& block : s.ps.shader->GetCommonShader()->GetReflection()->constantBuffers())
          for (const auto& v : block.variables) if (v.offset == offset && v.size == bytes) name = v.name;
        mark(name);
      }
      k.data(values + from + offset, bytes);
    }

    if (marks) mark("textures");
    for (const uint32_t i : pixel.textureSlots) {
      const auto* srv = s.ps.shaderResources.views[i].ptr();
      k.add(i); k.add(srv);
      if (srv == nullptr) continue;
      const Rc<DxvkImageView> view = s.ps.shaderResources.views[i]->GetImageView();
      if (view == nullptr) return "textures";
      k.add(view->cookie()); k.add(view->image()->getHash());
    }
    for (const uint32_t i : pixel.samplerSlots) { k.add(i); k.add(s.ps.samplers[i]); }

    if (marks) mark("drawing states");
    k.add(s.om.cbState); k.add(s.om.dsState); k.add(s.om.blendFactor); k.add(s.om.sampleMask); k.add(s.om.stencilRef);
    k.add(s.rs.state); k.add(s.rs.numViewports);
    if (marks) mark("target");
    k.add(s.rs.viewports[0]); k.add(output.width); k.add(output.height);
    for (const auto& target : s.om.renderTargetViews) k.add(target.ptr());
    k.add(s.om.depthStencilView.ptr());
    return nullptr;
  }

  // A check during play found a difference: whatever is drawn like this takes the full way from now on.
  // Many of them, or several close together, mean that the short way itself is at fault.
  static void foundWrong(uint64_t hash, const std::string& what) {
    { std::lock_guard<std::mutex> lock(kenshi_cpu::drawMutex); ++kenshi_cpu::partAlarms[what]; }
    state.entries.erase(hash);
    state.distrusted.insert(hash);
    if (++state.alarms < 8u && state.distrusted.size() < 256u) {
      Logger::warn("[Kenshi] A character part came out different the short way (" + what + ") and is prepared in full from now on.");
      return;
    }
    kenshi_cpu::shortPathWrong.store(true, std::memory_order_relaxed);
    state.wanted = false;
    Logger::err("[Kenshi] The short character path gave another result than the full one and is off until the next start.");
  }

  // One draw of a part, for as long as SubmitDraw works on it.
  struct Draw {
    const Shader* shader = nullptr; // null: not a character part
    const uint8_t* constants = nullptr;
    size_t size = 0;
    uint64_t name = 0;
    UINT count = 0, start = 0;
    INT base = 0;
    VkExtent2D output {};
    bool keyed = false, looked = false, sent = false, taken = false;
    bool duplicate = false; // drawn before in this frame, which both ways leave out
    const char* refused = nullptr;
    uint64_t hash = 0;
    Entry* entry = nullptr;
    std::optional<DrawCallState> prepared; // the short way, to compare with the full one
    Streams streams;
    uint64_t since = 0, extra = 0;

    // The palette is there and can be read.
    bool begin(const D3D11ContextState& s) {
      if (s.vs.shader == nullptr || s.ps.shader == nullptr) return false;
      const Shader* found = shaderOf(s);
      const auto& cb = s.vs.constantBuffers[0];
      if (!found->usable || cb.buffer == nullptr) return false;
      const size_t all = cb.buffer->Desc()->ByteWidth, from = size_t(cb.constantOffset) * 16;
      const size_t end = cb.constantCount ? std::min(all, from + size_t(cb.constantCount) * 16) : all;
      const auto* values = static_cast<const uint8_t*>(cb.buffer->GetMappedSlice().mapPtr);
      if (values == nullptr || from >= end || size_t(found->palette) + size_t(found->bones) * 48 > end - from
       || size_t(found->camera) + 64 > end - from) return false;
      shader = found;
      constants = values + from;
      size = end - from;
      return true;
    }

    void identify() {
      static const Engine engine = findEngine();
      if (engine.table != nullptr) name = readReference(engine, constants + shader->palette, shader->bones);
    }

    bool cameraKnown(const D3D11ContextState& s) const {
      const auto& c = state.camera;
      return c.frame == state.frame && c.target == s.om.renderTargetViews[0].ptr()
        && std::memcmp(c.raw, constants + shader->camera, sizeof(c.raw)) == 0
        && std::memcmp(&c.viewport, &s.rs.viewports[0], sizeof(c.viewport)) == 0;
    }

    void describeOnce(const D3D11ContextState& s) {
      if (keyed) return;
      keyed = true;
      state.key.bytes.clear();
      state.marks.clear();
      refused = describe(state.key, state.mode == Parts::Compare ? &state.marks : nullptr, s, *shader, constants, size, count, start, base, output);
      hash = XXH3_64bits(state.key.bytes.data(), state.key.bytes.size());
    }

    bool find(const D3D11ContextState& s) {
      looked = true;
      describeOnce(s);
      if (refused != nullptr) return false;
      if (!state.distrusted.empty() && state.distrusted.count(hash)) { refused = "found different before"; return false; }
      const auto at = state.entries.find(hash);
      if (at == state.entries.end() || !(at->second.input == state.key)) return false;
      entry = &at->second;
      entry->lastUsed = state.frame;
      return true;
    }

    // While comparing: what is different from the last time this part was drawn.
    void explain() {
      if (refused != nullptr) { changed(refused); return; }
      if (!looked) { changed("first of its view"); return; }
      if (entry != nullptr || !keyed) return;
      const auto at = state.before.find(name);
      std::string what = "first seen";
      if (name != 0 && at != state.before.end()) {
        const auto& old = at->second.first.bytes;
        const auto& now = state.key.bytes;
        const size_t first = size_t(std::mismatch(now.begin(), now.begin() + std::min(now.size(), old.size()), old.begin()).first - now.begin());
        what = "not kept yet";
        if (first < now.size()) for (const auto& [from, label] : state.marks) if (from <= first) what = label;
      }
      changed(what);
    }

    ~Draw() {
      // Ready to be sent the short way, but the full capture turned it down.
      if (prepared && !sent) {
        if (state.mode == Parts::Compare) {
          kenshi_cpu::count(kenshi_cpu::Ready);
          if (!duplicate) {
            kenshi_cpu::count(kenshi_cpu::Differed);
            kenshi_cpu::count(kenshi_cpu::Dropped);
          }
        } else if (!duplicate) {
          foundWrong(hash, "not sent in full");
        }
      }
      if (!since || !sent) return;
      const uint64_t spent = nanoseconds() - since;
      kenshi_cpu::count(taken ? kenshi_cpu::ShortCount : kenshi_cpu::FullCount);
      kenshi_cpu::count(taken ? kenshi_cpu::ShortTime : kenshi_cpu::FullTime, spent - std::min(spent, extra));
    }
  };

  // Settings are read once per frame of the game.
  static void beginFrame(const void* owner, bool allowed) {
    const uint32_t frame = kenshiGameFrame();
    const uint64_t epoch = prepared_terrain::epoch.load(std::memory_order_relaxed);
    if (state.owner != owner || state.epoch != epoch) {
      state.entries.clear();
      state.owner = owner;
      state.epoch = epoch;
      state.camera.frame = UINT32_MAX;
      if (state.mode == Parts::Compare) changed("settings or scene changed");
    }
    if (state.frame == frame) return;
    state.frame = frame;
    state.added = 0;
    state.mode = kenshi_cpu::parts.load(std::memory_order_relaxed);
    if (state.mode != Parts::Compare) state.before.clear();
    state.names = KenshiOptions::kenshiExactCharacterParts();
    state.clip = KenshiOptions::kenshiInteriorClip();
    const bool chosen = KenshiOptions::kenshiShortCharacterPath() && !kenshi_cpu::shortPathWrong.load(std::memory_order_relaxed);
    state.wanted = allowed && (chosen || state.mode != Parts::Normal)
      && !RtxOptions::significanceCulling() && RtxOptions::skyBoxGeometries().empty();
    if (!state.wanted) state.entries.clear();
    // Nothing the game no longer draws is kept.
    if (frame - state.swept > 60u) {
      state.swept = frame;
      for (auto i = state.entries.begin(); i != state.entries.end();)
        i = frame - i->second.lastUsed > 120u ? state.entries.erase(i) : std::next(i);
    }
  }

  // What differs between two preparations of the same draw, as bits of PartCount.
  static uint32_t differences(const DrawCallState& a, const DrawCallState& b, const DrawParameters& pa, const DrawParameters& pb) {
    namespace same = prepared_terrain_detail;
    const auto differ = [&](auto&& list) { Key x, y; list(x, a); list(y, b); return !(x == y); };
    uint32_t out = 0;
    if (differ([](Key& k, const DrawCallState& d) {
      const auto& s = d.getSkinningState();
      k.add(s.numBones); k.add(s.numBonesPerVertex); k.add(s.boneHash); k.add(s.minBoneIndex); k.add(s.explicitWeights);
      k.add(s.usedBoneMask); k.add(s.paletteHash);
      k.data(s.pBoneMatrices.data(), s.pBoneMatrices.size() * sizeof(Matrix4));
    })) out |= 1u << kenshi_cpu::Pose;
    if (differ([](Key& k, const DrawCallState& d) {
      same::transformKey(k, d.getTransformData());
      k.add(d.minZ); k.add(d.maxZ); k.add(d.cameraType); k.add(d.allowMainCameraUpdate);
    })) out |= 1u << kenshi_cpu::Camera;
    if (differ([](Key& k, const DrawCallState& d) {
      const auto& g = d.getGeometryData();
      same::geometryKey(k, g);
      same::bufferKey(k, g.blendWeightBuffer); same::bufferKey(k, g.blendIndicesBuffer);
      same::bufferKey(k, g.kenshiPartMaskBuffer); same::bufferKey(k, g.kenshiBloodProjectionBuffer);
      k.add(g.kenshiHiddenMask); k.add(g.numBonesPerVertex); k.add(g.hashes); k.add(g.opacityMicromapLayout.get());
      k.add(g.boundingBox.minPos); k.add(g.boundingBox.maxPos); k.add(g.postVsCaptureIdentity); k.add(g.externalMaterial);
    })) out |= 1u << kenshi_cpu::Geometry;
    if (!material_reuse::sameOutput(a.getMaterialData(), b.getMaterialData()) || differ([](Key& k, const DrawCallState& d) {
      const auto& m = d.getMaterialData();
      same::textureKey(k, m.kenshiBloodTexture); k.add(m.kenshiBloodSampler.ptr());
      k.add(m.kenshiBloodAmounts); k.add(m.kenshiBloodScale); k.add(m.kenshiBloodColor);
      k.add(m.kenshiDistantTown); k.add(m.kenshiWetMode); k.add(m.kenshiEntityWetness);
    })) out |= 1u << kenshi_cpu::Material;
    if (differ([](Key& k, const DrawCallState& d) {
      k.add(d.getCategoryFlags().raw()); k.add(d.zEnable); k.add(d.zWriteEnable); k.add(d.stencilEnabled);
      k.add(d.usesVertexShader); k.add(d.usesPixelShader); k.add(d.programmableVertexShaderBytecodeHash);
      k.add(d.isDrawingToRaytracedRenderTarget); k.add(d.isUsingRaytracedRenderTarget); k.add(d.skyAutoDetected);
      k.add(d.kenshiDirectFamily); k.add(d.kenshiCameraOnly); k.add(d.getFogState().mode);
    }) || std::memcmp(&pa, &pb, sizeof(pa)) != 0) out |= 1u << kenshi_cpu::Other;
    return out;
  }
}

  // Gives a copy of the kept draw the pose and camera of this one.
  bool D3D11Rtx::PrepareKenshiPart(const kenshi_parts::Draw& part, DrawCallState& out) {
    const auto& s = m_context->m_state;
    const auto& e = *part.entry;
    SkinningData skin;
    if (!readKenshiOgreBonePalette(part.constants, part.shader->palette, part.size, part.shader->bones, skin)) return false;
    skin.numBonesPerVertex = e.streams.influences;
    skin.explicitWeights = e.streams.explicitWeights;
    applyKenshiBoneUsage(e.streams.weights, e.streams.weightOffset, e.streams.weightStride,
      e.streams.indices, e.streams.indexOffset, e.streams.indexStride, e.streams.vertices, skin);
    out.skinningData = std::move(skin);
    // The camera is the frame's, the rest is as in SubmitDraw.
    const Matrix4 textureTransform = out.transformData.textureTransform;
    const auto texgenMode = out.transformData.texgenMode;
    out.transformData = kenshi_parts::state.camera.transforms;
    out.transformData.textureTransform = textureTransform;
    out.transformData.texgenMode = texgenMode;
    out.transformData.enableClipPlane = kenshi_parts::state.clip
      && s_interiorVolumeDraws.load(std::memory_order_relaxed) > 0u && s_interiorBoundsReady.load(std::memory_order_acquire)
      && kenshiIsInteriorCullable(s.ps.shader->GetCommonShader());
    auto& material = out.materialData;
    if (material.kenshiWetMode == KenshiWetMode::Entity || material.kenshiWetMode == KenshiWetMode::EntityCharacter)
      material.kenshiEntityWetness = kenshiReadEntityWetness(s.vs.shader->GetCommonShader(), s.vs.constantBuffers[0]);
    return true;
  }

  // The end of SubmitDraw for a part that took the short way, with everything else a draw leaves behind.
  void D3D11Rtx::SubmitKenshiPart(kenshi_parts::Draw& part, DrawCallState&& dcs) {
    part.sent = part.taken = true;
    const auto cameraVersion = native_camera_audit::currentVersion();
    const auto nativeCameraAudit = native_camera_audit::capture(cameraVersion);
    ++m_submitRejectStats.total;
    ++m_submitRejectStats.accepted;
    ++m_submitRejectStats.sceneCandidates;
    ++m_submitRejectStats.sceneAccepted;
    ++m_submitRejectStats.realSceneAccepted;
    s_processWideSubmittedDraws.fetch_add(1u, std::memory_order_relaxed);
    s_frameSubmittedWithoutCapture.fetch_add(1u, std::memory_order_relaxed);
    ++s_kenshiSkinnedDraws;
    ++s_kenshiSkinnedObjectSpaceDraws;
    if (dcs.transformData.enableClipPlane) s_interiorClipMarked.fetch_add(1u, std::memory_order_relaxed);
    m_hasSeenRealSceneProjection = true;
    m_lastRealCameraFrameId = m_context->m_device->getCurrentFrameId();
    terrain_dependencies::globals(m_context->m_state, kenshiGameFrame());
    dcs.drawCallID = m_drawCallID++;
    dcs.kenshiPart = part.name;
    const auto dedupe = makeInstanceDedupeKey(dcs.geometryData, dcs.transformData.objectToWorld, dcs.skinningData);
    if (kDedupeDuplicateScenePassDraws && !s_frameSubmittedGeometryKeys.insert(XXH3_64bits(&dedupe, sizeof(dedupe))).second) {
      ++s_frameDuplicatePassDraws;
      return;
    }
    terrain_restore::commit(m_context, part.entry->restorable, m_allowNativeRasterForCurrentDraw);
    terrain_profile::count(terrain_profile::Accepted);
    m_context->EmitCs([params = part.entry->params, dcs = std::move(dcs), nativeCameraAudit](DxvkContext* ctx) mutable {
      kenshi_camera_audit::SubmissionScope cameraAudit(ctx->getDevice().ptr(), nativeCameraAudit);
      static_cast<RtxContext*>(ctx)->commitGeometryToRT(params, dcs, false, true);
    });
    if (m_allowNativeRasterForCurrentDraw && !terrain_restore::deferRestore(m_context))
      m_context->RestoreState();
    m_allowNativeRasterForCurrentDraw = false;
    if (++m_drawsSinceFlush >= m_drawsPerFlush) {
      m_drawsSinceFlush = 0;
      m_context->FlushCsChunk();
    }
  }

  // A part that was prepared in full: compares, or keeps it for the next frames.
  void D3D11Rtx::FinishKenshiPart(kenshi_parts::Draw& part, DrawCallState& dcs, const DrawParameters& params, bool plain, bool restorable) {
    using namespace kenshi_parts;
    dcs.kenshiPart = part.name;
    part.sent = true;
    const uint64_t since = part.since ? nanoseconds() : 0;
    if (state.mode == Parts::Compare) {
      kenshi_cpu::count(kenshi_cpu::Drawn);
      if (part.name != 0) kenshi_cpu::count(kenshi_cpu::Named);
    }
    if (state.wanted) {
      const auto& s = m_context->m_state;
      if (!plain) part.refused = "not a plain part of the scene";
      if (plain && !part.cameraKnown(s)) {
        auto& c = state.camera;
        c.frame = state.frame;
        std::memcpy(c.raw, part.constants + part.shader->camera, sizeof(c.raw));
        c.target = s.om.renderTargetViews[0].ptr();
        c.viewport = s.rs.viewports[0];
        c.transforms = dcs.transformData;
      }
      if (plain) part.describeOnce(s);
      if (state.mode == Parts::Compare) part.explain();
      if (plain && !part.looked) part.find(s);
      if (part.prepared) {
        uint32_t found = 0;
        bool wrong = !dcs.finalizeGeometryHashes();
        if (!wrong) {
          dcs.finalizeGeometryBoundingBox();
          found = differences(*part.prepared, dcs, part.entry->params, params);
          wrong = found != 0;
          if (state.mode == Parts::Compare) {
            kenshi_cpu::count(kenshi_cpu::Ready);
            if (wrong) kenshi_cpu::count(kenshi_cpu::Differed);
            for (uint32_t i = kenshi_cpu::Pose; i <= kenshi_cpu::Other; ++i)
              if (found >> i & 1u) kenshi_cpu::count(kenshi_cpu::PartCount(i));
          }
        }
        if (wrong && state.mode != Parts::Compare) {
          static constexpr const char* names[] = { "pose", "camera", "shape", "material", "other" };
          std::string what = found ? "" : "no mesh";
          for (uint32_t i = kenshi_cpu::Pose; i <= kenshi_cpu::Other; ++i)
            if (found >> i & 1u) what += (what.empty() ? "" : " and ") + std::string(names[i - kenshi_cpu::Pose]);
          part.entry = nullptr;
          foundWrong(part.hash, what);
        }
      } else if (part.entry == nullptr && part.refused == nullptr && state.added < 64u && state.entries.size() < 4096u
              && state.epoch == prepared_terrain::epoch.load(std::memory_order_relaxed) && dcs.finalizeGeometryHashes()) {
        dcs.finalizeGeometryBoundingBox();
        ++state.added;
        Entry e;
        e.input = state.key;
        e.dependencies.retain(s, true);
        e.draw = dcs;
        e.draw.skinningData = SkinningData();
        e.params = params;
        e.streams = part.streams;
        e.restorable = restorable;
        e.lastUsed = state.frame;
        state.entries.insert_or_assign(part.hash, std::move(e));
      }
      if (state.mode == Parts::Compare && part.name != 0 && part.keyed) state.before[part.name] = { state.key, state.marks };
    }
    if (since) part.extra += nanoseconds() - since;
  }
