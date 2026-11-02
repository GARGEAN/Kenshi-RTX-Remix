// Included after both cache definitions, inside namespace dxvk.
namespace native_vram_census {
  enum : uint32_t { Full = 1, Material = 2, Attribute = 4, Ordinary = 8, Context = 16 };
  struct Root {
    uint32_t mask = 0, publicRefs = 0, privateRefs = 0;
    bool outside = false;
  };
  struct View : Root {
    const void* resource = nullptr;
    uint32_t actualPublic = 0, actualPrivate = 0;
  };
  struct Census {
    std::unordered_map<const void*, Root> resources;
    std::unordered_map<const void*, View> views;
    void buffer(D3D11Buffer* b, uint32_t mask) {
      if (!b) return;
      auto& root = resources[b]; root.mask |= mask; ++root.publicRefs;
    }
    template<typename T>
    void view(T* v, uint32_t mask, bool publicRef = true) {
      if (!v) return;
      auto& root = views[v]; root.mask |= mask;
      ++(publicRef ? root.publicRefs : root.privateRefs);
      root.resource = v->GetViewInfo().pResource;
      root.actualPublic = v->GetPublicRefCount();
      root.actualPrivate = v->GetPrivateRefCount();
    }
    void dependencies(const prepared_terrain_detail::Dependencies& d, uint32_t mask) {
      for (const auto& b : d.buffers) buffer(b.ptr(), mask);
      for (const auto& v : d.views) view(v.ptr(), mask);
      for (const auto& v : d.targets) view(v.ptr(), mask, false);
      view(d.depthView.ptr(), mask, false);
    }
    template<typename T>
    void stage(const T& s) {
      for (const auto& cb : s.constantBuffers) buffer(cb.buffer.ptr(), Context);
      for (const auto& v : s.shaderResources.views) view(v.ptr(), Context);
    }
    void context(const D3D11ContextState& s) {
      stage(s.vs); stage(s.ps); stage(s.hs); stage(s.ds); stage(s.gs); stage(s.cs);
      for (const auto& vb : s.ia.vertexBuffers) buffer(vb.buffer.ptr(), Context);
      buffer(s.ia.indexBuffer.buffer.ptr(), Context);
      buffer(s.id.argBuffer.ptr(), Context); buffer(s.id.cntBuffer.ptr(), Context);
      for (const auto& target : s.so.targets) buffer(target.buffer.ptr(), Context);
      for (const auto& v : s.om.renderTargetViews) view(v.ptr(), Context, false);
      view(s.om.depthStencilView.ptr(), Context, false);
      for (const auto& v : s.ps.unorderedAccessViews) view(v.ptr(), Context);
      for (const auto& v : s.cs.unorderedAccessViews) view(v.ptr(), Context);
    }
  };
  static void sample(const D3D11ContextState& state, uint32_t frame) {
    if (!kenshi_telemetry::enabled()) return;
    using Clock = std::chrono::steady_clock;
    static auto last = Clock::now();
    static uint32_t samples = 0, request = 0;
    const auto now = Clock::now();
    const auto pending = vram_census::registry().requested.load(std::memory_order_relaxed);
    if (samples >= 32 || now - last < std::chrono::seconds(5)
     || (pending == request && now - last < std::chrono::seconds(60))) return;
    last = now; request = pending; ++samples;
    Census c;
    for (const auto& entry : prepared_terrain_detail::cache.entries)
      c.dependencies(entry.second.dependencies, Full);
    for (const auto& entry : prepared_terrain_detail::cache.materials)
      c.dependencies(entry.second.dependencies, Material);
    for (const auto& entry : terrain_dependencies::attributes)
      for (const auto& b : entry.second.sources) c.buffer(b.ptr(), Attribute);
    for (const auto& entry : material_reuse::cache.entries) {
      for (const auto& v : entry.second.views) c.view(v.ptr(), Ordinary);
      for (const auto& v : entry.second.targets) c.view(v.ptr(), Ordinary);
    }
    c.context(state);
    for (const auto& entry : c.views) {
      const auto& view = entry.second;
      auto& resource = c.resources[view.resource];
      resource.mask |= view.mask;
      ++resource.privateRefs; // One resource-private ref per distinct D3D view.
      resource.outside |= view.actualPublic != view.publicRefs
        || view.actualPrivate != view.privateRefs + (view.actualPublic != 0 ? 1u : 0u);
    }
    struct Total { uint64_t bytes = 0; uint32_t count = 0; };
    Total totals[2][32][2] {};
    uint64_t hostBytes = 0;
    const auto native = vram_census::snapshot();
    for (const auto& row : native) {
      if (!row.local) { hostBytes += row.bytes; continue; }
      const auto it = c.resources.find(row.owner);
      const Root root = it == c.resources.end() ? Root{} : it->second;
      // Residual refs include Kenshi, other contexts and unmeasured bridge
      // owners. Never label them all as game refs. Equality is conservative
      // when another thread changes a count during this bounded sample.
      const bool outside = root.outside || row.publicRefs != root.publicRefs
        || row.privateRefs != root.privateRefs + (row.publicRefs != 0 ? 1u : 0u);
      auto& total = totals[row.image ? 1 : 0][root.mask][outside ? 1 : 0];
      total.bytes += row.bytes; ++total.count;
    }
    KENSHI_DIAGNOSTIC_INFO(str::format("[NativeOwners V853] frame=", frame,
      " sample=", samples, " registry=", native.size(), " hostOnlyKiB=", hostBytes >> 10,
      " roots=1:terrainFull,2:terrainMaterial,4:terrainAttribute,8:ordinaryMaterial,16:currentContext",
      " cacheOnlyD3D=(roots&15)&&!(roots&16)&&!outside; backendRefsNotMeasured=1"));
    for (uint32_t image = 0; image < 2; ++image)
      for (uint32_t mask = 0; mask < 32; ++mask)
        for (uint32_t outside = 0; outside < 2; ++outside) {
          const auto& total = totals[image][mask][outside];
          if (!total.count) continue;
          KENSHI_DIAGNOSTIC_INFO(str::format("[NativeOwners V853] frame=", frame,
            " kind=", image ? "imageAllocation" : "bufferLogical", " roots=", mask,
            " outside=", outside, " objects=", total.count, " KiB=", total.bytes >> 10));
        }
    KENSHI_DIAGNOSTIC_INFO(str::format("[NativeOwners V853] frame=", frame, " sampleUs=",
      std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - now).count()));
  }
}
