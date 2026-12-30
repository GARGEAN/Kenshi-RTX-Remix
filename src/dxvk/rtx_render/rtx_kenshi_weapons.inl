// Included inside dxvk, before rtx_opaque_preparation.inl. Finds the weapon,
// armour and skeleton textures of the game among those it draws with and swaps in
// the polished ones made by rtx_kenshi_weapons.h and rtx_kenshi_armour.h.
// Everything but the worker runs on the CS thread.
namespace kenshi_weapons {
  struct Strip { // a small level of a texture on its way back from the GPU, to find out which picture it is
    uint64_t cookie = 0;
    Rc<DxvkImageView> view;
    uint32_t width = 0, height = 0;
    VkDeviceSize offset = 0;
  };
  struct Job {
    uint64_t cookie = 0;       // asking which picture this is
    std::vector<uint8_t> data;
    int picture = 0;           // or to be polished
    bool dyed = false;
    uint32_t width = 0;
    Settings settings;
  };
  struct Reply { Job job; Polished made; };
  struct Seen { int picture = 0; uint32_t width = 0; }; // 0: none of ours, or not known yet
  struct Known {
    Rc<DxvkImageView> colour, metal;
    VkFormat format = VK_FORMAT_UNDEFINED;
    XXH64_hash_t hash = 0;
    uint32_t width = 0, serial = 0; // of the finest level the game loaded
    float gloss = 1.f;              // the game's factor on it
    Settings settings;
    bool busy = false, done = false;
  };

  class Worker {
  public:
    explicit Worker(std::filesystem::path game) : m_game(std::move(game)) {
      m_thread = std::thread([this] { run(); });
      SetThreadPriority(m_thread.native_handle(), THREAD_PRIORITY_BELOW_NORMAL);
    }
    ~Worker() {
      { std::lock_guard<std::mutex> lock(m_mutex); m_stop = true; }
      m_wake.notify_all();
      if (m_thread.joinable()) m_thread.join();
    }
    void add(Job&& job) {
      { std::lock_guard<std::mutex> lock(m_mutex); m_jobs.push_back(std::move(job)); }
      m_wake.notify_one();
    }
    bool take(Reply& out) {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (m_replies.empty()) return false;
      out = std::move(m_replies.front());
      m_replies.pop_front();
      return true;
    }

  private:
    // The texture was recognised as the game's own file, so that is read instead
    // of copying the whole texture back from the GPU.
    Polished make(const Job& job) const {
      if (isArmour(job.picture)) return polishArmour(m_game, job.picture, job.dyed, job.width, job.settings);
      const File file = readFile(m_game / fileOf(job.picture), job.width);
      if (file.type != 5 || file.width != job.width || file.height != file.width) return {};
      return polish(file.levels[0].data(), file.width, file.height, job.picture, job.settings);
    }
    void run() {
      env::setThreadName("kenshi-metal");
      std::unordered_map<uint64_t, int> pictures;
      try { pictures = readPictures(m_game); readArmourPictures(m_game, pictures); } catch (const std::exception& e) { Logger::warn(str::format("[Kenshi metal] ", e.what())); }
      for (;;) {
        Reply reply;
        {
          std::unique_lock<std::mutex> lock(m_mutex);
          m_wake.wait(lock, [this] { return m_stop || !m_jobs.empty(); });
          if (m_stop) return;
          reply.job = std::move(m_jobs.front());
          m_jobs.pop_front();
        }
        try {
          if (reply.job.picture) reply.made = make(reply.job);
          else if (const auto it = pictures.find(contentOf(reply.job.data.data(), reply.job.data.size())); it != pictures.end()) reply.job.picture = it->second;
        } catch (const std::exception& e) {
          Logger::warn(str::format("[Kenshi metal] ", e.what()));
          reply.made = {};
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        m_replies.push_back(std::move(reply));
      }
    }
    std::filesystem::path m_game;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<Job> m_jobs;
    std::deque<Reply> m_replies;
    bool m_stop = false;
    std::thread m_thread;
  };

