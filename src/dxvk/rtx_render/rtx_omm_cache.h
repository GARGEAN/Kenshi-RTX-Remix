#pragma once

// Portable opacity states only. Vulkan objects and geometry placement never
// enter these files. Keep this header independent of the renderer for tests.
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <vector>

namespace dxvk::ommcache {
  using Triangle = std::array<uint32_t, 6>;
  using Key = std::array<uint64_t, 2>;
  constexpr uint64_t kVersion = 2; // of the baking. 2: undecided pieces say what they mostly are
  constexpr uint64_t kFileVersion = 3; // of the files. 3: only what is not uniform, packed
  constexpr uint64_t kMaxBytes = 64ull * 1024 * 1024;
  constexpr uint64_t kMaxBakedBytes = 256ull * 1024 * 1024; // of one map before it is packed
  constexpr uint64_t kMaxDiskBytes = 512ull * 1024 * 1024;

  struct Layout {
    std::vector<Triangle> triangles;
    std::vector<uint32_t> indices;
  };

  inline Layout deduplicate(const std::vector<Triangle>& source) {
    Layout result;
    result.triangles = source;
    std::sort(result.triangles.begin(), result.triangles.end());
    result.triangles.erase(std::unique(result.triangles.begin(), result.triangles.end()), result.triangles.end());
    result.indices.reserve(source.size());
    for (const auto& triangle : source)
      result.indices.push_back(uint32_t(std::lower_bound(result.triangles.begin(), result.triangles.end(), triangle) - result.triangles.begin()));
    return result;
  }

  inline bool readLayout(const void* uvData, uint64_t uvLength, uint64_t uvStride,
      const void* indexData, uint64_t indexLength, uint64_t indexStride, uint32_t indexWidth,
      uint32_t vertices, uint32_t count, Layout& result) {
    if (!uvData || uvStride < 8 || !count || count > (1u << 20)) return false;
    if (indexWidth && (!indexData || (indexWidth != 2 && indexWidth != 4) || indexStride < indexWidth ||
        (uint64_t(count) * 3 - 1) * indexStride + indexWidth > indexLength)) return false;
    std::vector<Triangle> triangles(count);
    for (uint32_t triangle = 0; triangle < count; ++triangle) {
      for (uint32_t corner = 0; corner < 3; ++corner) {
        uint32_t vertex = triangle * 3 + corner;
        if (indexWidth) {
          const uint64_t offset = uint64_t(vertex) * indexStride;
          vertex = 0;
          std::memcpy(&vertex, static_cast<const uint8_t*>(indexData) + offset, indexWidth);
        }
        if (vertex >= vertices || uint64_t(vertex) * uvStride + 8 > uvLength) return false;
        std::memcpy(&triangles[triangle][corner * 2], static_cast<const uint8_t*>(uvData) + uint64_t(vertex) * uvStride, 8);
        for (uint32_t component = 0; component < 2; ++component)
          if ((triangles[triangle][corner * 2 + component] & 0x7f800000u) == 0x7f800000u) return false;
      }
    }
    result = deduplicate(triangles);
    return true;
  }

  inline uint64_t checksum(const std::vector<uint8_t>& data) {
    uint64_t hash = 14695981039346656037ull;
    for (uint8_t byte : data) { hash ^= byte; hash *= 1099511628211ull; }
    return hash;
  }

  constexpr uint64_t kMagic = 0x3145484341434d4full;
  inline std::string filename(const Key& key) {
    std::ostringstream s;
    s << std::hex << std::setfill('0') << std::setw(16) << key[0] << std::setw(16) << key[1] << ".ommbin";
    return s.str();
  }

  uint32_t levels(uint32_t stride, uint32_t bits);
  // Opacity of a set of triangles. Most are opaque or clear all over and need
  // no states of their own, as the API has an index for each of those cases.
  struct Compact {
    uint32_t stride = 0; // bytes of states per triangle
    uint32_t bits = 0;   // per state, 1 or 2
    std::vector<int32_t> slots; // per triangle: its block, or -1 - state if uniform
    std::vector<uint8_t> blocks;
    uint32_t count() const { return stride ? uint32_t(blocks.size() / stride) : 0u; }
    uint64_t size() const { return blocks.size() + slots.size() * sizeof(int32_t); }
  };

