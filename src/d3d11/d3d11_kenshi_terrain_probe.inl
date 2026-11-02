// Included inside namespace dxvk. No D3D11Rtx layout changes.
namespace terrain_probe_front {
  std::shared_ptr<const terrain_probe::Sample> capture(const D3D11ContextState& state,
      DrawCallState& draw, uint32_t frame) {
    const uint64_t request = terrain_probe::request.load(std::memory_order_acquire);
    if (!request || !terrain_audit::family(draw.programmableVertexShaderBytecodeHash)
        || !kenshi_telemetry::enabled() || !kenshi_telemetry::fileOutputEnabled()) return {};
    static thread_local uint64_t seen = 0, bytes = 0;
    static thread_local uint32_t captureFrame = 0, count = 0, candidates = 0;
    if (seen != request) { seen = request; captureFrame = frame; count = candidates = 0; bytes = 0; }
    if (frame != captureFrame) {
      uint64_t expected = request;
      terrain_probe::request.compare_exchange_strong(expected, 0);
      KENSHI_DIAGNOSTIC_INFO(str::format("[TerrainProbe V822] selection ticket=", request >> 32,
        " frame=", captureFrame, " candidates=", candidates, " selected=", count, " cpuBytes=", bytes));
      return {};
    }
    const auto& g = draw.getGeometryData();
    const auto& t = draw.getTransformData();
    const float u = float((request >> 16) & 65535) / 65535.f;
    const float v = float(request & 65535) / 65535.f;
    const Matrix4 viewToWorld = inverse(t.worldToView);
    Vector4 q = inverse(t.viewToProjection) * Vector4(2.f * u - 1.f, 1.f - 2.f * v, 0.5f, 1.f);
    if (!std::isfinite(q.w) || std::abs(q.w) < 1e-12f) return {};
    q = q / q.w;
    const Vector4 worldOrigin = viewToWorld * Vector4(0, 0, 0, 1);
    Vector4 worldDirection = viewToWorld * Vector4(q.x, q.y, q.z, 0);
    const float length = std::sqrt(worldDirection.x * worldDirection.x + worldDirection.y * worldDirection.y + worldDirection.z * worldDirection.z);
    if (!std::isfinite(length) || length < 1e-12f) return {};
    worldDirection = worldDirection / length;
    const Matrix4 worldToObject = inverse(t.objectToWorld);
    const Vector4 localOrigin = worldToObject * worldOrigin;
    const Vector4 localDirection = worldToObject * worldDirection;
    const auto& box = g.boundingBox;
    if (!terrain_probe::rayBox(&localOrigin.x, &localDirection.x, &box.minPos.x, &box.maxPos.x)) return {};
    ++candidates;
    if (count >= terrain_probe::maxTiles) return {};
    auto sample = std::make_shared<terrain_probe::Sample>();
    sample->ticket = uint32_t(request >> 32); sample->frame = frame; sample->draw = draw.drawCallID;
    sample->topology = uint32_t(g.topology);
    std::memcpy(sample->origin, &worldOrigin.x, 12);
    std::memcpy(sample->direction, &worldDirection.x, 12);
    std::memcpy(sample->objectToWorld, &t.objectToWorld[0][0], 64);
    sample->position = terrain_probe::describe(g.positionBuffer, g.vertexCount, true);
    sample->index = terrain_probe::describe(g.indexBuffer, g.indexCount, false);
    if (bytes + sample->position.bytes + sample->index.bytes > terrain_probe::maxBytes) return {};
    const void* pos = sample->position.bytes ? g.positionBuffer.mapPtr(g.positionBuffer.offsetFromSlice()) : nullptr;
    if (!pos && sample->position.bytes) for (const auto& b : state.ia.vertexBuffers) {
      if (b.buffer != nullptr && b.buffer->GetBuffer() == g.positionBuffer.buffer()) {
        pos = b.buffer->GetVertexShadow(sample->position.offset, sample->position.bytes); break;
      }
    }
    const void* idx = sample->index.bytes ? g.indexBuffer.mapPtr(g.indexBuffer.offsetFromSlice()) : nullptr;
    const auto& ib = state.ia.indexBuffer;
    if (!idx && sample->index.bytes && ib.buffer != nullptr && ib.buffer->GetBuffer() == g.indexBuffer.buffer())
      idx = ib.buffer->GetIndexShadow(sample->index.offset, sample->index.bytes);
    if (pos) sample->position.cpu.assign(static_cast<const uint8_t*>(pos), static_cast<const uint8_t*>(pos) + sample->position.bytes);
    if (idx) sample->index.cpu.assign(static_cast<const uint8_t*>(idx), static_cast<const uint8_t*>(idx) + sample->index.bytes);
    bytes += sample->position.cpu.size() + sample->index.cpu.size(); ++count;
    return sample;
  }
}