  struct State {
    std::unique_ptr<Worker> worker;
    std::unordered_map<uint64_t, Seen> seen; // by view
    std::unordered_map<int, Known> known;    // by keyOf()
    std::deque<Strip> waiting;
    std::vector<Strip> copying;
    Rc<DxvkBuffer> copy;
    uint32_t copyFrame = 0;
    std::unique_ptr<Reply> half;             // its colour is uploaded, its metal follows in the next frame
    Rc<DxvkImageView> halfColour;
    Settings settings, asked;
    float skinGain = 1.f, askedSkinGain = 1.f; // the setting for the gloss of characters
    std::chrono::steady_clock::time_point askedAt {};
    uint32_t serial = 16;                    // lower ones: see serialOf()
  };
  // Never destroyed: its objects need a live device. clear() empties it.
  static State& state() {
    static auto* instance = new State;
    return *instance;
  }
  static void clear() { state() = State {}; }

  static bool weaponsOn() { return KenshiOptions::kenshiWeaponMetal() && KenshiOptions::kenshiObjectGlossMultiplier() > 0.f; }
  static bool armourOn() { return KenshiOptions::kenshiArmourMetal() && KenshiOptions::kenshiObjectGlossMultiplier() > 0.f; }
  static bool isOn(int picture) { return isArmour(picture) ? armourOn() : !isMask(picture) && weaponsOn(); }
  static int keyOf(int picture, bool dyed) { return picture | (dyed ? 1 << 16 : 0); }

  static Seen seenOf(const State& s, const TextureRef& texture) {
    const DxvkImageView* view = texture.getImageView();
    const auto found = view ? s.seen.find(view->cookie()) : s.seen.end();
    return found != s.seen.end() ? found->second : Seen {};
  }
  static bool isPart(int picture, Part part) { return isArmour(picture) ? kArmour[picture - kFirstArmour].part == part : part == Part::Item; }

  // Which of our pictures is drawn with this colour and mask, or 0. asking: not known yet.
  static int pictureOf(const State& s, const TextureRef& colour, const TextureRef& mask, Part part, bool& dyed, bool& asking, uint32_t& width) {
    dyed = asking = false;
    const Seen own = seenOf(s, colour);
    if (!own.picture || !isOn(own.picture) || !isPart(own.picture, part)) return 0;
    width = own.width;
    if (isArmour(own.picture) && (part != Part::Shirt || mask.isValid())) {
      const int found = seenOf(s, mask).picture - kFirstMask;
      dyed = found != 0;
      // Another mask than the game's own: by a mod, which then says what is metal.
      if (dyed && found != kArmour[own.picture - kFirstArmour].mask && (part != Part::Shirt || found != kMaskWhite)) { asking = found < 0; return 0; }
    }
    return own.picture;
  }
  static int pictureOf(const State& s, const LegacyMaterialData& m, bool& dyed, bool& asking, uint32_t& width) {
    dyed = asking = false;
    if (m.kenshiGlossMult <= 0.f || s.seen.empty()) return 0;
    const int picture = pictureOf(s, m.getColorTexture(), m.getColorTexture2(), Part::Item, dyed, asking, width);
    if (!isArmour(picture) || m.kenshiColorMask) return picture;
    return 0;
  }
  static const Known* armourOf(const State& s, const LegacyMaterialData& m) {
    bool dyed, asking; uint32_t width;
    const int picture = pictureOf(s, m, dyed, asking, width);
    const auto known = isArmour(picture) ? s.known.find(keyOf(picture, dyed)) : s.known.end();
    return known != s.known.end() ? &known->second : nullptr;
  }

  // Changes when what apply() does with this material can change.
  static uint32_t serialOf(const LegacyMaterialData& m) {
    const State& s = state();
    bool dyed, asking; uint32_t width;
    const int picture = pictureOf(s, m, dyed, asking, width);
    if (!picture) return asking ? 1 : 0;
    const auto known = s.known.find(keyOf(picture, dyed));
    return known != s.known.end() && known->second.width >= width ? known->second.serial : 2;
  }