  // -1 if the states differ.
  inline int uniform(const uint8_t* data, uint32_t bytes, uint32_t bits) {
    const uint8_t first = data[0];
    if (std::memcmp(data, data + 1, bytes - 1) != 0) return -1;
    const uint8_t mask = uint8_t((1u << bits) - 1u);
    for (uint32_t i = bits; i < 8; i += bits) if (((first >> i) & mask) != (first & mask)) return -1;
    return first & mask;
  }

  inline bool compact(const uint8_t* data, uint64_t size, uint32_t stride, uint32_t bits, Compact& out) {
    if (!data || !size || !stride || size % stride || size > kMaxBakedBytes || (bits != 1 && bits != 2) || !levels(stride, bits)) return false;
    out = {};
    out.stride = stride;
    out.bits = bits;
    const uint32_t triangles = uint32_t(size / stride);
    out.slots.reserve(triangles);
    std::unordered_multimap<uint64_t, uint32_t> known;
    auto append = [&](const uint8_t* block) {
      out.blocks.insert(out.blocks.end(), block, block + stride);
      return int32_t(out.count() - 1);
    };
    for (uint32_t i = 0; i < triangles; ++i) {
      const uint8_t* block = data + uint64_t(i) * stride;
      const int state = uniform(block, stride, bits);
      if (state >= 0) { out.slots.push_back(-1 - state); continue; }
      uint64_t hash = 14695981039346656037ull;
      for (uint32_t k = 0; k < stride; k += 8) {
        uint64_t word = 0;
        std::memcpy(&word, block + k, std::min(8u, stride - k));
        hash = (hash ^ word) * 1099511628211ull;
        hash ^= hash >> 29;
      }
      int32_t slot = -1;
      const auto same = known.equal_range(hash);
      for (auto it = same.first; it != same.second && slot < 0; ++it)
        if (!std::memcmp(out.blocks.data() + uint64_t(it->second) * stride, block, stride)) slot = int32_t(it->second);
      if (slot < 0) known.emplace(hash, uint32_t(slot = append(block)));
      out.slots.push_back(slot);
    }
    // A micromap cannot be empty.
    if (out.blocks.empty()) out.slots[0] = append(data);
    return true;
  }

  // Four neighbours in the order of the states form the next larger triangle,
  // so a uniform one is written once for as large a triangle as it fills.
  struct Packer {
    std::vector<uint8_t> bytes;
    uint32_t used = 8;
    void put(uint32_t value, uint32_t count) {
      for (uint32_t i = 0; i < count; ++i) {
        if (used == 8) { bytes.push_back(0); used = 0; }
        bytes.back() |= uint8_t(((value >> i) & 1u) << used++);
      }
    }
  };
  struct Unpacker {
    const uint8_t* data;
    uint64_t bits, at = 0;
    bool failed = false;
    uint32_t get(uint32_t count) {
      if (at + count > bits) { failed = true; return 0; }
      uint32_t value = 0;
      for (uint32_t i = 0; i < count; ++i, ++at) value |= uint32_t((data[at >> 3] >> (at & 7u)) & 1u) << i;
      return value;
    }
  };
  // How often the states of a triangle can be divided by four, or 0.
  inline uint32_t levels(uint32_t stride, uint32_t bits) {
    uint32_t level = 0;
    for (uint64_t n = uint64_t(stride) * 8 / bits; n > 1; n /= 4, ++level) if (n % 4) return 0;
    return level;
  }

  using Pyramid = std::vector<std::vector<uint8_t>>; // states of ever larger triangles, 4 if mixed
  inline void packBlock(const uint8_t* block, uint32_t bits, Pyramid& pyramid, Packer& out) {
    const uint32_t mask = (1u << bits) - 1u;
    for (uint32_t i = 0; i < pyramid[0].size(); ++i) pyramid[0][i] = uint8_t((block[i * bits >> 3] >> (i * bits & 7u)) & mask);
    for (size_t level = 1; level < pyramid.size(); ++level)
      for (size_t i = 0; i < pyramid[level].size(); ++i) {
        const uint8_t* child = &pyramid[level - 1][i * 4];
        pyramid[level][i] = child[0] == child[1] && child[0] == child[2] && child[0] == child[3] ? child[0] : uint8_t(4);
      }
    auto emit = [&](auto&& self, size_t level, size_t i) -> void {
      const uint8_t state = pyramid[level][i];
      if (level) out.put(state == 4, 1);
      if (state != 4) out.put(state, bits);
      else for (size_t k = 0; k < 4; ++k) self(self, level - 1, i * 4 + k);
    };
    emit(emit, pyramid.size() - 1, 0);
  }
  inline void unpackBlock(Unpacker& in, uint32_t bits, uint32_t depth, uint8_t* block) {
    auto read = [&](auto&& self, uint32_t level, uint32_t first) -> void {
      if (in.failed) return;
      if (level && in.get(1)) {
        const uint32_t quarter = 1u << (2 * (level - 1));
        for (uint32_t k = 0; k < 4; ++k) self(self, level - 1, first + k * quarter);
        return;
      }
      const uint32_t state = in.get(bits);
      const uint32_t end = first + (1u << (2 * level));
      for (uint32_t i = first; i < end;) {
        if (!(i * bits & 7u) && (end - i) * bits >= 8) {
          const uint32_t whole = (end - i) * bits / 8;
          std::memset(block + (i * bits >> 3), int(state * (bits == 2 ? 0x55u : 0xffu)), whole);
          i += whole * 8 / bits;
        } else {
          block[i * bits >> 3] |= uint8_t(state << (i * bits & 7u));
          ++i;
        }
      }
    };
    read(read, depth, 0);
  }

