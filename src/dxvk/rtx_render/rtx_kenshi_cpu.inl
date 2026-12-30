// Included in rtx_context.cpp, inside namespace dxvk. Samples about a thousand
// times a second what the busiest threads of the game are doing, for some
// seconds, and writes the call stacks as module and offset. A thread is stopped
// only while its registers and stack are copied; the copy is followed up after
// it runs again, so no lock it holds can block this.
namespace kenshi_cpu {
  struct Stack { uint32_t thread; std::vector<uint64_t> at; };

  static constexpr size_t mostStack = 256u << 10;
  static constexpr uint32_t mostDepth = 48;

  static uint32_t follow(CONTEXT& x, uint64_t low, uint64_t high, uint8_t* copy, uint64_t* at) {
    // What points into the stack has to point into its copy.
    const uint64_t move = uint64_t(copy) - low, size = high - low;
    auto fix = [&](uint64_t& v) { if (v >= low && v < high) v += move; };
    for (uint64_t i = 0; i < size / 8; ++i) fix(reinterpret_cast<uint64_t*>(copy)[i]);
    DWORD64* const registers[] = { &x.Rsp, &x.Rbp, &x.Rbx, &x.Rsi, &x.Rdi, &x.R12, &x.R13, &x.R14, &x.R15 };
    for (DWORD64* r : registers) fix(*reinterpret_cast<uint64_t*>(r));
    const uint64_t end = uint64_t(copy) + size;
    uint32_t n = 0;
    __try {
      while (n < mostDepth && x.Rip && x.Rsp >= uint64_t(copy) && x.Rsp + 8 <= end) {
        at[n++] = x.Rip;
        DWORD64 base = 0;
        if (auto* function = RtlLookupFunctionEntry(x.Rip, &base, nullptr)) {
          void* handler = nullptr;
          DWORD64 frame = 0;
          RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, x.Rip, function, &x, &handler, &frame, nullptr);
        } else {
          x.Rip = *reinterpret_cast<uint64_t*>(x.Rsp);
          x.Rsp += 8;
        }
      }
    } __except (EXCEPTION_EXECUTE_HANDLER) { }
    return n;
  }

  // Copies the stack of a thread. Nothing here may take a lock or allocate.
  static bool stop(HANDLE thread, uint64_t top, uint8_t* copy, CONTEXT& x, uint64_t& low, uint64_t& high) {
    if (SuspendThread(thread) == DWORD(-1)) return false;
    bool good = false;
    x.ContextFlags = CONTEXT_FULL;
    if (GetThreadContext(thread, &x) && x.Rsp < top && (x.Rsp & 7) == 0) {
      low = x.Rsp;
      high = std::min<uint64_t>(top, low + mostStack);
      std::memcpy(copy, reinterpret_cast<const void*>(low), size_t(high - low));
      good = true;
    }
    ResumeThread(thread);
    return good;
  }

  class Sampler {
  public:
    std::atomic<uint32_t> frames { 0 };
    void start(const std::string& file, float seconds) {
      m_done = false;
      frames = 0;
      std::thread([this, file, seconds] { try { run(file, seconds); } catch (...) { } timing = false; m_done = true; }).detach();
    }
    bool done() const { return m_done; }

  private:
    struct Thread { DWORD id; HANDLE handle; uint64_t top = 0, first = 0, before = 0, cycles = 0; std::string name; };
    std::atomic<bool> m_done { true };

    static uint64_t cycles(HANDLE h) { ULONG64 c = 0; QueryThreadCycleTime(h, &c); return c; }

    static uint64_t stackTop(HANDLE h) {
      struct Basic { LONG status; void* teb; void* process; void* thread; ULONG_PTR affinity; LONG priority, base; } basic {};
      using Query = LONG(WINAPI*)(HANDLE, int, void*, ULONG, ULONG*);
      static const auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
      if (!query || query(h, 0, &basic, sizeof(basic), nullptr) != 0 || !basic.teb) return 0;
      return uint64_t(static_cast<const NT_TIB*>(basic.teb)->StackBase);
    }

    void run(const std::string& file, float seconds) {
      using Clock = std::chrono::steady_clock;
      std::vector<Thread> threads;
      const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
      THREADENTRY32 entry { sizeof(entry) };
      for (BOOL more = Thread32First(list, &entry); more; more = Thread32Next(list, &entry)) {
        if (entry.th32OwnerProcessID != GetCurrentProcessId() || entry.th32ThreadID == GetCurrentThreadId()) continue;
        if (HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID))
          threads.push_back({ entry.th32ThreadID, h });
      }
      CloseHandle(list);
      // The busiest ones.
      for (auto& t : threads) t.first = cycles(t.handle);
      std::this_thread::sleep_for(std::chrono::milliseconds(300));
      for (auto& t : threads) t.first = cycles(t.handle) - t.first;
      std::sort(threads.begin(), threads.end(), [](const Thread& a, const Thread& b) { return a.first > b.first; });
      while (threads.size() > 6) { CloseHandle(threads.back().handle); threads.pop_back(); }
      for (auto& t : threads) {
        t.top = stackTop(t.handle);
        PWSTR name = nullptr;
        using Describe = HRESULT(WINAPI*)(HANDLE, PWSTR*);
        static const auto describe = reinterpret_cast<Describe>(GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "GetThreadDescription"));
        if (describe && SUCCEEDED(describe(t.handle, &name)) && name) { t.name = str::fromws(name); LocalFree(name); }
        t.before = cycles(t.handle);
      }

      std::unique_ptr<uint8_t[]> memory(new uint8_t[mostStack + 64]);
      uint8_t* copy = reinterpret_cast<uint8_t*>(align(uint64_t(memory.get()), 64));
      std::map<std::pair<uint32_t, std::vector<uint64_t>>, uint32_t> stacks;
      const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* high resolution */, TIMER_ALL_ACCESS);
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
      { std::lock_guard<std::mutex> lock(drawMutex); draws.clear(); }
      frames = 0;
      const struct { uint64_t hidden, read, replaced; double shift; } before { hiddenByHills, camerasRead, camerasReplaced, cameraShift };
      timing = true;
      uint32_t rounds = 0;
      const auto start = Clock::now();
      const uint64_t clock = __rdtsc();
      while (std::chrono::duration<float>(Clock::now() - start).count() < seconds) {
        for (uint32_t i = 0; i < threads.size(); ++i) {
          alignas(16) CONTEXT x;
          uint64_t low = 0, high = 0, at[mostDepth];
          if (!threads[i].top || !stop(threads[i].handle, threads[i].top, copy, x, low, high)) continue;
          const uint32_t n = follow(x, low, high, copy, at);
          if (n) ++stacks[{ i, std::vector<uint64_t>(at, at + n) }];
        }
        ++rounds;
        LARGE_INTEGER wait;
        wait.QuadPart = -8000; // 0.8 ms
        if (timer && SetWaitableTimer(timer, &wait, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 5); else Sleep(1);
      }
      timing = false;
      const float passed = std::chrono::duration<float>(Clock::now() - start).count();
      const double all = double(__rdtsc() - clock);
      const uint32_t shown = std::max(1u, frames.load());
      for (auto& t : threads) { t.cycles = cycles(t.handle) - t.before; CloseHandle(t.handle); }
      if (timer) CloseHandle(timer);

      std::ofstream out(file, std::ios::trunc);
      char line[512];
      std::snprintf(line, sizeof(line), "CPU of %u frames in %.2f s, %.2f ms per frame, %u samples of each thread\n", shown, passed, passed * 1000.f / shown, rounds);
      out << line << "Threads, share of one core:\n";
      for (uint32_t i = 0; i < threads.size(); ++i) {
        std::snprintf(line, sizeof(line), "T %u id %lu %.0f%% %s\n", i, threads[i].id, 100. * double(threads[i].cycles) / all, threads[i].name.c_str());
        out << line;
      }
      const uint64_t replaced = camerasReplaced - before.replaced;
      std::snprintf(line, sizeof(line), "Hidden by hills: %.1f character parts per frame, all passes; bodies listed for their first pose since the start: %llu\nCamera: worked out %.2f times per frame, replaced by the game's own %.2f times, %.5f units away on average\n",
        double(hiddenByHills - before.hidden) / shown, (unsigned long long)firstPoses.load(), double(camerasRead - before.read) / shown, double(replaced) / shown,
        (cameraShift - before.shift) / double(std::max<uint64_t>(replaced, 1)));
      out << line;
      out << "Draws of the game by vertex shader: per frame, microseconds per frame, microseconds each\n";
      std::vector<DrawCost> costs;
      { std::lock_guard<std::mutex> lock(drawMutex); for (const auto& d : draws) costs.push_back(d.second); draws.clear(); }
      std::sort(costs.begin(), costs.end(), [](const DrawCost& a, const DrawCost& b) { return a.nanoseconds > b.nanoseconds; });
      double total = 0., number = 0.;
      for (const auto& c : costs) { total += double(c.nanoseconds); number += double(c.count); }
      std::snprintf(line, sizeof(line), "D all %.1f %.0f\n", number / shown, total / 1000. / shown);
      out << line;
      for (const auto& c : costs) {
        std::snprintf(line, sizeof(line), "D %s %.1f %.1f %.2f\n", c.shader.c_str(), double(c.count) / shown, double(c.nanoseconds) / 1000. / shown, double(c.nanoseconds) / 1000. / double(c.count));
        out << line;
      }
      // Modules by number, addresses as number:offset.
      std::vector<std::pair<uint64_t, uint64_t>> modules;
      std::vector<std::string> names;
      const HANDLE loaded = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
      MODULEENTRY32W module { sizeof(module) };
      for (BOOL more = Module32FirstW(loaded, &module); more; more = Module32NextW(loaded, &module)) {
        modules.push_back({ uint64_t(module.modBaseAddr), uint64_t(module.modBaseAddr) + module.modBaseSize });
        names.push_back(str::fromws(module.szExePath));
      }
      CloseHandle(loaded);
      for (size_t i = 0; i < names.size(); ++i) out << "M " << i << " " << names[i] << "\n";
      for (const auto& s : stacks) {
        out << "S " << s.first.first << " " << s.second;
        for (uint64_t a : s.first.second) {
          size_t m = 0;
          while (m < modules.size() && !(a >= modules[m].first && a < modules[m].second)) ++m;
          if (m < modules.size()) std::snprintf(line, sizeof(line), " %zu:%llx", m, (unsigned long long)(a - modules[m].first));
          else std::snprintf(line, sizeof(line), " ?");
          out << line;
        }
        out << "\n";
      }
    }
  };
}
