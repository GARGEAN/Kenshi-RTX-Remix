// Included in rtx_context.cpp, inside namespace dxvk.
// Measures the GPU time of every pass with the settings in use, then with some
// of them changed one at a time. The changes live in the session-only layer
// above the user's settings, so nothing of them is ever saved.
namespace kenshi_breakdown {
  using Clock = std::chrono::steady_clock;

  struct Test {
    std::string label;
    Config values;
    std::vector<std::pair<RtxOptionImpl*, std::string>> touched; // and what the layer held before

    void apply() {
      const auto* layer = RtxOptionLayer::getQualityLayer();
      touched.clear();
      for (const auto& entry : RtxOptionImpl::getGlobalOptionMap()) {
        RtxOptionImpl* option = entry.second;
        if (values.getOptions().count(option->getFullName()) == 0) continue;
        touched.push_back({ option, option->hasValueInLayer(layer) ? option->getResolvedValueAsString() : std::string() });
        set(*option, values);
      }
    }
    // The scene needs longer to follow a change of its ranges.
    bool ranges() const {
      for (const auto& v : values.getOptions()) if (v.first.find("Range") != std::string::npos) return true;
      return false;
    }
    void undo() {
      const auto* layer = RtxOptionLayer::getQualityLayer();
      for (auto& [option, before] : touched) {
        if (before.empty()) {
          std::lock_guard<std::mutex> lock(RtxOptionImpl::getUpdateMutex());
          option->disableLayerValue(layer);
        } else {
          Config old;
          old.setOption(option->getFullName(), before);
          set(*option, old);
        }
        layer->onLayerValueChanged();
      }
      touched.clear();
    }

  private:
    static void set(RtxOptionImpl& option, const Config& from) {
      const auto* layer = RtxOptionLayer::getQualityLayer();
      option.readOption(from, layer);
      option.markDirty();
      layer->onLayerValueChanged();
    }
  };

  // "label: option=value, option=value; label: ..."
  static std::vector<Test> makeTests(const std::string& text) {
    std::vector<Test> tests { { "Now" } };
    auto trim = [](std::string s) {
      const size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
      return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    };
    auto split = [&](const std::string& s, char at) {
      std::vector<std::string> out;
      std::stringstream stream(s);
      for (std::string part; std::getline(stream, part, at);) if (!trim(part).empty()) out.push_back(trim(part));
      return out;
    };
    for (const auto& part : split(text, ';')) {
      const size_t colon = part.find(':');
      if (colon == std::string::npos) continue;
      Test test { trim(part.substr(0, colon)) };
      for (const auto& pair : split(part.substr(colon + 1), ',')) {
        const size_t equals = pair.find('=');
        if (equals != std::string::npos) test.values.setOption(trim(pair.substr(0, equals)), trim(pair.substr(equals + 1)));
      }
      tests.push_back(std::move(test));
    }
    tests.push_back({ "Now again" });
    return tests;
  }

  static constexpr float settleTime = 2.f, measureTime = 1.75f, readyTime = 4.f;