  inline std::vector<uint8_t> pack(const Compact& data) {
    Packer out;
    const uint32_t depth = levels(data.stride, data.bits);
    Pyramid pyramid(depth + 1);
    for (uint32_t level = 0; level <= depth; ++level) pyramid[level].resize(size_t(1) << (2 * (depth - level)));
    out.put(uint32_t(data.slots.size()), 32); out.put(data.count(), 32); out.put(data.stride, 32); out.put(data.bits, 32);
    uint32_t written = 0;
    for (const int32_t slot : data.slots) {
      out.put(slot >= 0, 1);
      if (slot < 0) { out.put(uint32_t(-1 - slot), data.bits); continue; }
      const bool fresh = uint32_t(slot) == written;
      out.put(fresh, 1);
      if (!fresh) { out.put(uint32_t(slot), 20); continue; }
      packBlock(data.blocks.data() + uint64_t(slot) * data.stride, data.bits, pyramid, out);
      ++written;
    }
    return std::move(out.bytes);
  }
  inline bool unpack(const std::vector<uint8_t>& bytes, uint32_t triangles, uint32_t stride, uint32_t bits, Compact& data) {
    Unpacker in { bytes.data(), uint64_t(bytes.size()) * 8 };
    const uint32_t slots = in.get(32), blocks = in.get(32);
    const uint32_t depth = levels(stride, bits);
    if (in.get(32) != stride || in.get(32) != bits || slots != triangles || !depth || !blocks || blocks > slots
        || uint64_t(blocks) * stride > kMaxBakedBytes) return false;
    data = {};
    data.stride = stride;
    data.bits = bits;
    data.slots.reserve(slots);
    data.blocks.resize(uint64_t(blocks) * stride);
    uint32_t written = 0;
    for (uint32_t i = 0; i < slots && !in.failed; ++i) {
      if (!in.get(1)) { data.slots.push_back(-1 - int32_t(in.get(bits))); continue; }
      if (in.get(1)) {
        if (written == blocks) return false;
        unpackBlock(in, bits, depth, data.blocks.data() + uint64_t(written) * stride);
        data.slots.push_back(int32_t(written++));
      } else {
        const uint32_t slot = in.get(20);
        if (slot >= written) return false;
        data.slots.push_back(int32_t(slot));
      }
    }
    return !in.failed && written == blocks;
  }

  inline void writeWord(std::ostream& stream, uint64_t value) {
    char bytes[8];
    for (unsigned i = 0; i != 8; ++i) bytes[i] = char(value >> (8 * i));
    stream.write(bytes, 8);
  }
  inline uint64_t readWord(std::istream& stream) {
    unsigned char bytes[8] = {};
    stream.read(reinterpret_cast<char*>(bytes), 8);
    uint64_t value = 0;
    for (unsigned i = 0; i != 8; ++i) value |= uint64_t(bytes[i]) << (8 * i);
    return value;
  }