  // All of the game's pictures are DXT5 or DXT3, their masks DXT1.
  static uint32_t typeOf(VkFormat format) {
    switch (format) {
    case VK_FORMAT_BC1_RGB_UNORM_BLOCK: case VK_FORMAT_BC1_RGB_SRGB_BLOCK: case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: return 1;
    case VK_FORMAT_BC2_UNORM_BLOCK: case VK_FORMAT_BC2_SRGB_BLOCK: return 3;
    case VK_FORMAT_BC3_UNORM_BLOCK: case VK_FORMAT_BC3_SRGB_BLOCK: return 5;
    default: return 0;
    }
  }
  static void look(State& s, const TextureRef& texture, bool mask) {
    if (!texture.getImageView() || s.seen.count(texture.getImageView()->cookie())) return;
    const Rc<DxvkImageView> view = texture.getImageViewRc();
    s.seen.emplace(view->cookie(), Seen {});
    const auto& image = view->image()->info();
    const uint32_t type = typeOf(view->info().format);
    if (!type || (type == 1) != mask || image.type != VK_IMAGE_TYPE_2D || image.sampleCount != VK_SAMPLE_COUNT_1_BIT || !(image.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
      || image.extent.width < (mask ? 16u : 256u) || image.extent.width > 4096) return;
    s.waiting.push_back({ view->cookie(), view });
  }

  static Known& remember(State& s, int picture, bool dyed, uint32_t width, const TextureRef& colour, float gloss) {
    Known& k = s.known[keyOf(picture, dyed)];
    // The game can hold the same texture twice, or load it again.
    if (width > k.width) {
      const auto view = colour.getImageViewRc();
      const bool srgb = view->info().format == VK_FORMAT_BC3_SRGB_BLOCK || view->info().format == VK_FORMAT_BC2_SRGB_BLOCK;
      k.format = srgb ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK;
      k.hash = view->image()->getHash();
      k.width = width;
      k.gloss = gloss;
      k.done = false;
      k.serial = ++s.serial;
    }
    return k;
  }

  static void apply(const LegacyMaterialData& m, OpaqueMaterialData& out) {
    if (m.kenshiGlossMult <= 0.f || (!weaponsOn() && !armourOn())) return;
    State& s = state();
    look(s, m.getColorTexture(), false);
    if (m.kenshiColorMask && armourOn()) look(s, m.getColorTexture2(), true);
    bool dyed, asking; uint32_t width;
    const int picture = pictureOf(s, m, dyed, asking, width);
    if (!picture) return;
    const Known& k = remember(s, picture, dyed, width, m.getColorTexture(), isArmour(picture) ? m.kenshiGlossMult : 1.f);
    if (k.colour == nullptr) return;
    out.setAlbedoOpacityTexture(TextureRef(k.colour));
    if (!isArmour(picture)) out.setMetallicTexture(TextureRef(k.metal));
  }

  // The dye mask of a draw, with the metal in its blue channel where we have it.
  static TextureRef maskOf(const LegacyMaterialData& m) {
    const Known* k = m.kenshiColorMask && armourOn() ? armourOf(state(), m) : nullptr;
    return k && k->colour != nullptr ? TextureRef(k->metal) : m.getColorTexture2();
  }

  // A character: its body, its head and a shirt painted on the body come with one
  // draw. Returns which of them now have their metal in the blue of their mask, as
  // the shader wants to know it: 0 none, 1 the shirt, 2 the body, 3 body and head.
  static uint32_t dress(const LegacyMaterialData& m, MaterialData& out) {
    if (!m.kenshiCharacterHead || !armourOn() || KenshiOptions::kenshiCharacterGloss() <= 0.f) return 0;
    State& s = state();
    const auto find = [&](const TextureRef& colour, const TextureRef& mask, Part part) -> const Known* {
      look(s, colour, false);
      const int own = seenOf(s, colour).picture;
      if (!isArmour(own) || !isPart(own, part)) return nullptr;
      look(s, mask, true);
      bool dyed, asking; uint32_t width;
      const int picture = pictureOf(s, colour, mask, part, dyed, asking, width);
      const Known* k = picture ? &remember(s, picture, dyed, width, colour, 1.f) : nullptr;
      return k && k->colour != nullptr ? k : nullptr;
    };
    if (m.kenshiCharacterVest)
      if (const Known* shirt = find(m.kenshiVestDiffuseTexture, m.kenshiVestMaskTexture, Part::Shirt)) {
        out.setKenshiVestDiffuseTexture(TextureRef(shirt->colour));
        out.setKenshiVestMaskTexture(TextureRef(shirt->metal));
        return 1;
      }
    const Known* body = find(m.getColorTexture(), m.kenshiCharacterBodyMaskTexture, Part::Body);
    if (!body) return 0;
    out.getOpaqueMaterialData().setAlbedoOpacityTexture(TextureRef(body->colour));
    out.setKenshiCharacterBodyMaskTexture(TextureRef(body->metal));
    const Known* head = find(m.getColorTexture2(), m.kenshiCharacterHeadMaskTexture, Part::Head);
    if (!head) return 2;
    out.getOpaqueMaterialData().setSecondaryTexture(TextureRef(head->colour));
    out.setKenshiCharacterHeadMaskTexture(TextureRef(head->metal));
    return 3;
  }

  static Rc<DxvkImageView> upload(RtxContext& ctx, DxvkDevice& device, VkFormat format, uint32_t width, uint32_t height,
      const std::vector<std::vector<uint8_t>>& levels, uint32_t bytes, XXH64_hash_t hash) {
    DxvkImageCreateInfo info;
    info.type = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.flags = 0;
    info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
    info.extent = { width, height, 1 };
    info.numLayers = 1;
    info.mipLevels = uint32_t(levels.size());
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
    info.access = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const Rc<DxvkImage> image = device.createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXMaterialTexture, "kenshi metal");
    image->setHash(hash);
    for (uint32_t level = 0; level < info.mipLevels; ++level) {
      const VkDeviceSize row = VkDeviceSize((std::max(width >> level, 1u) + 3) / 4) * bytes;
      ctx.uploadImage(image, VkImageSubresourceLayers { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 }, levels[level].data(), row, levels[level].size());
    }
    DxvkImageViewCreateInfo view;
    view.type = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    view.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    view.minLevel = 0;
    view.numLevels = info.mipLevels;
    view.minLayer = 0;
    view.numLayers = 1;
    return device.createImageView(image, view);
  }

