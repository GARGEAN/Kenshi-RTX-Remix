#pragma once

#include "../util/util_kenshi_diagnostic_output.h"
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <mutex>
#include <windows.h>

namespace dxvk::memory_trace {
  // V855: fixed 128-byte records, no resource references, launch telemetry only.
  // Words: event, timeUs, allocator, type, heap, memory, offset, requestedSize,
  // alignment, flags, hints, category, configuredChunkSize, dedicated, length, local.
  // T: size=heap size, length=policy budget, configuredChunkSize=Vulkan allocation limit.
  // B/D: size=physical allocation bytes.
  // H: type=version, heap=record bytes, size=Unix microseconds. X: size=stop reason.
  using Record = std::array<uint64_t, 16>;
  class Writer {
    std::mutex m_mutex;
    FILE* m_file = nullptr;
    std::array<char, 1024 * 1024> m_buffer;
    uint64_t m_bytes = 0, m_flushUs = 0;
    bool m_stopped = false;
    const std::chrono::steady_clock::time_point m_start = std::chrono::steady_clock::now();
  public:
    Writer() {
      char name[160];
      // Each renderer DLL has its own statics; never let them truncate one another.
      std::snprintf(name, sizeof(name), "allocator-v855.%lu.%llx.bin",
        static_cast<unsigned long>(GetCurrentProcessId()),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(this)));
      m_file = std::fopen(name, "wb");
      if (!m_file) { m_stopped = true; return; }
      std::setvbuf(m_file, m_buffer.data(), _IOFBF, m_buffer.size());
      Record header {};
      header[0] = 'H'; header[3] = 855; header[4] = sizeof(Record);
      header[7] = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
      write(header);
    }
    void write(Record record) {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (m_stopped) return;
      record[1] = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - m_start).count();
      // Bound diagnostic disk use. X makes a capped trace explicitly incomplete.
      if (m_bytes >= (uint64_t(2) << 30)) {
        record = {}; record[0] = 'X'; record[7] = 1;
        m_stopped = true;
      }
      if (std::fwrite(record.data(), sizeof(Record), 1, m_file) != 1)
        m_stopped = true;
      m_bytes += sizeof(Record);
      if (m_stopped || record[1] - m_flushUs >= 1000000 || record[0] == 'Z') {
        if (std::fflush(m_file)) m_stopped = true;
        m_flushUs = record[1];
      }
    }
  };
  inline void record(Record event) {
    if (!kenshi_telemetry::fileOutputEnabled()) return;
    // Process lifetime: teardown may release memory after other static destructors.
    static Writer* writer = new Writer();
    writer->write(event);
  }
}
