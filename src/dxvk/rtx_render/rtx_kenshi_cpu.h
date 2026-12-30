#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>

// What the game's draws cost the thread that sends them, by vertex shader, while
// the measurement in the menu looks at the CPU. Off otherwise.
// rtx_kenshi_cpu.inl samples what all threads are busy with at the same time.
namespace dxvk::kenshi_cpu {
  struct DrawCost { std::string shader; uint64_t count = 0, nanoseconds = 0; };
  inline std::atomic<bool> timing { false };
  inline std::mutex drawMutex;
  inline std::unordered_map<const void*, DrawCost> draws;

  // Character parts the game left out because hills hide them, in all its passes, and how often the
  // camera worked out from a draw was replaced by the game's own, with the sum of the distances in units.
  inline std::atomic<uint64_t> hiddenByHills { 0 }, firstPoses { 0 }, camerasRead { 0 }, camerasReplaced { 0 };
  inline std::atomic<double> cameraShift { 0. };

  // Character parts. The measurement in the menu prepares each of them the short way and in full and
  // compares the two, then times the short way alone.
  enum class Parts : uint32_t { Normal, Compare, Short };
  inline std::atomic<Parts> parts { Parts::Normal };
  enum PartCount : uint32_t {
    Drawn, Named, Ready,                          // sent to the scene, known by the game's reference, prepared the short way
    Differed, Pose, Camera, Geometry, Material, Other, // ready ones with any difference, and with one of these
    Dropped,                                      // or that the full way does not send at all
    FullCount, FullTime, ShortCount, ShortTime,   // nanoseconds
    Still, Followed, Otherwise, Fresh,            // matched by an unchanged pose, by the reference, of these another
                                                  // choice by the search, and matched by the search or new
    PartCounts
  };
  inline std::atomic<uint64_t> partCount[PartCounts];
  inline void count(PartCount what, uint64_t n = 1) { partCount[what].fetch_add(n, std::memory_order_relaxed); }
  inline std::map<std::string, uint64_t> partChanges; // what kept known parts from the short way, with drawMutex
  inline std::map<std::string, uint64_t> partAlarms;  // what the checks during play found different, with drawMutex
  inline std::atomic<bool> shortPathWrong { false };  // a check found a difference, so it stays off until the next start

  // For the length of one draw.
  template <typename Name>
  class DrawTimer {
  public:
    DrawTimer(const void* shader, Name name) : m_shader(shader), m_name(name), m_on(timing.load(std::memory_order_relaxed)) {
      if (m_on) m_since = std::chrono::steady_clock::now();
    }
    ~DrawTimer() {
      if (!m_on) return;
      const auto spent = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - m_since).count();
      std::lock_guard<std::mutex> lock(drawMutex);
      auto& cost = draws[m_shader];
      if (!cost.count++) cost.shader = m_name();
      cost.nanoseconds += uint64_t(spent);
    }
  private:
    const void* m_shader;
    Name m_name;
    bool m_on;
    std::chrono::steady_clock::time_point m_since;
  };
}