  inline bool read(const std::filesystem::path& path, const Key& key, uint32_t triangles, uint32_t stride, uint32_t bits, Compact& data) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f || f.tellg() <= std::streamoff(48) || f.tellg() > std::streamoff(48 + 2 * kMaxBytes)) return false;
    std::vector<uint8_t> bytes(size_t(f.tellg()) - 48);
    f.seekg(0);
    const uint64_t magic = readWord(f), version = readWord(f);
    const Key stored { readWord(f), readWord(f) };
    const uint64_t size = readWord(f), hash = readWord(f);
    if (!f || magic != kMagic || version != kFileVersion || stored != key || size != bytes.size()) return false;
    f.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(size));
    if (f && checksum(bytes) == hash && unpack(bytes, triangles, stride, bits, data)) return true;
    data = {};
    return false;
  }

  // Returns how large the file is, or 0.
  inline uint64_t write(const std::filesystem::path& path, const Key& key, const Compact& compact) {
    const std::vector<uint8_t> data = pack(compact);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) return 0;
    const auto temporary = std::filesystem::path(path.wstring() + L".tmp");
    {
      std::ofstream f(temporary, std::ios::binary | std::ios::trunc);
      if (!f) return 0;
      writeWord(f, kMagic); writeWord(f, kFileVersion);
      writeWord(f, key[0]); writeWord(f, key[1]);
      writeWord(f, data.size()); writeWord(f, checksum(data));
      f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
      f.flush();
      if (!f) return 0;
    }
    std::filesystem::rename(temporary, path, ec);
    if (ec) {
      // Windows cannot rename over an existing corrupt/obsolete record. Any
      // interruption here is a cache miss; partially written data is never used.
      std::filesystem::remove(path, ec);
      ec.clear();
      std::filesystem::rename(temporary, path, ec);
    }
    return ec ? 0 : 48 + data.size();
  }

  // Files of another version are never read again.
  inline void removeOutdated(const std::filesystem::path& folder) {
    std::error_code ec;
    std::vector<std::filesystem::path> outdated;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
      if (it->path().extension() != ".ommbin") continue;
      std::ifstream f(it->path(), std::ios::binary);
      const uint64_t magic = readWord(f), version = readWord(f);
      if (f && magic == kMagic && version != kFileVersion) outdated.push_back(it->path());
    }
    for (const auto& path : outdated) std::filesystem::remove(path, ec);
  }

  // Keeps the folder below a size. Copies of the same content under different
  // names go first, then what has not been used for the longest time. Returns
  // what is left.
  inline uint64_t prune(const std::filesystem::path& folder, uint64_t limit) {
    namespace fs = std::filesystem;
    struct File { fs::path path; fs::file_time_type used; uint64_t size, content; };
    std::vector<File> files;
    uint64_t total = 0;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
      std::error_code bad;
      if (it->path().extension() != ".ommbin" || !it->is_regular_file(bad)) continue;
      const uint64_t size = it->file_size(bad);
      const auto used = it->last_write_time(bad);
      if (bad) continue;
      files.push_back({ it->path(), used, size, 0 });
      total += size;
    }
    if (total <= limit) return total;
    std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.used > b.used; });
    const uint64_t target = limit - limit / 8;
    auto drop = [&](File& file) {
      std::error_code bad;
      if (fs::remove(file.path, bad)) total -= file.size;
      file.size = 0;
    };
    std::map<std::array<uint64_t, 2>, bool> seen;
    for (auto& file : files) {
      std::ifstream f(file.path, std::ios::binary);
      f.seekg(40); // the checksum, see write
      file.content = readWord(f);
      if (f && !seen.emplace(std::array<uint64_t, 2> { file.size, file.content }, true).second) { f.close(); drop(file); }
    }
    for (auto file = files.rbegin(); file != files.rend() && total > target; ++file)
      if (file->size) drop(*file);
    return total;
  }

  enum class State : uint8_t { Pending, Hit, Miss };
  struct Record {
    std::atomic<State> state { State::Pending };
    Compact data; // Immutable after Hit is published.
    uint32_t triangles = 0, stride = 0, bits = 0; // what is expected
    uint64_t reservedBytes = 0; // Store mutex protects accounting, including completed misses.
  };

  class Store {
  public:
    explicit Store(std::filesystem::path folder) : m_folder(std::move(folder)), m_worker([this] { run(); }) { }
    ~Store() {
      { std::lock_guard<std::mutex> lock(m_mutex); m_stop = true; }
      m_condition.notify_one();
      m_worker.join();
    }
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    std::shared_ptr<Record> request(const Key& key, uint32_t triangles, uint32_t stride, uint32_t bits) {
      if (!triangles || !levels(stride, bits)) return {};
      std::lock_guard<std::mutex> lock(m_mutex);
      auto found = m_records.find(key);
      if (found != m_records.end()) return found->second;
      trim();
      if (m_jobs.size() >= 8 || m_reservedBytes > kMaxBytes || m_records.size() >= 128) return {};
      auto record = expect(triangles, stride, bits);
      m_records.emplace(key, record);
      // Warm reads must not sit behind queued writes from cold bakes.
      auto firstWrite = std::find_if(m_jobs.begin(), m_jobs.end(), [](const Job& job) { return job.source; });
      m_jobs.insert(firstWrite, { key, record });
      m_condition.notify_one();
      return record;
    }

    static std::shared_ptr<Record> expect(uint32_t triangles, uint32_t stride, uint32_t bits) {
      auto record = std::make_shared<Record>();
      record->triangles = triangles;
      record->stride = stride;
      record->bits = bits;
      return record;
    }

    // Fills a record from what the GPU baked, then saves it. On the worker, as
    // it can take a tenth of a second. The source has to stay until the record
    // is not pending any more. False while the worker is busy.
    bool fill(const Key& key, const std::shared_ptr<Record>& record, const uint8_t* source) {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (m_jobs.size() >= 8) return false;
      auto old = m_records.find(key);
      if (old != m_records.end()) { m_reservedBytes -= old->second->reservedBytes; m_records.erase(old); }
      trim();
      if (m_records.size() < 128) m_records.emplace(key, record);
      m_jobs.push_back({ key, record, source });
        m_condition.notify_one();
      return true;
    }

    std::atomic<uint64_t> diskHits { 0 }, diskMisses { 0 }, writes { 0 }, writeFailures { 0 };

  private:
    struct Job { Key key; std::shared_ptr<Record> record; const uint8_t* source = nullptr; };
    const std::filesystem::path m_folder;
    std::mutex m_mutex;
    std::condition_variable m_condition;
    std::map<Key, std::shared_ptr<Record>> m_records;
    std::deque<Job> m_jobs;
    uint64_t m_reservedBytes = 0;
    bool m_stop = false;
    std::thread m_worker;

    void trim() {
      for (auto it = m_records.begin(); it != m_records.end() && (m_reservedBytes > kMaxBytes / 2 || m_records.size() >= 128);) {
        const auto state = it->second->state.load(std::memory_order_acquire);
        if (state == State::Miss || (it->second.use_count() == 1 && state != State::Pending)) {
          m_reservedBytes -= it->second->reservedBytes;
          it = m_records.erase(it);
        } else { ++it; }
      }
    }

    void finish(const Job& job, bool hit) {
      std::lock_guard<std::mutex> lock(m_mutex);
      const auto current = m_records.find(job.key);
      if (hit && current != m_records.end() && current->second == job.record)
        m_reservedBytes += job.record->reservedBytes = job.record->data.size();
      job.record->state.store(hit ? State::Hit : State::Miss, std::memory_order_release);
    }

    void run() {
      uint64_t stored = 0;
      try {
        std::error_code ec; // left behind when the game ended in the middle of a write
        std::vector<std::filesystem::path> unfinished;
        for (std::filesystem::directory_iterator it(m_folder, ec), end; !ec && it != end; it.increment(ec))
          if (it->path().extension() == ".tmp" && it->path().stem().extension() == ".ommbin") unfinished.push_back(it->path());
        for (const auto& path : unfinished) std::filesystem::remove(path, ec);
        removeOutdated(m_folder);
        stored = prune(m_folder, kMaxDiskBytes);
      } catch (...) { }
      for (;;) {
        Job job;
        {
          std::unique_lock<std::mutex> lock(m_mutex);
          m_condition.wait(lock, [this] { return m_stop || !m_jobs.empty(); });
          if (m_jobs.empty()) return;
          job = std::move(m_jobs.front()); m_jobs.pop_front();
        }
        auto& record = *job.record;
        bool published = false;
        try {
          const auto path = m_folder / filename(job.key);
          if (job.source) {
            const bool good = compact(job.source, uint64_t(record.triangles) * record.stride, record.stride, record.bits, record.data);
            finish(job, good);
            published = true;
            const uint64_t bytes = good ? write(path, job.key, record.data) : 0;
            if (bytes) ++writes; else ++writeFailures;
            stored += bytes;
            if (stored > kMaxDiskBytes) stored = prune(m_folder, kMaxDiskBytes);
          } else {
            const bool hit = read(path, job.key, record.triangles, record.stride, record.bits, record.data);
            std::error_code ignored; // when it was last used
            if (hit) std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ignored);
            if (hit) ++diskHits; else ++diskMisses;
            finish(job, hit);
            published = true;
          }
        } catch (...) {
          if (job.source) ++writeFailures; else ++diskMisses;
          if (!published) {
            record.data = {};
            finish(job, false);
          }
        }
      }
    }
  };
}