  class Measurement {
  public:
    // Once per path traced frame, outside of any pass.
    void frame(RtxContext& ctx, DxvkDevice& device, const VkExtent3D& output, const VkExtent3D& render) {
      const auto now = Clock::now();
      if (m_step < 0) {
        const bool wanted = KenshiOptions::kenshiMeasureGpu();
        if (!wanted) m_done = false;
        if (!wanted || m_done) { gpu_breakdown::frame(ctx, false); return; }
        m_tests = makeTests(KenshiOptions::kenshiMeasureGpuTests());
        m_report = {};
        m_step = 0;
        const std::time_t t = std::time(nullptr);
        char name[64];
        std::strftime(name, sizeof(name), "kenshi-gpu-breakdown-%Y%m%d-%H%M%S.txt", std::localtime(&t));
        m_file = name;
        m_phase = Phase::Ready;
        m_since = now;
      }
      // Nothing is traced while shaders compile for a new setting, which shows as a gap much longer than
      // the frames before it.
      const float gap = std::chrono::duration<float>(now - std::exchange(m_last, now)).count();
      if (gap > std::max(.25f, 3.f * m_gap) && m_phase == Phase::Settle) m_since = now;
      m_gap = gap;
      const float passed = std::chrono::duration<float>(now - m_since).count();
      const auto idle = [&] { return device.getStatCounters().getCtr(DxvkStatCounter::GpuIdleTicks); };
      switch (m_phase) {
      case Phase::Ready: {
        // The direct scene has to be there first.
        const auto status = kenshi_scene::published.load().status;
        if (KenshiOptions::kenshiDirectScene() && status != kenshi_scene::Status::Ready && status != kenshi_scene::Status::Failed) m_since = now;
        else if (passed > readyTime) { m_objects.start(); next(Phase::Objects, now); }
        break; }
      case Phase::Objects:
        if (m_objects.frame(ctx, device)) {
          if (m_objects.found()) {
            Test test { "Without broken" };
            test.values.setOption("rtx.dx11.kenshiLeaveOutBroken", std::string("True"));
            m_tests.insert(m_tests.begin() + 1, std::move(test));
          }
          // What is known so far is written at once and after every step, in case the game does not live to the end.
          place(ctx, device);
          write(device);
          // Same time in the name, so that both files are found together.
          m_cpuFile = "kenshi-cpu" + m_file.substr(m_file.find("-breakdown") + 10);
          m_parts.clear();
          m_cpu.start(m_cpuFile, 3.5f);
          next(Phase::Cpu, now);
        }
        break;
      case Phase::Cpu:
        ++m_cpu.frames;
        if (m_cpu.done()) { startParts(kenshi_cpu::Parts::Compare); next(Phase::Compare, now); }
        break;
      case Phase::Compare:
        // Every character part is prepared both ways.
        ++m_frames;
        if ((passed > 3.f && m_frames >= 10) || (passed > 1.f && m_frames >= 5 && !partsPerFrame(kenshi_cpu::FullCount))) {
          const bool same = compareParts();
          startParts(same ? kenshi_cpu::Parts::Short : kenshi_cpu::Parts::Normal);
          next(Phase::Short, now);
        }
        break;
      case Phase::Short:
        // Then the short way alone, if both gave the same.
        ++m_frames;
        if (kenshi_cpu::parts == kenshi_cpu::Parts::Normal || (passed > 2.f && m_frames >= 10)) {
          timeParts();
          kenshi_cpu::parts = kenshi_cpu::Parts::Normal;
          m_tests[m_step].apply();
          next(Phase::Settle, now);
        }
        break;
      case Phase::Settle:
        // After a step with other ranges, the scene has to come back first.
        if (passed > (m_tests[m_step].ranges() ? 3.f * settleTime : settleTime) && (m_tests[m_step].ranges() || sceneSize() * 10 >= m_size * 9 || passed > 20.f)) { gpu_breakdown::take(); m_idle = idle(); m_meshes = meshes(); m_frames = 0; next(Phase::Measure, now); }
        break;
      case Phase::Measure:
        ++m_frames;
        if (passed > measureTime && m_frames >= (passed > 4.f ? 5u : 30u)) {
          m_idle = idle() - m_idle;
          for (size_t i = 0; i < m_meshes.size(); ++i) m_meshes[i] = meshes()[i] - m_meshes[i];
          m_cpuMs = passed * 1000.f / m_frames;
          m_extent = { render.width, render.height, output.width, output.height };
          next(Phase::Drain, now);
        }
        break;
      case Phase::Drain:
        // The last frames are still on their way.
        if (passed > .25f) {
          add(gpu_breakdown::take());
          write(device);
          m_tests[m_step].undo();
          if (++m_step < int(m_tests.size())) {
            m_tests[m_step].apply();
            next(Phase::Settle, now);
          } else {
            m_step = -1;
            m_done = true;
            KenshiOptions::kenshiMeasureGpuObject().setDeferred(false);
          }
        }
        break;
      }
      gpu_breakdown::frame(ctx, m_step >= 0 && m_phase == Phase::Measure);
      std::lock_guard<std::mutex> lock(kenshi_scene::gpuMutex);
      if (m_step >= 0) {
        const float all = m_tests.size() * (settleTime + measureTime + .25f);
        const float left = std::max(1.f, all - m_step * (settleTime + measureTime + .25f) - passed + (m_phase == Phase::Measure ? -settleTime : 0.f) + 1.f);
        kenshi_scene::gpuProgress = m_phase == Phase::Ready ? "Waiting for the scene."
          : m_phase == Phase::Objects ? "Checking the shapes of all objects. Keep the camera still."
          : m_phase == Phase::Cpu ? "Looking at what the CPU does. Keep the camera still."
          : m_phase == Phase::Compare || m_phase == Phase::Short ? "Checking the characters. Keep the camera still."
          : str::format("Measuring \"", m_tests[m_step].label, "\", ", m_step + 1, " of ", m_tests.size(),
              ". About ", int(left), " s left, more at low frame rates. Keep the camera still.");
      } else kenshi_scene::gpuProgress.clear();
    }