  static void receive(State& s, RtxContext& ctx, DxvkDevice& device) {
    if (s.half) { // both are swapped in together
      const Polished& made = s.half->made;
      Known& k = s.known[keyOf(s.half->job.picture, s.half->job.dyed)];
      k.metal = isArmour(s.half->job.picture) ? upload(ctx, device, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, made.metalWidth, made.metalHeight, made.metal, 8, 0)
        : upload(ctx, device, VK_FORMAT_BC4_UNORM_BLOCK, made.width, made.height, made.metal, 8, 0);
      k.colour = std::move(s.halfColour);
      k.serial = ++s.serial;
      k.busy = false;
      s.half = nullptr;
      return;
    }
    Reply r;
    while (s.worker && s.worker->take(r)) {
      if (r.job.cookie) {
        const auto strip = std::find_if(s.copying.begin(), s.copying.end(), [&](const Strip& c) { return c.cookie == r.job.cookie; });
        if (strip == s.copying.end()) continue;
        if (r.job.picture) s.seen[r.job.cookie] = { r.job.picture, strip->view->image()->info().extent.width };
        s.copying.erase(strip);
        continue;
      }
      Known& k = s.known[keyOf(r.job.picture, r.job.dyed)];
      k.done = r.job.width == k.width;
      k.settings = r.job.settings;
      if (r.made.width) {
        s.halfColour = upload(ctx, device, k.format, r.made.width, r.made.height, r.made.colour, 16, k.hash);
        s.half = std::make_unique<Reply>(std::move(r));
        return;
      }
      k.busy = false;
      if (k.colour != nullptr) k.serial = ++s.serial;
      k.colour = k.metal = nullptr;
    }
  }

  // Which level to copy. Returns its size in bytes.
  static size_t choose(Strip& t) {
    const auto& view = t.view->info();
    const auto extent = [&](uint32_t level) { return t.view->image()->mipLevelExtent(view.minLevel + level); };
    uint32_t level = 0;
    while (level + 1 < view.numLevels && extent(level + 1).width >= kSmallest) ++level;
    t.width = extent(level).width; t.height = extent(level).height;
    return levelBytes(typeOf(view.format), t.width, t.height);
  }

  static void copyBack(State& s, RtxContext& ctx, DxvkDevice& device, std::vector<Strip>&& strips) {
    VkDeviceSize size = 0;
    for (auto& t : strips) {
      t.offset = size;
      size += align(VkDeviceSize(choose(t)), 16);
    }
    DxvkBufferCreateInfo info;
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT;
    info.access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
    info.size = size;
    s.copy = device.createBuffer(info, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
      DxvkMemoryStats::Category::RTXBuffer, "Kenshi metal textures");
    if (s.copy == nullptr) return;
    for (const auto& t : strips) {
      const auto& view = t.view->info();
      uint32_t level = view.minLevel;
      while (t.view->image()->mipLevelExtent(level).width > t.width) ++level;
      ctx.copyImageToBuffer(s.copy, t.offset, 0, 0, t.view->image(), VkImageSubresourceLayers { VK_IMAGE_ASPECT_COLOR_BIT, level, view.minLayer, 1 },
        VkOffset3D {}, VkExtent3D { t.width, t.height, 1 });
    }
    ctx.emitMemoryBarrier(0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    s.copyFrame = device.getCurrentFrameId();
    s.copying = std::move(strips);
  }

  // Once per frame, before the textures of the frame are put together.
  static void frame(RtxContext& ctx, DxvkDevice& device) {
    State& s = state();
    const bool on = weaponsOn() || armourOn();
    if (!on && !s.worker) return;
    const Settings now { std::clamp(KenshiOptions::kenshiWeaponPolish(), 0.f, 2.f), std::max(KenshiOptions::kenshiObjectGlossMultiplier(), .05f) };
    const auto time = std::chrono::steady_clock::now();
    const float skinGain = std::max(KenshiOptions::kenshiCharacterGloss(), .05f);
    if (!(now == s.asked) || skinGain != s.askedSkinGain) { s.asked = now; s.askedSkinGain = skinGain; s.askedAt = time; }
    // Not while a slider is being moved.
    if (!s.worker || time - s.askedAt > std::chrono::milliseconds(400)) { s.settings = s.asked; s.skinGain = s.askedSkinGain; }

    receive(s, ctx, device);
    if (s.copy != nullptr) {
      if (s.copyFrame == device.getCurrentFrameId() || s.copy->isInUse()) return;
      if (const auto* data = static_cast<const uint8_t*>(s.copy->mapPtr(0)))
        for (const auto& t : s.copying) {
          Job job;
          job.cookie = t.cookie;
          job.data.assign(data + t.offset, data + t.offset + levelBytes(typeOf(t.view->info().format), t.width, t.height));
          s.worker->add(std::move(job));
        }
      else s.copying.clear();
      s.copy = nullptr;
      return;
    }
    if (!on) return;
    // One at a time, so that a change of the settings does not wait for all of them.
    if (s.worker && std::none_of(s.known.begin(), s.known.end(), [](const auto& k) { return k.second.busy; }))
      for (auto& [key, k] : s.known) {
        Job job;
        job.picture = key & 0xffff; job.dyed = key >> 16; job.width = k.width;
        job.settings = { s.settings.strength, isPart(job.picture, Part::Item) ? s.settings.gain * k.gloss : s.skinGain };
        if (!isOn(job.picture) || (k.done && k.settings == job.settings)) continue;
        k.busy = true;
        s.worker->add(std::move(job));
        break;
      }
    if (s.waiting.empty() || !s.copying.empty()) return;
    if (!s.worker) s.worker = std::make_unique<Worker>(std::filesystem::current_path());
    std::vector<Strip> some;
    for (size_t bytes = 0; !s.waiting.empty() && some.size() < 64 && bytes < (size_t(8) << 20); s.waiting.pop_front()) {
      const size_t own = choose(s.waiting.front());
      if (own > (size_t(4) << 20)) continue; // large and without mips
      bytes += own;
      some.push_back(std::move(s.waiting.front()));
    }
    if (!some.empty()) copyBack(s, ctx, device, std::move(some));
  }
}