  private:
    enum class Phase { Ready, Objects, Cpu, Compare, Short, Settle, Measure, Drain };
    void next(Phase phase, Clock::time_point now) { m_phase = phase; m_since = now; }

    // Parts of characters: the short way against the full one.
    void startParts(kenshi_cpu::Parts mode) {
      m_frames = 0;
      for (auto& c : kenshi_cpu::partCount) c = 0;
      { std::lock_guard<std::mutex> lock(kenshi_cpu::drawMutex); kenshi_cpu::partChanges.clear(); }
      kenshi_cpu::parts = mode;
    }
    double partsPerFrame(kenshi_cpu::PartCount what) const { return double(kenshi_cpu::partCount[what].load()) / std::max(1u, m_frames); }
    static double microseconds(kenshi_cpu::PartCount time, kenshi_cpu::PartCount number) {
      return double(kenshi_cpu::partCount[time].load()) / 1000. / double(std::max<uint64_t>(1, kenshi_cpu::partCount[number].load()));
    }
    template <typename... Values>
    void tell(const char* format, Values... values) {
      char line[512];
      std::snprintf(line, sizeof(line), format, values...);
      m_parts.push_back(line);
      std::ofstream(m_cpuFile, std::ios::app) << "P " << line << "\n";
    }

    // True if there were parts that could take the short way and all of them came out the same.
    bool compareParts() {
      using namespace kenshi_cpu;
      const auto all = [](PartCount c) { return (unsigned long long)partCount[c].load(); };
      if (!all(Drawn)) { tell("Character parts: none in view"); return false; }
      m_fullPart = microseconds(FullTime, FullCount);
      tell("Character parts: %.1f per frame, %.1f of them known by the game's reference", partsPerFrame(Drawn), partsPerFrame(Named));
      tell("Matched with the frame before: %.1f without movement, %.1f by the reference (%.2f where the search would have chosen otherwise), %.2f searched or new",
        partsPerFrame(Still), partsPerFrame(Followed), partsPerFrame(Otherwise), partsPerFrame(Fresh));
      tell("Prepared both ways: %.1f per frame, %llu in all, %llu differ (pose %llu, camera %llu, shape %llu, material %llu, other %llu, not sent in full %llu)", partsPerFrame(Ready),
        all(Ready), all(Differed), all(Pose), all(Camera), all(Geometry), all(Material), all(Other), all(Dropped));
      std::vector<std::pair<uint64_t, std::string>> reasons;
      { std::lock_guard<std::mutex> lock(drawMutex); for (const auto& c : partChanges) reasons.push_back({ c.second, c.first }); }
      std::sort(reasons.rbegin(), reasons.rend());
      std::string list;
      for (const auto& r : reasons) {
        char one[128];
        std::snprintf(one, sizeof(one), "%s%s %.2f", list.empty() ? "" : ", ", r.second.c_str(), double(r.first) / std::max(1u, m_frames));
        if (list.size() + std::strlen(one) < 380) list += one;
      }
      if (!list.empty()) tell("Not the short way, per frame: %s", list.c_str());
      list.clear();
      { std::lock_guard<std::mutex> lock(drawMutex); for (const auto& c : partAlarms) list += (list.empty() ? "" : ", ") + c.first + " " + std::to_string(c.second); }
      if (!list.empty()) tell("Found different by the checks during play: %s", list.substr(0, 380).c_str());
      return all(Ready) != 0 && all(Differed) == 0;
    }

    void timeParts() {
      using namespace kenshi_cpu;
      if (!partCount[ShortCount]) return;
      const double brief = microseconds(ShortTime, ShortCount), number = partsPerFrame(ShortCount);
      tell("Time of the game's thread per part: %.2f us in full, %.2f us the short way, %.2f ms per frame less for %.1f parts%s", m_fullPart, brief,
        (m_fullPart - brief) * number / 1000., number, shortPathWrong ? ". It had switched itself off during play" : "");
    }

    // One more column. Rows are matched by the path of pass names.
    void add(const gpu_breakdown::Result& r) {
      using kenshi_scene::GpuReport;
      const size_t column = m_report.columns.size();
      m_report.columns.push_back(m_tests[m_step].label);
      auto row = [&](const std::string& path, const std::string& name, int depth, size_t after) -> size_t {
        for (size_t i = 0; i < m_report.rows.size(); ++i) if (m_report.rows[i].path == path) return i;
        // Behind everything within the row it belongs to.
        size_t at = after;
        while (at < m_report.rows.size() && m_report.rows[at].depth >= depth) ++at;
        m_report.rows.insert(m_report.rows.begin() + at, GpuReport::Row { path, name, depth, {} });
        return at;
      };
      auto put = [&](size_t i, double ms) { auto& v = m_report.rows[i].ms; v.resize(column + 1, 0.f); v[column] = float(ms); };
      const double idle = m_frames ? double(m_idle) / 1000. / m_frames : 0.;
      put(row("frame", "Whole frame", 0, m_report.rows.size()), r.frames ? r.frameMs : m_cpuMs);
      put(row("idle", "GPU waiting for the CPU", 1, m_report.rows.size()), idle);
      std::vector<std::string> paths(r.passes.size());
      std::vector<double> rest(r.passes.size());
      double named = 0.;
      for (size_t p = 0; p < r.passes.size(); ++p) {
        const auto& pass = r.passes[p];
        rest[p] = pass.ms;
        if (pass.parent < 0) named += pass.ms; else rest[pass.parent] -= pass.ms;
      }
      std::vector<bool> parent(r.passes.size());
      for (const auto& pass : r.passes) if (pass.parent >= 0) parent[pass.parent] = true;
      for (size_t p = 0; p < r.passes.size(); ++p) {
        const auto& pass = r.passes[p];
        int depth = 1;
        for (int q = pass.parent; q >= 0; q = r.passes[q].parent) ++depth;
        paths[p] = (pass.parent < 0 ? std::string("frame") : paths[pass.parent]) + "/" + pass.name;
        size_t above = 0;
        if (pass.parent >= 0) while (m_report.rows[above].path != paths[pass.parent]) ++above;
        put(row(paths[p], !std::strcmp(pass.name, "InjectRTX") ? "Path tracing frame" : pass.name, depth, above + 1), pass.ms);
      }
      for (size_t p = 0; p < r.passes.size(); ++p) if (parent[p]) {
        int depth = 2;
        for (int q = r.passes[p].parent; q >= 0; q = r.passes[q].parent) ++depth;
        size_t above = 0;
        while (m_report.rows[above].path != paths[p]) ++above;
        put(row(paths[p] + "/*", "(rest)", depth, above + 1), std::max(0., rest[p]));
      }
      put(row("other", "The game's own drawing and the rest", 1, m_report.rows.size()), std::max(0., (r.frames ? r.frameMs : m_cpuMs) - named - idle));
      m_report.notes.push_back(str::format(m_extent[0], "x", m_extent[1], ", ", r.frames, " of ", m_frames, " frames, ", int(1000. / std::max(.1f, m_cpuMs) + .5), " fps, per frame ",
        m_meshes[0] / std::max(1u, m_frames), " moving and ", m_meshes[1] / std::max(1u, m_frames), " new meshes with ", m_meshes[2] / std::max(1u, m_frames), " triangles"));
      m_report.output = str::format(m_extent[2], "x", m_extent[3]);
    }

    static std::array<uint64_t, 3> meshes() {
      const auto& work = kenshi_scene::meshWork;
      return { work.refits.load(), work.builds.load(), work.triangles.load() };
    }
    static uint64_t sceneSize() {
      const auto c = kenshi_scene::published.load();
      return uint64_t(c.vegetation) + c.rocks + c.features;
    }

    // Where this is, to look at the same place again, and how full the video memory is.
    void place(RtxContext& ctx, DxvkDevice& device) {
      const auto& camera = ctx.getSceneManager().getCamera();
      const Vector3 at = camera.getPosition(), to = camera.getDirection();
      const auto& origin = kenshi_origin::state.snapshot.origin;
      char line[256];
      std::snprintf(line, sizeof(line), "Camera at %.0f, %.0f, %.0f looking along %.2f, %.2f, %.2f", at.x + origin[0], at.y + origin[1], at.z + origin[2], to.x, to.y, to.z);
      const auto counts = kenshi_scene::published.load();
      m_size = sceneSize();
      m_place = { str::format("Direct scene ", KenshiOptions::kenshiDirectScene() ? "on" : "off", ": plants ", counts.vegetation, ", rocks ", counts.rocks,
        ", features ", counts.features, ", grass ", counts.grass, ", buildings ", counts.buildings, ", batches ", counts.batches), line };
      const auto ranges = kenshi_ranges::inEffect();
      const auto range = [&](kenshi_world::Family family) { return ranges.range[family]; };
      std::snprintf(line, sizeof(line), "Ranges (%s): plants %.0f, rocks %.0f, features %.0f, grass %.0f, buildings %.0f, ground %.0f, smallest %.1f pixels, ground shape %.1f",
        kenshi_ranges::name(), range(kenshi_world::Vegetation), range(kenshi_world::Rocks), range(kenshi_world::Features), range(kenshi_world::Grass),
        range(kenshi_world::Buildings), range(kenshi_world::Ground), ranges.pixels, ranges.shape);
      m_place.push_back(line);
      const auto memory = device.adapter()->memoryProperties();
      const auto heaps = device.adapter()->getMemoryHeapInfo();
      for (uint32_t i = 0; i < memory.memoryHeapCount; ++i) if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT && memory.memoryHeaps[i].size >> 30 > 1)
        m_place.push_back(str::format("Video memory: ", heaps.heaps[i].memoryAllocated >> 20, " MiB used by the game, ", heaps.heaps[i].memoryBudget >> 20, " MiB available to it"));
    }

    void write(DxvkDevice& device) {
      auto m_report = this->m_report; // rows left out below may matter in a later column
      for (auto& row : m_report.rows) row.ms.resize(m_report.columns.size(), 0.f);
      // Too little to matter.
      auto& rows = m_report.rows;
      rows.erase(std::remove_if(rows.begin(), rows.end(), [](const auto& r) {
        return r.depth > 1 && *std::max_element(r.ms.begin(), r.ms.end()) < (r.name == "(rest)" ? .1f : .03f); }), rows.end());
      std::ofstream file("kenshi-gpu-breakdown.txt", std::ios::trunc);
      char line[256];
      file << "GPU time per frame in milliseconds, " << device.adapter()->deviceProperties().deviceName << ", output " << m_report.output << "\n";
      for (const auto& l : m_place) file << l << "\n";
      m_report.objects = m_objects.lines();
      m_report.objects.insert(m_report.objects.begin(), m_parts.begin(), m_parts.end());
      for (const auto& l : m_report.objects) file << l << "\n";
      file << "\n";
      std::snprintf(line, sizeof(line), "%-52s", "");
      file << line;
      for (const auto& c : m_report.columns) { std::snprintf(line, sizeof(line), " %13s", c.c_str()); file << line; }
      file << "\n";
      for (const auto& row : rows) {
        std::snprintf(line, sizeof(line), "%-52s", (std::string(row.depth * 2, ' ') + row.name).c_str());
        file << line;
        for (float ms : row.ms) { std::snprintf(line, sizeof(line), " %13.2f", ms); file << line; }
        file << "\n";
      }
      file << "\n";
      for (size_t c = 0; c < m_report.notes.size(); ++c) file << m_report.columns[c] << ": " << m_report.notes[c] << "\n";
      // The next measurement replaces that file; this one stays.
      file.close();
      std::error_code ec;
      std::filesystem::copy_file("kenshi-gpu-breakdown.txt", m_file, std::filesystem::copy_options::overwrite_existing, ec);
      std::lock_guard<std::mutex> lock(kenshi_scene::gpuMutex);
      kenshi_scene::gpuReport = m_report;
    }

    std::vector<Test> m_tests;
    kenshi_scene::GpuReport m_report;
    kenshi_objects::Scan m_objects;
    kenshi_cpu::Sampler m_cpu;
    int m_step = -1;
    bool m_done = false; // until the switch has been off
    Phase m_phase = Phase::Ready;
    Clock::time_point m_since, m_last;
    float m_gap = 0.f;
    std::vector<std::string> m_place;
    std::string m_file, m_cpuFile;        // of this measurement alone
    std::vector<std::string> m_parts;     // what was found out about the characters
    double m_fullPart = 0.;
    std::array<uint64_t, 3> m_meshes {}; // refitted, built, triangles of both
    uint64_t m_size = 0; // objects in the scene before the first step
    uint64_t m_idle = 0;
    uint32_t m_frames = 0;
    float m_cpuMs = 0.f;
    std::array<uint32_t, 4> m_extent {};
  };
  static Measurement measurement; // belongs to the thread that records the frame
}
