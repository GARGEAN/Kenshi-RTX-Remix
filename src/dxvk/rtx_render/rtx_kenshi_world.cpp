// Kenshi's scattered objects and landmarks from the installed files. The
// placement rules reproduce the game's own generator.
#include "rtx_kenshi_world.h"
#include "rtx_kenshi_hills.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string_view>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
// Placement depends on exact single-precision rounding.
#pragma float_control(precise, on)

namespace dxvk::kenshi_world {
  namespace fs = std::filesystem;
  using Bytes = std::vector<uint8_t>;
  static constexpr float kNever = std::numeric_limits<float>::infinity();

  static void prepareOpacity(Model& m) {
    if (!m.threshold || !m.mesh || m.mesh->indices.empty()) return;
    const auto& v = m.mesh->vertices;
    const auto& i = m.mesh->indices;
    auto layout = std::make_shared<ommcache::Layout>();
    if (ommcache::readLayout(v.data()->uv, v.size() * sizeof(Vertex) - offsetof(Vertex, uv), sizeof(Vertex),
        i.data(), i.size() * 4, 4, 4, uint32_t(v.size()), uint32_t(i.size() / 3), *layout)) m.opacity = std::move(layout);
  }

  static Bytes readFile(const fs::path& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return {};
    Bytes data(size_t(f.tellg()));
    f.seekg(0);
    if (!data.empty() && !f.read(reinterpret_cast<char*>(data.data()), data.size())) return {};
    return data;
  }

  struct Reader {
    const Bytes& data;
    size_t at = 0;
    template<typename T> T get() {
      T value;
      if (sizeof(T) > data.size() - at) throw std::runtime_error("truncated file");
      std::memcpy(&value, data.data() + at, sizeof(T));
      at += sizeof(T);
      return value;
    }
    void skip(size_t n) {
      if (n > data.size() - at) throw std::runtime_error("truncated file");
      at += n;
    }
    std::string word() {
      const uint32_t n = get<uint32_t>();
      const size_t start = at;
      skip(n);
      return std::string(reinterpret_cast<const char*>(data.data()) + start, n);
    }
    // Counts come from the file. Never let a bad one run past the end.
    uint32_t count() {
      const int32_t n = get<int32_t>();
      if (n < 0 || size_t(n) > data.size() - at) throw std::runtime_error("bad count");
      return uint32_t(n);
    }
  };

  // ---- FCS records and layers -------------------------------------------------

  struct Reference { std::string target; int value[3]; };
  struct Instance { std::string key, target; float transform[7]; std::vector<std::string> states; };
  struct Record {
    int kind = 0;
    std::string uid, name;
    std::unordered_map<std::string, double> numbers;
    std::unordered_map<std::string, std::string> texts;
    // Reference order decides the random sequence, so keep insertion order.
    std::vector<std::pair<std::string, std::vector<Reference>>> references;
    std::vector<Instance> instances;

    double number(const char* key, double fallback) const {
      const auto it = numbers.find(key);
      return it == numbers.end() ? fallback : it->second;
    }
    const std::string& text(const char* key) const {
      static const std::string empty;
      const auto it = texts.find(key);
      return it == texts.end() ? empty : it->second;
    }
    const std::vector<Reference>& list(const char* key) const {
      static const std::vector<Reference> empty;
      for (const auto& r : references) if (r.first == key) return r.second;
      return empty;
    }
  };
  using Database = std::unordered_map<std::string, Record>;

  template<typename Keep>
  static void mergeLayer(Database& db, const fs::path& path, Keep&& keep) {
    const Bytes data = readFile(path);
    if (data.empty()) throw std::runtime_error("cannot read " + path.string());
    Reader r { data };
    const int version = r.get<int32_t>();
    if (version == 17) r.skip(r.get<uint32_t>());
    else if (version == 16) { r.skip(4); for (int i = 0; i < 4; ++i) r.word(); }
    else if (version != 15) throw std::runtime_error("unknown version in " + path.string());
    r.skip(4);
    const uint32_t count = r.count();
    for (uint32_t n = 0; n < count; ++n) {
      r.skip(4);
      const int kind = r.get<int32_t>();
      r.skip(4);
      std::string name = r.word(), uid = r.word();
      const uint32_t flags = r.get<uint32_t>();
      const bool wanted = keep(kind);
      Record* rec = nullptr;
      if (wanted) {
        const auto added = db.try_emplace(uid);
        rec = &added.first->second;
        if (added.second) { rec->kind = kind; rec->uid = uid; rec->name = name; }
        if (flags & 2u) rec->name = name;
      }
      for (uint32_t i = r.count(); i; --i) {
        const auto key = r.word(); const bool v = r.get<uint8_t>() != 0;
        if (rec) rec->numbers[key] = v;
      }
      for (uint32_t i = r.count(); i; --i) {
        const auto key = r.word(); const float v = r.get<float>();
        if (rec) rec->numbers[key] = v;
      }
      for (uint32_t i = r.count(); i; --i) {
        const auto key = r.word(); const int32_t v = r.get<int32_t>();
        if (rec) rec->numbers[key] = v;
      }
      for (uint32_t i = r.count(); i; --i) { r.word(); r.skip(12); }
      for (uint32_t i = r.count(); i; --i) { r.word(); r.skip(16); }
      for (int list = 0; list < 2; ++list) {
        for (uint32_t i = r.count(); i; --i) {
          const auto key = r.word(); auto v = r.word();
          if (rec) rec->texts[key] = std::move(v);
        }
      }
      const bool removed = rec && rec->number("REMOVED", 0) == 1;
      if (removed) { db.erase(uid); rec = nullptr; }
      for (uint32_t i = r.count(); i; --i) {
        const auto key = r.word();
        std::vector<Reference>* list = nullptr;
        const uint32_t entries = r.count();
        if (rec && entries) {
          for (auto& existing : rec->references) if (existing.first == key) list = &existing.second;
          if (!list) { rec->references.emplace_back(key, std::vector<Reference>{}); list = &rec->references.back().second; }
        }
        for (uint32_t j = entries; j; --j) {
          Reference ref { r.word(), {} };
          for (int& v : ref.value) v = r.get<int32_t>();
          if (!rec) continue;
          const auto it = std::find_if(list->begin(), list->end(),
            [&](const Reference& o) { return o.target == ref.target; });
          const bool erase = ref.value[0] == INT32_MAX && ref.value[1] == INT32_MAX && ref.value[2] == INT32_MAX;
          if (erase) { if (it != list->end()) list->erase(it); }
          else if (it != list->end()) std::copy_n(ref.value, 3, it->value);
          else list->push_back(std::move(ref));
        }
      }
      for (uint32_t i = r.count(); i; --i) {
        Instance inst;
        inst.key = r.word(); inst.target = r.word();
        for (float& v : inst.transform) v = r.get<float>();
        for (uint32_t j = r.count(); j; --j) inst.states.push_back(r.word());
        if (!rec) continue;
        const auto it = std::find_if(rec->instances.begin(), rec->instances.end(),
          [&](const Instance& o) { return o.key == inst.key; });
        if (it == rec->instances.end()) rec->instances.push_back(std::move(inst));
        else {
          // An empty target deletes the instance. Otherwise states accumulate.
          std::vector<std::string> states;
          if (!inst.target.empty()) {
            states = std::move(it->states);
            states.insert(states.end(), inst.states.begin(), inst.states.end());
          }
          inst.states = std::move(states);
          *it = std::move(inst);
        }
      }
    }
  }

  // ---- Images -------------------------------------------------------------------

  struct Image { uint32_t width = 0, height = 0; Bytes rgba; };

  // How much of a texture a cutout at this value leaves, and how far down
  // the middle of that is. Nothing if it leaves nothing.
  struct Cutout { float part = .2f, depth = .75f; };
  static Cutout cutoutOf(const fs::path& path, uint8_t value) {
    const Bytes d = readFile(path);
    uint32_t w = 0, h = 0, code = 0;
    if (d.size() < 128 || std::memcmp(d.data(), "DDS ", 4)) return {};
    std::memcpy(&h, &d[12], 4); std::memcpy(&w, &d[16], 4); std::memcpy(&code, &d[84], 4);
    if (code != 0x35545844u || !w || !h) return {}; // DXT5
    const size_t wide = (w + 3) / 4, blocks = std::min<size_t>(wide * ((h + 3) / 4), (d.size() - 128) / 16);
    uint64_t left = 0;
    double rows = 0;
    for (size_t b = 0; b < blocks; ++b) {
      const uint8_t* p = &d[128 + b * 16];
      const int first = p[0], second = p[1];
      uint32_t kept = 0; // of the eight values a texel can have
      for (int k = 0; k < 8; ++k) {
        const int alpha = k < 2 ? p[k] : first > second ? ((8 - k) * first + (k - 1) * second) / 7
          : k < 6 ? ((6 - k) * first + (k - 1) * second) / 5 : k == 6 ? 0 : 255;
        if (alpha >= value) kept |= 1u << k;
      }
      if (!kept) continue;
      uint64_t bits = 0;
      std::memcpy(&bits, p + 2, 6);
      for (int i = 0; i < 16; ++i) if (kept >> ((bits >> (3 * i)) & 7) & 1) { ++left; rows += double(b / wide * 4 + i / 4) + .5; }
    }
    if (!left) return { 0.f, 1.f };
    return { float(double(left) / (double(w) * h)), float(rows / double(left) / h) };
  }
  static Image loadImage(const fs::path& path) {
    Image image;
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    UINT w = 0, h = 0;
    const bool ok =
         SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))
      && SUCCEEDED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder))
      && SUCCEEDED(decoder->GetFrame(0, &frame))
      && SUCCEEDED(factory->CreateFormatConverter(&converter))
      && SUCCEEDED(converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0., WICBitmapPaletteTypeCustom))
      && SUCCEEDED(converter->GetSize(&w, &h)) && w && h && w <= 8192 && h <= 8192;
    if (ok) {
      image.rgba.resize(size_t(w) * h * 4);
      if (SUCCEEDED(converter->CopyPixels(nullptr, w * 4, UINT(image.rgba.size()), image.rgba.data()))) {
        image.width = w; image.height = h;
      } else image.rgba.clear();
    }
    if (converter) converter->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (factory) factory->Release();
    if (!image.width) throw std::runtime_error("cannot decode " + path.string());
    return image;
  }

  bool decodePicture(const fs::path& path, std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool read = false;
    try {
      Image image = loadImage(path);
      rgba = std::move(image.rgba); width = image.width; height = image.height;
      read = true;
    } catch (const std::exception&) { }
    if (SUCCEEDED(com)) CoUninitialize();
    return read;
  }

  static Image halve(const Image& in) {
    Image out { std::max(1u, in.width / 2), std::max(1u, in.height / 2), {} };
    out.rgba.resize(size_t(out.width) * out.height * 4);
    const uint32_t sx = in.width > 1 ? 1 : 0, sy = in.height > 1 ? 1 : 0;
    for (uint32_t y = 0; y < out.height; ++y)
      for (uint32_t x = 0; x < out.width; ++x)
        for (uint32_t c = 0; c < 4; ++c) {
          auto at = [&](uint32_t dx, uint32_t dy) {
            return uint32_t(in.rgba[((size_t(y) * (1 + sy) + dy) * in.width + size_t(x) * (1 + sx) + dx) * 4 + c]);
          };
          out.rgba[(size_t(y) * out.width + x) * 4 + c] = uint8_t((at(0, 0) + at(sx, 0) + at(0, sy) + at(sx, sy) + 2) / 4);
        }
    return out;
  }

  // Uncompressed BGRA with a full mip chain.
  static void writeDds(const fs::path& path, Image image, uint32_t size) {
    while (image.width > size && image.height > size) image = halve(image);
    uint32_t mips = 1;
    while ((std::max(image.width, image.height) >> mips) != 0) ++mips;
    uint32_t header[32] = { 0x20534444u, 124u, 0x2100fu, image.height, image.width, image.width * 4u, 0u, mips };
    header[19] = 32u; header[20] = 0x41u; header[22] = 32u;
    header[23] = 0x00ff0000u; header[24] = 0x0000ff00u; header[25] = 0x000000ffu; header[26] = 0xff000000u;
    header[27] = 0x401008u;
    const auto temporary = fs::path(path).concat(".tmp");
    {
      std::ofstream f(temporary, std::ios::binary);
      f.write(reinterpret_cast<const char*>(header), sizeof(header));
      for (uint32_t m = 0; m < mips; ++m) {
        if (m) image = halve(image);
        Bytes bgra = image.rgba;
        for (size_t i = 0; i < bgra.size(); i += 4) std::swap(bgra[i], bgra[i + 2]);
        f.write(reinterpret_cast<const char*>(bgra.data()), bgra.size());
      }
      if (!f) throw std::runtime_error("cannot write " + path.string());
    }
    fs::rename(temporary, path);
  }

  // The cutout test needs any texel below full alpha. BC1 and BC5 have none.
  static bool hasTransparency(const fs::path& path) {
    const Bytes d = readFile(path);
    if (d.size() < 128 || std::memcmp(d.data(), "DDS ", 4)) return false;
    uint32_t w, h, code;
    std::memcpy(&h, &d[12], 4); std::memcpy(&w, &d[16], 4); std::memcpy(&code, &d[84], 4);
    if (code == 0x31545844u) return false; // DXT1
    if (code != 0x35545844u) return true;  // DXT5 below, anything else is assumed to
    const size_t blocks = std::min<size_t>(size_t((w + 3) / 4) * ((h + 3) / 4), (d.size() - 128) / 16);
    for (size_t b = 0; b < blocks; ++b) {
      const uint8_t* p = &d[128 + b * 16];
      if (p[0] == 255 && p[1] == 255) {
        // Equal endpoints use the mode where index 6 means fully transparent.
        uint64_t bits = 0;
        std::memcpy(&bits, p + 2, 6);
        bool clear = false;
        for (int i = 0; i < 16; ++i) clear |= ((bits >> (3 * i)) & 7) == 6;
        if (clear) return true;
      } else return true;
    }
    return false;
  }

  // Whether the renderer can load this texture. Mods also use pictures and
  // DDS formats it cannot read; what uses those stays with the game's own draws.
  static bool loadableTexture(const fs::path& path) {
    try { (void) path.string(); } catch (const std::exception&) { return false; } // the loader needs a plain name
    std::ifstream f(path, std::ios::binary);
    uint32_t h[37] {};
    f.read(reinterpret_cast<char*>(h), sizeof(h));
    if (f.gcount() < 128 || h[0] != 0x20534444u || !h[3] || !h[4]) return false;
    const uint32_t levels = h[2] & 0x20000u ? h[7] : 1u;
    if (!levels || levels > 16u) return false;
    uint64_t block = 0, first = 128;
    if (h[20] & 4u) {
      auto code = [](const char* c) { uint32_t v; std::memcpy(&v, c, 4); return v; };
      if (h[21] == code("DXT1") || h[21] == code("ATI1") || h[21] == code("BC4U")) block = 8;
      else if (h[21] == code("DXT3") || h[21] == code("DXT5") || h[21] == code("ATI2") || h[21] == code("BC5U")) block = 16;
      else if (h[21] == code("DX10") && f.gcount() == sizeof(h)) {
        const uint32_t format = h[32]; // DXGI: BC1 to BC5, BC6H and BC7
        first = 148;
        if (format < 71u || (format > 84u && format < 95u) || format > 99u || format % 3 == 1u) return false;
        block = format <= 72u || (format >= 80u && format <= 81u) ? 8 : 16;
      } else return false;
    } else if (h[22] != 32u || h[24] != 0xff00u || h[26] != 0xff000000u
            || !((h[23] == 0xff0000u && h[25] == 0xffu) || (h[23] == 0xffu && h[25] == 0xff0000u))) return false;
    uint64_t size = first;
    for (uint32_t m = 0; m < levels; ++m) {
      const uint64_t w = std::max(1u, h[4] >> m), t = std::max(1u, h[3] >> m);
      size += block ? (w + 3) / 4 * ((t + 3) / 4) * block : w * t * 4;
    }
    std::error_code ec;
    return size <= fs::file_size(path, ec) && !ec;
  }

  // ---- OGRE meshes ----------------------------------------------------------------

  static std::shared_ptr<const Mesh> loadMesh(const fs::path& path) {
    const Bytes raw = readFile(path);
    const auto newline = std::find(raw.begin(), raw.end(), uint8_t('\n'));
    if (newline == raw.end()) throw std::runtime_error("cannot read " + path.string());
    Reader r { raw, size_t(newline - raw.begin()) + 1 };
    struct Stream { const uint8_t* data = nullptr; uint32_t stride = 0, type = 0; bool first = false; };
    struct Geometry { uint32_t count = 0; std::map<uint32_t, Stream> fields; };
    auto peek = [&]() -> uint32_t {
      uint16_t id = 0;
      if (r.at + 2 <= raw.size()) std::memcpy(&id, &raw[r.at], 2);
      return id;
    };
    // Sizes in old files can be wrong, so read geometry sequentially.
    auto header = [&](uint16_t expected) {
      if (r.get<uint16_t>() != expected) throw std::runtime_error("unexpected chunk in " + path.string());
      return r.get<uint32_t>();
    };
    auto mesh = std::make_shared<Mesh>();
    auto geometry = [&]() {
      Geometry g;
      header(0x5000);
      g.count = r.get<uint32_t>();
      header(0x5100);
      struct Field { uint16_t source, type, semantic, offset, index; };
      std::vector<Field> fields;
      while (peek() == 0x5110) { header(0x5110); fields.push_back(r.get<Field>()); }
      std::map<uint16_t, std::pair<const uint8_t*, uint32_t>> streams;
      while (peek() == 0x5200) {
        header(0x5200);
        const uint16_t slot = r.get<uint16_t>(), stride = r.get<uint16_t>();
        header(0x5210);
        const size_t start = r.at;
        r.skip(size_t(g.count) * stride);
        streams[slot] = { raw.data() + start, stride };
      }
      for (const auto& f : fields) {
        const auto s = streams.find(f.source);
        if (f.index || s == streams.end() || f.offset + 4u > s->second.second) continue;
        g.fields[f.semantic] = { s->second.first + f.offset, s->second.second, f.type, !f.source && !f.offset };
      }
      if (!mesh->format)
        for (const auto& f : fields)
          for (uint16_t v : { f.source, f.type, f.semantic, f.offset, f.index }) mesh->format = (mesh->format ^ (v + 1u)) * 1099511628211ull;
      return g;
    };

    header(0x3000);
    r.skip(1);
    std::optional<Geometry> shared;
    if (peek() == 0x5000) shared = geometry();
    struct Corner { Vertex v; uint32_t colour; };
    struct Hash { size_t operator()(const Corner& c) const {
      uint64_t h = 1469598103934665603ull;
      uint32_t words[9]; std::memcpy(words, &c, sizeof(words));
      for (uint32_t w : words) h = (h ^ w) * 1099511628211ull;
      return size_t(h ^ (h >> 32));
    } };
    struct Same { bool operator()(const Corner& a, const Corner& b) const { return !std::memcmp(&a, &b, sizeof(Corner)); } };
    static_assert(sizeof(Corner) == 36);
    std::unordered_map<Corner, uint32_t, Hash, Same> unique;
    bool coloured = false;
    while (peek() == 0x4000) {
      header(0x4000);
      while (r.get<uint8_t>() != '\n') {}
      const bool useShared = r.get<uint8_t>() != 0;
      const uint32_t n = r.get<uint32_t>();
      const bool wide = r.get<uint8_t>() != 0;
      const size_t start = r.at;
      r.skip(size_t(n) * (wide ? 4 : 2));
      if (n) mesh->sections.push_back(n);
      if (useShared && !shared) throw std::runtime_error("missing shared vertices in " + path.string());
      const Geometry g = useShared ? *shared : geometry();
      const auto position = g.fields.find(1), normal = g.fields.find(4), uv = g.fields.find(7), colour = g.fields.find(5);
      if (n) {
        Mesh::Start start;
        if (position != g.fields.end() && position->second.type == 2 && position->second.first) {
          start.count = std::min(g.count, uint32_t(start.at.size() / 3));
          for (uint32_t i = 0; i < start.count; ++i)
            std::memcpy(&start.at[i * 3], position->second.data + size_t(i) * position->second.stride, 12);
        }
        mesh->starts.push_back(start);
      }
      if (n >= 3 && position != g.fields.end() && position->second.type == 2) {
        auto corner = [&](uint32_t i) {
          uint32_t index = 0;
          std::memcpy(&index, &raw[start + size_t(i) * (wide ? 4 : 2)], wide ? 4 : 2);
          if (index >= g.count) throw std::runtime_error("bad index in " + path.string());
          Corner c {};
          auto read = [&](const auto& f, void* dest, size_t bytes) {
            std::memcpy(dest, f->second.data + size_t(index) * f->second.stride, bytes);
          };
          read(position, c.v.position, 12);
          if (normal != g.fields.end() && normal->second.type == 2) read(normal, c.v.normal, 12);
          if (uv != g.fields.end() && uv->second.type >= 1 && uv->second.type <= 3) read(uv, c.v.uv, 8);
          c.colour = 0xffffffffu;
          if (colour != g.fields.end() && (colour->second.type == 10 || colour->second.type == 11 || colour->second.type == 4)) {
            read(colour, &c.colour, 4);
            if (colour->second.type == 11)
              c.colour = (c.colour & 0xff00ff00u) | ((c.colour & 0xffu) << 16) | ((c.colour >> 16) & 0xffu);
            coloured = true;
          }
          return c;
        };
        for (uint32_t i = 0; i + 2 < n; i += 3) {
          Corner tri[3] = { corner(i), corner(i + 1), corner(i + 2) };
          float face[3] {};
          bool have = false;
          for (auto& c : tri) {
            if (c.v.normal[0] != 0 || c.v.normal[1] != 0 || c.v.normal[2] != 0) continue;
            if (!have) {
              float a[3], b[3];
              for (int k = 0; k < 3; ++k) {
                a[k] = tri[1].v.position[k] - tri[0].v.position[k];
                b[k] = tri[2].v.position[k] - tri[0].v.position[k];
              }
              face[0] = a[1] * b[2] - a[2] * b[1];
              face[1] = a[2] * b[0] - a[0] * b[2];
              face[2] = a[0] * b[1] - a[1] * b[0];
              const float length = std::sqrt(face[0] * face[0] + face[1] * face[1] + face[2] * face[2]);
              for (float& f : face) f = length > 0 ? f / length : 0.f;
              if (!(length > 0)) face[1] = 1.f;
              have = true;
            }
            std::copy_n(face, 3, c.v.normal);
          }
          for (const auto& c : tri) {
            const auto added = unique.try_emplace(c, uint32_t(mesh->vertices.size()));
            if (added.second) {
              mesh->vertices.push_back(c.v);
              mesh->colours.push_back(c.colour);
            }
            mesh->indices.push_back(added.first->second);
          }
        }
      }
      while (peek() == 0x4010 || peek() == 0x4100 || peek() == 0x4200) {
        r.skip(2);
        const uint32_t size = r.get<uint32_t>();
        if (size < 6) throw std::runtime_error("bad chunk in " + path.string());
        r.skip(size - 6);
      }
    }
    // Only the index counts of the detail levels, to recognise their draws.
    const std::string version(raw.begin(), newline);
    const size_t draws = mesh->sections.size();
    if (version.find("v1.100") != std::string::npos) try {
      while (r.at + 6 <= raw.size() && peek() != 0x8000) {
        r.skip(2);
        const uint32_t size = r.get<uint32_t>();
        if (size < 6) break;
        r.skip(size - 6);
      }
      if (peek() == 0x8000) {
        header(0x8000);
        while (r.get<uint8_t>() != '\n') {}
        for (uint32_t level = r.get<uint16_t>(); level > 1 && peek() == 0x8120; --level) {
          const size_t next = r.at;
          const uint32_t size = header(0x8120);
          r.skip(4);
          for (size_t part = 0; part < draws; ++part) {
            const uint32_t n = r.get<uint32_t>();
            r.skip(4);
            const int32_t buffer = r.get<int32_t>();
            if (n) mesh->reduced.push_back(n);
            if (buffer != -1 && buffer != int32_t(part)) continue;
            const bool wide = r.get<uint8_t>() != 0;
            r.skip(size_t(r.get<uint32_t>()) * (wide ? 4 : 2));
          }
          if (r.at != next + size) { mesh->reduced.clear(); break; }
        }
      }
    } catch (const std::exception&) { mesh->reduced.clear(); }
    if (!coloured) mesh->colours.clear();
    if (mesh->indices.empty() || mesh->indices.size() > 4u << 20) throw std::runtime_error("no triangles in " + path.string());
    mesh->lower.fill(std::numeric_limits<float>::max());
    mesh->upper.fill(-std::numeric_limits<float>::max());
    float d2 = 0;
    for (const auto& v : mesh->vertices)
      for (int k = 0; k < 3; ++k) {
        if (!(std::abs(v.position[k]) < 100000.f) || !(std::abs(v.normal[k]) <= 1.01f))
          throw std::runtime_error("bad vertex in " + path.string());
        mesh->lower[k] = std::min(mesh->lower[k], v.position[k]);
        mesh->upper[k] = std::max(mesh->upper[k], v.position[k]);
      }
    for (int k = 0; k < 3; ++k) d2 += (mesh->upper[k] - mesh->lower[k]) * (mesh->upper[k] - mesh->lower[k]);
    mesh->diameter = std::sqrt(d2);
    for (auto& v : mesh->vertices)
      for (float& t : v.uv) if (!std::isfinite(t)) t = 0.f;
    return mesh;
  }

  // ---- World maps and rules ---------------------------------------------------------

  struct HeightMap {
    HANDLE file = INVALID_HANDLE_VALUE, mapping = nullptr;
    const uint8_t* view = nullptr;
    const uint8_t* samples = nullptr;
    static constexpr uint32_t side = 16385;

    void open(const fs::path& path) {
      file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
      LARGE_INTEGER size {};
      if (file == INVALID_HANDLE_VALUE || !GetFileSizeEx(file, &size)) throw std::runtime_error("cannot open the height map");
      mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
      view = mapping ? static_cast<const uint8_t*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0)) : nullptr;
      if (!view || size.QuadPart < 8 || std::memcmp(view, "II*\0", 4)) throw std::runtime_error("cannot map the height map");
      const uint64_t bytes = uint64_t(size.QuadPart);
      auto read32 = [&](uint64_t at) { uint32_t v = 0; if (at + 4 <= bytes) std::memcpy(&v, view + at, 4); return v; };
      auto read16 = [&](uint64_t at) { uint16_t v = 0; if (at + 2 <= bytes) std::memcpy(&v, view + at, 2); return v; };
      std::map<uint16_t, uint32_t> tags;
      const uint64_t directory = read32(4);
      for (uint32_t i = 0; i < read16(directory); ++i) {
        const uint64_t e = directory + 2 + uint64_t(i) * 12;
        if (read32(e + 4) == 1) tags[read16(e)] = read16(e + 2) == 4 ? read32(e + 8) : read16(e + 8);
      }
      if (tags[256] != side || tags[257] != side || tags[258] != 16 || tags[259] != 1 || !tags[273]
          || uint64_t(tags[273]) + uint64_t(side) * side * 2 > bytes) throw std::runtime_error("unexpected height map layout");
      samples = view + tags[273];
    }
    ~HeightMap() {
      if (view) UnmapViewOfFile(view);
      if (mapping) CloseHandle(mapping);
      if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
    uint16_t at(uint32_t x, uint32_t z) const {
      uint16_t v;
      std::memcpy(&v, samples + (uint64_t(z) * side + x) * 2, 2);
      return v;
    }
  };

  std::shared_ptr<const Hills> readHills(const fs::path& heightMap, float x, float z) {
    try {
      HeightMap map;
      map.open(heightMap);
      constexpr int samples = 4, cells = int(HeightMap::side - 1) / samples;
      static_assert(cells * Hills::cellSize == -2.f * Hills::corner);
      auto first = [&](float at) {
        return int(std::clamp((at - Hills::corner) / Hills::cellSize - Hills::side / 2, 0.f, float(cells - Hills::side)));
      };
      auto hills = std::make_shared<Hills>();
      hills->firstX = first(x);
      hills->firstZ = first(z);
      hills->lowest.assign(size_t(Hills::side) * Hills::side, std::numeric_limits<float>::max());
      // Neighbours share the samples on their border.
      for (int n = 0; n <= Hills::side * samples; ++n)
        for (int i = 0; i < Hills::side; ++i) {
          uint16_t low = 0xffff;
          for (int k = 0; k <= samples; ++k)
            low = std::min(low, map.at(uint32_t((hills->firstX + i) * samples + k), uint32_t(hills->firstZ * samples + n)));
          const float height = float(low) * float(9800. / 65535.);
          for (int j = std::max((n - 1) / samples, 0); j <= std::min(n / samples, Hills::side - 1); ++j)
            hills->lowest[size_t(j) * Hills::side + i] = std::min(hills->lowest[size_t(j) * Hills::side + i], height);
        }
      return hills;
    } catch (const std::exception&) {
      return nullptr; // the game keeps drawing everything
    }
  }

  static int32_t noise(int64_t x, int64_t z) {
    uint32_t n = uint32_t(x + 57 * z);
    n ^= n << 13;
    return int32_t((n * (60493u * n * n + 19990303u) + 1376312589u) & 0x7fffffffu);
  }

  using Matrix = std::array<double, 9>;
  static Matrix multiply(const Matrix& a, const Matrix& b) {
    Matrix m {};
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) for (int k = 0; k < 3; ++k) m[i * 3 + j] += a[i * 3 + k] * b[k * 3 + j];
    return m;
  }
  // Row-vector rotation from OGRE's w, x, y, z quaternion.
  static Matrix quaternion(double w, double x, double y, double z) {
    const Matrix c { 0, -z, y, z, 0, -x, -y, x, 0 };
    const Matrix cc = multiply(c, c);
    Matrix m { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    for (int i = 0; i < 9; ++i) m[i] += -2 * w * c[i] + 2 * cc[i];
    return m;
  }

  struct Random {
    std::mt19937 engine;
    uint32_t draw() { return engine(); }
    float uniform(double a, double b) {
      return float(a + draw() / 4294967295. * double(float(b) - float(a)));
    }
  };

  struct Town { double x, z, radius; const Record* record; };
  struct Layer { fs::path data, level; std::string folder; };

  static float zoneDistance(int index, float x, float z) {
    const float x0 = zoneCorner(index % zoneCount), z0 = zoneCorner(index / zoneCount);
    const float dx = std::max({ x0 - x, x - (x0 + zoneSize), 0.f }), dz = std::max({ z0 - z, z - (z0 + zoneSize), 0.f });
    return std::sqrt(dx * dx + dz * dz);
  }

  // Foliage meshes and landmarks read the same material fields under two names.
  struct Surface { const Record* record; bool leaves; int mode; Family family; };

  struct World::Impl {
    static constexpr int kBuilding = 0, kTown = 13, kBiome = 28, kPart = 29, kList = 30, kState = 35, kMaterial = 44, kLight = 88;
    static constexpr int kLayer = 59, kFoliage = 60, kGrass = 61, kFeature = 69;
    fs::path game, cache;
    std::vector<Layer> layers;
    std::vector<fs::path> modRoots;
    Database db;
    HeightMap height;
    Image biomes;
    std::unordered_map<uint32_t, const Record*> biomeRecords;
    std::unordered_map<uint32_t, int> biomeIndex;
    std::vector<std::shared_ptr<const Biome>> biomeSets;
    std::vector<Town> towns;
    std::vector<LiveTown> clearings; // what keeps scattered objects away
    struct Landmark { const Record* record; float position[3], scale[3], rotation[4]; };
    std::vector<std::vector<Landmark>> landmarks { size_t(zoneCount * zoneCount) };
    std::map<int, Image> overlays;
    std::vector<int> overlayOrder;
    std::unordered_map<std::string, std::shared_ptr<const Mesh>> meshes;
    std::unordered_map<std::string, bool> transparency;
    std::map<std::tuple<const Record*, bool, int, int, int, uint32_t>, int> modelIndex;
    static constexpr int sharedRegion = -2; // the model's region can change
    std::map<std::tuple<std::string, const Record*, uint32_t>, int> partIndex;
    fs::path saves; // holds the running game's working copy
    std::vector<std::shared_ptr<const Model>> models;
    uint32_t skippedModels = 0, mirrored = 0;

    fs::path resolve(std::string path) const {
      std::replace(path.begin(), path.end(), '\\', '/');
      while (path.rfind("./", 0) == 0) path.erase(0, 2);
      while (!path.empty() && path.front() == '/') path.erase(0, 1);
      if (path.size() < 5 || path.find(':') != std::string::npos || path.find("..") != std::string::npos) return {};
      std::error_code ec;
      fs::path direct = game / fs::u8path(path);
      if (fs::path other = replaced(direct); !other.empty()) return other;
      if (fs::is_regular_file(direct, ec)) return direct;
      // Mods refer to their own files through mods/<name>/, also when Steam
      // keeps them in its workshop folder.
      if (_strnicmp(path.c_str(), "mods/", 5) == 0) {
        const auto slash = path.find('/', 5);
        if (slash != std::string::npos) {
          const auto folder = path.substr(5, slash - 5);
          for (const auto& layer : layers) {
            if (_stricmp(layer.folder.c_str(), folder.c_str())) continue;
            fs::path moved = layer.data.parent_path() / fs::u8path(path.substr(slash + 1));
            if (fs::is_regular_file(moved, ec)) return moved;
          }
        }
      }
      // The game finds files by name alone, whatever folder a record gives.
      if (filesByName.empty()) {
        filesByName["/"]; // looked, even if there is nothing
        auto list = [&](const fs::path& folder) {
          for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; it != end; it.increment(ec)) {
            if (ec) break;
            const std::string extension = lowered(it->path().extension().u8string());
            if (extension != ".dds" && extension != ".mesh" && extension != ".png" && extension != ".tga" && extension != ".jpg") continue;
            filesByName.emplace(lowered(it->path().filename().u8string()), it->path());
          }
        };
        list(game / "data");
        for (const auto& layer : layers) if (layer.data.parent_path() != game / "data") list(layer.data.parent_path());
      }
      const auto byName = filesByName.find(lowered(path.substr(path.find_last_of('/') + 1)));
      return byName != filesByName.end() ? orReplaced(byName->second) : fs::path {};
    }
    // A mod replaces a file of the game by having one of the same name: the game
    // registers the folders of mods after its own, mod by mod in load order
    // (FUN_140816d90), and OGRE keeps the last file of a name in each group. A
    // folder is in the group resources.cfg gives it or the nearest folder above
    // it.
    mutable std::unordered_map<std::string, std::string> groups; // by folder inside data
    mutable std::unordered_map<std::string, fs::path> fromMods;  // by group and file name
    std::string groupOf(fs::path folder) const {
      for (; !folder.empty() && folder != folder.parent_path(); folder = folder.parent_path())
        if (const auto known = groups.find(lowered(folder.generic_u8string())); known != groups.end()) return known->second;
      return "General";
    }
    void readGroups() const {
      std::ifstream file(game / "resources.cfg");
      std::string line, group = "General";
      while (std::getline(file, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '/')) line.pop_back();
        if (line.size() > 2 && line.front() == '[' && line.back() == ']') group = line.substr(1, line.size() - 2);
        constexpr const char* start = "FileSystem=./data/";
        if (line.rfind(start, 0) != 0) continue;
        const std::string folder = lowered(line.substr(std::strlen(start)));
        groups.emplace(folder, group);
        if (folder.rfind("land", 0) == 0) groups.emplace("newland/" + folder, group); // the game does the same
      }
    }
    mutable bool listedMods = false;
    fs::path replaced(const fs::path& file) const {
      if (!listedMods) {
        listedMods = true;
        readGroups();
        std::error_code ec;
        const fs::path data = game / "data";
        for (const auto& layer : layers) {
          const fs::path root = layer.data.parent_path();
          if (root == data) continue;
          fs::path folder;
          std::string group;
          for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; it != end; it.increment(ec)) {
            if (ec) break;
            const std::string extension = lowered(it->path().extension().u8string());
            if (extension != ".dds" && extension != ".mesh" && extension != ".png" && extension != ".tga" && extension != ".jpg") continue;
            if (it->path().parent_path() != folder) {
              folder = it->path().parent_path();
              group = folder == root ? "General" : groupOf(folder.lexically_relative(root));
            }
            fromMods[group + "/" + lowered(it->path().filename().u8string())] = it->path();
          }
        }
      }
      if (fromMods.empty()) return {};
      auto inside = file.parent_path().lexically_relative(game / "data");
      if (inside.empty() || *inside.begin() == "..") { // mods/<name>/...
        inside.clear();
        const auto rest = file.parent_path().lexically_relative(game / "mods");
        if (!rest.empty() && *rest.begin() != "..") for (auto part = std::next(rest.begin()); part != rest.end(); ++part) inside /= *part;
      }
      const auto found = fromMods.find(groupOf(inside) + "/" + lowered(file.filename().u8string()));
      return found != fromMods.end() ? found->second : fs::path {};
    }
    fs::path orReplaced(fs::path file) const {
      fs::path other = replaced(file);
      return other.empty() ? file : other;
    }

    static std::string lowered(std::string text) {
      std::transform(text.begin(), text.end(), text.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; });
      return text;
    }
    mutable std::unordered_map<std::string, fs::path> filesByName;

    static std::vector<fs::path> workshopFolders(const fs::path& game) {
      std::vector<fs::path> out;
      std::vector<fs::path> libraries;
      const auto apps = game.parent_path().parent_path(); // steamapps/common/Kenshi
      if (_wcsicmp(apps.filename().c_str(), L"steamapps") == 0) libraries.push_back(apps);
      wchar_t steam[MAX_PATH] {};
      DWORD bytes = sizeof(steam) - sizeof(wchar_t);
      if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, steam, &bytes) == ERROR_SUCCESS) {
        libraries.push_back(fs::path(steam) / "steamapps");
        const Bytes text = readFile(fs::path(steam) / "steamapps/libraryfolders.vdf");
        const std::string s(text.begin(), text.end());
        for (size_t at = s.find("\"path\""); at != std::string::npos; at = s.find("\"path\"", at + 6)) {
          const auto a = s.find('"', at + 6), b = a == std::string::npos ? a : s.find('"', a + 1);
          if (b == std::string::npos) break;
          std::string p = s.substr(a + 1, b - a - 1), clean;
          for (size_t i = 0; i < p.size(); ++i) { if (p[i] == '\\' && i + 1 < p.size() && p[i + 1] == '\\') ++i; clean += p[i]; }
          libraries.push_back(fs::u8path(clean) / "steamapps");
        }
      }
      std::error_code ec;
      for (const auto& library : libraries) {
        const auto folder = library / "workshop/content/233860";
        if (fs::is_directory(folder, ec) && std::find(out.begin(), out.end(), folder) == out.end()) out.push_back(folder);
      }
      return out;
    }

    void findLayers() {
      const fs::path data = game / "data", level = data / "newland/leveldata";
      for (const char* name : { "gamedata.base", "Newwworld.mod", "Dialogue.mod", "rebirth.mod" }) {
        const fs::path file = data / name;
        layers.push_back({ file, layers.empty() ? level : level / file.stem(), {} });
      }
      std::ifstream list(data / "mods.cfg");
      std::vector<fs::path> workshop;
      bool searched = false;
      std::string name;
      std::error_code ec;
      while (std::getline(list, name)) {
        while (!name.empty() && (name.back() == '\r' || name.back() == ' ')) name.pop_back();
        if (name.size() < 5 || name.find_first_of("/\\:") != std::string::npos) continue;
        const fs::path file = fs::u8path(name);
        fs::path found;
        for (const fs::path& candidate : { game / "mods" / file.stem() / file, data / file })
          if (found.empty() && fs::is_regular_file(candidate, ec)) found = candidate;
        if (found.empty()) {
          if (!searched) { workshop = workshopFolders(game); searched = true; }
          for (const auto& folder : workshop)
            for (const auto& item : fs::directory_iterator(folder, ec))
              if (found.empty() && fs::is_regular_file(item.path() / file, ec)) found = item.path() / file;
        }
        if (!found.empty()) layers.push_back({ found, found.parent_path() / "leveldata", file.stem().u8string() });
      }
    }

    Database level(const std::string& name) const {
      Database out;
      std::error_code ec;
      for (const auto& layer : layers) {
        const auto path = layer.level / name;
        if (fs::is_regular_file(path, ec)) mergeLayer(out, path, [](int) { return true; });
      }
      return out;
    }

    void load() {
      findLayers();
      for (const auto& layer : layers)
        mergeLayer(db, layer.data, [](int kind) {
          return kind == kTown || kind == kBiome || kind == kLayer || kind == kFoliage || kind == kGrass || kind == kFeature
            || kind == kBuilding || kind == kPart || kind == kMaterial || kind == kLight;
        });
      const fs::path land = game / "data/newland/land";
      height.open(land / "fullmap.tif");
      biomes = loadImage(land / "biomemap.png");
      if (biomes.width != 1024 || biomes.height != 1024) throw std::runtime_error("unexpected biome map size");
      // Several records can share an index. The game's order is the smallest ID.
      for (const auto& entry : db) {
        if (entry.second.kind != kBiome || !entry.second.numbers.count("index")) continue;
        auto& slot = biomeRecords[uint32_t(int64_t(entry.second.number("index", 0)))];
        if (!slot || entry.second.uid < slot->uid) slot = &entry.second;
      }
      loadTowns();
      loadLandmarks(land / "features.dat");
      try { loadBlends(land); } catch (const std::exception&) { blends.clear(); } // the game keeps its ground
      findSaves();
    }

    void loadTowns() {
      const Database levels = level("leveldata.level");
      const auto it = levels.find("0-townlist");
      if (it == levels.end()) return;
      for (const auto& inst : it->second.instances) {
        const auto town = db.find(inst.target);
        if (town == db.end() || town->second.number("type", -1) == 8) continue;
        towns.push_back({ inst.transform[0], inst.transform[2], town->second.number("no-foliage range", 2000.), &town->second });
        clearings.push_back({ inst.transform[0], inst.transform[2], float(towns.back().radius), false, nullptr });
      }
    }

    // Follows the running game's list of towns. The game looks at it when it
    // fills a zone, so what changes in play shows once a zone is filled again.
    // A loaded save fills them all: returns the zones to redo then.
    std::vector<int> updateTowns(std::vector<LiveTown> next) {
      std::vector<int> stale;
      // The towns of the level have to be there, or the game is still loading.
      auto place = [](float x, float z) { return std::make_pair(int(std::floor(x / 16.f)), int(std::floor(z / 16.f))); };
      std::set<std::pair<int, int>> places;
      for (const auto& t : next) places.insert(place(t.x, t.z));
      size_t found = 0;
      for (const auto& t : towns) {
        bool here = false;
        for (int j = -1; j <= 1 && !here; ++j) for (int i = -1; i <= 1 && !here; ++i) here = places.count(place(float(t.x) + 16.f * i, float(t.z) + 16.f * j)) != 0;
        found += here;
      }
      if (next.empty() || found * 2 < towns.size()) return stale;
      auto order = [](const LiveTown& a, const LiveTown& b) { return std::tie(a.x, a.z, a.radius, a.player) < std::tie(b.x, b.z, b.radius, b.player); };
      std::sort(next.begin(), next.end(), order);
      std::sort(clearings.begin(), clearings.end(), order);
      std::vector<LiveTown> changed;
      std::set_symmetric_difference(clearings.begin(), clearings.end(), next.begin(), next.end(), std::back_inserter(changed), order);
      // Direct cells can outlive many native zone reloads at long view distances.
      if (!changed.empty()) {
        // A town counts where it is the nearest one, which can also end the
        // clearing of a larger one.
        float reach = 0.f;
        for (const auto* list : { &clearings, &next }) for (const auto& t : *list) reach = std::max(reach, t.radius);
        for (int zone = 0; zone < zoneCount * zoneCount; ++zone)
          if (std::any_of(changed.begin(), changed.end(), [&](const LiveTown& t) { return zoneDistance(zone, t.x, t.z) <= reach; })) stale.push_back(zone);
        rockZones.clear();
        rockOrder.clear();
      }
      clearings = std::move(next);
      return stale;
    }

    void loadLandmarks(const fs::path& path) {
      const Bytes data = readFile(path);
      if (data.size() < 8 + 4096 * 8 || std::memcmp(data.data(), "MF01", 4)) throw std::runtime_error("unexpected landmark file");
      for (uint32_t k = 0; k < 4096; ++k) {
        Reader entry { data, 8 + size_t(k) * 8 };
        const uint32_t base = entry.get<uint32_t>();
        if (!base) continue;
        Reader r { data, base };
        float last[3] = { kNever, kNever, kNever };
        for (uint32_t n = r.get<uint32_t>(); n; --n) {
          const uint8_t length = r.get<uint8_t>();
          const size_t start = r.at;
          r.skip(length);
          const std::string uid(reinterpret_cast<const char*>(data.data()) + start, length);
          const auto v = r.get<std::array<float, 10>>();
          const bool repeat = last[0] == v[0] && last[1] == v[1] && last[2] == v[2];
          std::copy_n(v.data(), 3, last);
          const auto rec = db.find(uid);
          if (repeat || rec == db.end() || rec->second.number("hidden", 0) != 0) continue;
          if (!std::all_of(v.begin(), v.end(), [](float f) { return std::isfinite(f); })) continue;
          Landmark mark { &rec->second };
          std::copy_n(v.data(), 3, mark.position);
          std::copy_n(v.data() + 3, 3, mark.scale);
          std::copy_n(v.data() + 6, 4, mark.rotation);
          const int x = int(std::floor(v[0] / zoneSize)) + 32, z = int(std::floor(v[2] / zoneSize)) + 32;
          // The game discards those that are filed under another zone.
          if (x >= 0 && z >= 0 && x < zoneCount && z < zoneCount && uint32_t(z * zoneCount + x) == k) landmarks[k].push_back(mark);
        }
      }
    }

    const Image& overlay(int region) {
      const auto it = overlays.find(region);
      if (it != overlays.end()) return it->second;
      if (overlayOrder.size() >= 6) { overlays.erase(overlayOrder.front()); overlayOrder.erase(overlayOrder.begin()); }
      Image image = loadImage(orReplaced(game / ("data/newland/land/overlaymaps/new_overlay." +
        std::to_string(region % regionCount) + "." + std::to_string(region / regionCount) + ".png")));
      while (image.width > 1024 && image.width == image.height) image = halve(image);
      if (image.width != 1024 || image.height != 1024) throw std::runtime_error("unexpected overlay size");
      overlayOrder.push_back(region);
      return overlays[region] = std::move(image);
    }

    uint32_t biomeAt(float x, float z) const {
      auto axis = [](float v) { return std::min(1023, std::max(0, int((v + 147456.f) / 288.f))); };
      const uint8_t* p = &biomes.rgba[(size_t(axis(z)) * 1024 + axis(x)) * 4];
      return uint32_t(p[0]) * 65536u + uint32_t(p[1]) * 256u + p[2];
    }

    // What the dust of a biome looks like on objects standing in it.
    uint32_t groundColour(float x, float z) const {
      const auto biome = biomeRecords.find(biomeAt(x, z));
      return biome == biomeRecords.end() ? 0u : uint32_t(int64_t(biome->second->number("ground colour", 0))) | 0xff000000u;
    }

    int biomeSet(uint32_t colour) {
      const auto it = biomeIndex.find(colour);
      if (it != biomeIndex.end()) return it->second;
      int index = -1;
      const auto rec = biomeRecords.find(colour);
      if (rec != biomeRecords.end()) {
        const Record& r = *rec->second;
        static constexpr const char* names[6] = { "base", "slope", "vertical", "grass", "dirt", "road" };
        static constexpr const char* tiles[6] = { "0", "1", "2", "grass", "dirt", "road" };
        auto b = std::make_shared<Biome>();
        for (int i = 0; i < 6; ++i) {
          b->layers[i] = resolve(r.text((std::string("texture ") + names[i]).c_str())).u8string();
          b->normals[i] = resolve(r.text((std::string("texture ") + names[i] + " normal").c_str())).u8string();
          b->scales[i] = { float(r.number((std::string("tiling X ") + tiles[i]).c_str(), 1)),
                           float(r.number((std::string("tiling Y ") + tiles[i]).c_str(), 1)) };
        }
        for (int i = 0; i < 2; ++i) {
          const std::string n = std::to_string(i + 1);
          b->slopeMin[i] = float(r.number(("slope min " + n).c_str(), 0) * .01);
          b->slopeMax[i] = float(r.number(("slope max " + n).c_str(), 0) * .01);
          b->slopeBlend[i] = float(r.number(("slope fade " + n).c_str(), 0) * .01);
        }
        const char* mult[4] = { "overlay mult vertical", "overlay mult grass", "overlay mult dirt", "overlay mult road" };
        for (int i = 0; i < 4; ++i) b->overlayMult[i] = float(r.number(mult[i], 1));
        const uint32_t ground = uint32_t(int64_t(r.number("ground colour", 0)));
        const double fade = r.number("fade distance", 0);
        b->fade = { ((ground >> 16) & 255) / 255.f, ((ground >> 8) & 255) / 255.f, (ground & 255) / 255.f, fade > 0 ? float(1. / fade) : 0.f };
        const double wave = r.number("distort wavelength", 0);
        b->warp = { wave > 0 ? float(1. / wave) : 0.f, float(r.number("distort amplitude", 0) * .01) };
        const double bright = r.number("brightness fix", 1);
        b->brightness = bright == 0 ? 1.f : float(bright);
        if (!b->layers[0].empty()) { index = int(biomeSets.size()); biomeSets.push_back(std::move(b)); }
      }
      return biomeIndex[colour] = index;
    }

    std::shared_ptr<const Mesh> mesh(const std::string& name) {
      const auto it = meshes.find(name);
      if (it != meshes.end()) return it->second;
      std::shared_ptr<const Mesh> result;
      const fs::path path = resolve(name);
      if (!path.empty()) {
        try { result = loadMesh(path); } catch (const std::exception&) {}
      }
      return meshes[name] = result;
    }

    // Whether every texture of these the record has can be loaded.
    std::unordered_map<std::string, bool> loadable;
    bool textures(const Record& r, std::initializer_list<const char*> names) {
      for (const char* name : names) {
        const fs::path path = resolve(r.text(name));
        if (path.empty()) continue;
        const auto known = loadable.try_emplace(path.u8string(), false);
        if (known.second) known.first->second = loadableTexture(path);
        if (!known.first->second) return false;
      }
      return true;
    }

    // False for objects the renderer leaves to the native capture. The same
    // rules as in model(), without loading anything but the mesh.
    std::unordered_map<const Record*, bool> drawable;
    bool drawnHere(const Record& r, int mode) {
      const auto known = drawable.find(&r);
      if (known != drawable.end()) return known->second;
      auto textured = [&](const char* name) { return !resolve(r.text(name)).empty(); };
      bool ok = false;
      if (const auto shape = mesh(r.text("mesh"))) {
        const bool coloured = !shape->colours.empty();
        ok = mode >= 0 && mode < int(Mode::Emissive);
        if (ok && mode != int(Mode::Terrain))
          ok = textured("texture map") && textures(r, { "texture map", "normal map" })
            && ((mode != int(Mode::Dual) && mode != int(Mode::DualTriplanar)) || !coloured || (textured("texture map 2") && textures(r, { "texture map 2", "normal map 2" })));
      }
      if (ok && !r.text("leaves mesh").empty()) ok = mesh(r.text("leaves mesh")) && textured("leaves texture") && textures(r, { "leaves texture", "leaves normal" });
      return drawable[&r] = ok;
    }

    std::shared_ptr<Coverage> coverage;
    bool coverageShared = false; // someone else may read it
    Coverage& editCoverage() {
      if (!coverage) {
        coverage = std::make_shared<Coverage>();
        coverage->scatter.assign(size_t(Coverage::cells) * Coverage::cells, 0);
        // A mesh counts only if every landmark that uses it is drawn here.
        std::map<uint64_t, bool> names;
        for (const auto& list : landmarks)
          for (const auto& mark : list) {
            const std::string name = fs::u8path(mark.record->text("mesh")).filename().u8string();
            const int mode = int(mark.record->number("texture mode", 0));
            const bool ok = drawnHere(*mark.record, mode) && mark.scale[0] * mark.scale[1] * mark.scale[2] > 0.f
              && (mode != int(Mode::Terrain) || biomeSet(biomeAt(mark.position[0], mark.position[2])) >= 0);
            const auto slot = names.try_emplace(Coverage::nameKey(name.data(), name.size()), true).first;
            slot->second = slot->second && ok;
          }
        for (const auto& entry : names) if (entry.second) coverage->landmarks.push_back(entry.first);
      } else if (coverageShared) coverage = std::make_shared<Coverage>(*coverage);
      coverageShared = false;
      return *coverage;
    }

    // Returns -1 for materials the renderer leaves to the native capture.
    int8_t placedClass = -1; // of the object being placed
    std::unordered_map<const Record*, uint32_t> kinds;
    int model(const Surface& s, int biome, int region, bool shared, uint32_t dust = 0) {
      const auto key = std::make_tuple(s.record, s.leaves, s.mode, biome, shared ? sharedRegion : region, dust);
      const auto it = modelIndex.find(key);
      if (it != modelIndex.end()) return it->second;
      int& slot = modelIndex[key];
      slot = -1;
      ++skippedModels;
      const Record& r = *s.record;
      auto text = [&](const char* main, const char* leaf) { return resolve(r.text(s.leaves ? leaf : main)).u8string(); };
      const auto shape = mesh(r.text(s.leaves ? "leaves mesh" : "mesh"));
      if (!shape) return -1;
      Model m;
      m.mesh = shape;
      m.name = s.leaves ? r.name + " (leaves)" : r.name;
      m.farClass = s.family == Features ? int8_t(-1) : placedClass;
      m.kind = kinds.emplace(s.record, uint32_t(kinds.size())).first->second;
      if (const auto& other = r.text(s.leaves ? "mesh" : "leaves mesh"); !other.empty())
        if (const auto rest = mesh(other); rest && shape->diameter > 0.f) m.whole = std::max(1.f, rest->diameter / shape->diameter);
      m.family = s.family;
      m.mode = Mode(s.leaves ? int(Mode::Foliage) : s.mode);
      m.dust = dust;
      if (s.mode < 0 || s.mode > 6) return -1;
      // The game only blends two texture sets on meshes with vertex colours.
      const bool coloured = !shape->colours.empty();
      if (m.mode == Mode::Emissive) return -1;
      if (m.mode == Mode::DualTriplanar && !coloured) m.mode = Mode::Triplanar;
      if (m.mode == Mode::Dual && !coloured) m.mode = Mode::Object;
      if (m.mode == Mode::Terrain) {
        if (biome < 0) return -1;
        m.biome = int16_t(biome); m.region = int16_t(region);
      } else {
        m.diffuse = text("texture map", "leaves texture");
        m.normal = text("normal map", "leaves normal");
        if (m.diffuse.empty() || !(s.leaves ? textures(r, { "leaves texture", "leaves normal" }) : textures(r, { "texture map", "normal map" }))) return -1;
        if (m.mode == Mode::Dual || m.mode == Mode::DualTriplanar) {
          if (!textures(r, { "texture map 2", "normal map 2" })) return -1;
          m.diffuse2 = resolve(r.text("texture map 2")).u8string();
          m.normal2 = resolve(r.text("normal map 2")).u8string();
          if (m.diffuse2.empty()) return -1;
        }
        m.twoSided = m.mode == Mode::Foliage;
        // Trunks of that type are cut out as well, but none of the game's has
        // a hole anywhere on its surface.
        int threshold = m.twoSided && (s.leaves || r.text("leaves mesh").empty()) ? int(r.number(s.leaves ? "leaves alpha threshold" : "alpha threshold", 80)) : 0;
        if (_stricmp(fs::u8path(r.text("mesh")).stem().u8string().c_str(), "DeadPineType") == 0) threshold = 128;
        if (threshold > 0 && !m.normal.empty()) {
          const auto known = transparency.find(m.normal);
          const bool clear = known != transparency.end() ? known->second
            : transparency[m.normal] = hasTransparency(fs::u8path(m.normal));
          if (clear) m.threshold = uint8_t(std::min(threshold, 255));
        }
        // Separate leaf draws have no specular multiplier in the game.
        m.gloss = s.leaves ? 0.f : float(std::clamp(r.number("specular mult", 0), 0., 10.));
        // Leaves get a material of their own that names only two textures and
        // a threshold, so their texture is never repeated.
        const double tx = s.leaves ? 1 : r.number("tile X", 1), ty = s.leaves ? 1 : r.number("tile Y", 1);
        if (tx != 0 && ty != 0) { m.tile[0] = float(tx); m.tile[1] = float(ty); }
      }
      --skippedModels;
      prepareOpacity(m);
      slot = int(models.size());
      models.push_back(std::make_shared<const Model>(std::move(m)));
      return slot;
    }

    static bool plant(const Record& r) {
      if (!r.text("leaves mesh").empty() || r.number("material type", 0) == int(Mode::Foliage)) return true;
      std::string path = r.text("mesh");
      std::transform(path.begin(), path.end(), path.begin(), [](char c) { return c == '\\' ? '/' : char(std::tolower(uint8_t(c))); });
      return path.find("/plants/") != std::string::npos || path.find("foliage/trees/") != std::string::npos;
    }

    struct Scatter {
      const Record* record;
      float x, y, z;
      double scale, yaw;
      bool align, upright;
      int visibility; // distance class of its layer
    };

    // One zone of the game's own scatter pass.
    struct Generator {
      Impl& world;
      int i, j;
      double x0, z0, tx, tz;
      const Image& paint;
      std::array<float, 129 * 129> h;
      std::vector<LiveTown> towns;
      std::vector<uint32_t> biomes;
      std::vector<Scatter> out;
      int visibility = 0;

      Generator(Impl& w, int zx, int zz) : world(w), i(zx), j(zz),
          x0(zoneCorner(zx)), z0(zoneCorner(zz)), tx(zoneCorner(zx / 8 * 8)), tz(zoneCorner(zz / 8 * 8)),
          paint(w.overlay(zz / 8 * regionCount + zx / 8)) {
        for (int b = 0; b < 129; ++b) for (int a = 0; a < 129; ++a)
          h[b * 129 + a] = float(w.height.at(i * 256 + a * 2, j * 256 + b * 2)) * float(9800. / 65535.);
        for (const auto& t : w.clearings)
          if (std::abs(t.x - x0 - 2304) <= 2304 + 9000 && std::abs(t.z - z0 - 2304) <= 2304 + 9000) towns.push_back(t);
        std::set<uint32_t> found;
        for (int b = 0; b < 16; ++b) for (int a = 0; a < 16; ++a) {
          const uint8_t* p = &w.biomes.rgba[(size_t(16 * j + b) * 1024 + 16 * i + a) * 4];
          found.insert(uint32_t(p[0]) * 65536u + uint32_t(p[1]) * 256u + p[2]);
        }
        for (uint32_t b : found) if (w.biomeRecords.count(b)) biomes.push_back(b);
      }
      float cell(int a, int b) const { return h[b * 129 + a]; }

      void terrain(float px, float pz, double& y, double& step) const {
        const double u = std::min(128., std::max(0., (double(px) - x0) / 36));
        const double v = std::min(128., std::max(0., (double(pz) - z0) / 36));
        int a = std::min(127, int(u)), b = std::min(127, int(v));
        const double f = u - a, g = v - b;
        y = (1 - g) * ((1 - f) * double(cell(a, b)) + f * double(cell(a + 1, b)))
          + g * ((1 - f) * double(cell(a, b + 1)) + f * double(cell(a + 1, b + 1)));
        a = int(u); b = int(v);
        step = std::max(std::abs(cell(a, b) - cell(std::max(a - 1, 0), b)),
                        std::abs(cell(a, b) - cell(a, std::min(b + 1, 128))));
      }
      static int pixel(float q) {
        return std::min(1023, std::max(0, int(q * float(1023. / 36864.) + .5f)));
      }
      uint8_t layer(int px, int pz, int channel) const { return paint.rgba[(size_t(pz) * 1024 + px) * 4 + channel]; }
      bool road(float px, float pz, float r) const {
        if (r <= 0) return false;
        const int a = pixel(px - r - float(tx)), b = pixel(px + r - float(tx));
        const int c = pixel(pz - r - float(tz)), d = pixel(pz + r - float(tz));
        if (layer((a + b) / 2, (c + d) / 2, 3)) return true;
        for (int k = a; k <= b; ++k) if (layer(k, c, 3) || layer(k, d, 3)) return true;
        for (int k = c; k <= d; ++k) if (layer(a, k, 3) || layer(b, k, 3)) return true;
        return false;
      }
      bool inTown(float px, float pz, const Record& object) const {
        double nearest = std::numeric_limits<double>::max();
        const LiveTown* town = nullptr;
        for (const auto& t : towns) {
          const double dx = double(px) - t.x, dz = double(pz) - t.z, d2 = dx * dx + dz * dz;
          if (d2 < nearest) { nearest = d2; town = &t; }
        }
        return town && nearest < double(town->radius) * town->radius
          && !(town->player && !object.list("building type").empty()); // resources of a player's base stay
      }
      static float packAxis(float value, double origin) {
        const float base = float(origin + double(int(std::floor((double(value) - origin) / 2304.))) * 2304.);
        const int code = int(65535.f * (value - base) / 2304.f);
        return base + float(code) / 65535.f * 2304.f;
      }
      static void cluster(const Record& t, Random& rng, int& count, float& radius) {
        const int lo = int(t.number("cluster num min", 3)), delta = int(t.number("cluster num max", 10)) - lo;
        uint32_t mask = 0;
        for (int d = delta; d > 0; d >>= 1) mask = (mask << 1) | 1u;
        int k = 0;
        if (delta >= 0) do k = int(rng.draw() & mask); while (k > delta);
        count = lo + k;
        radius = rng.uniform(t.number("cluster radius min", 200), t.number("cluster radius max", 400));
      }
      static std::array<float, 2> around(const std::array<float, 2>& centre, Random& rng, double lo, double hi, double margin) {
        const float dz = rng.uniform(-1, 1), dx = rng.uniform(-1, 1);
        const float radius = rng.uniform(lo, hi) + float(margin);
        const float inv = dx != 0 || dz != 0 ? 1.f / std::sqrt(dx * dx + dz * dz) : 0.f;
        return { centre[0] + (dx * inv) * radius, centre[1] + (dz * inv) * radius };
      }

      bool tryMesh(const Record& t, const std::array<float, 2>& pos, Random& rng, int depth) {
        const float x = pos[0], z = pos[1];
        double y, slope;
        terrain(x, z, y, slope);
        if (!(t.number("min slope", 0) <= slope && slope <= t.number("max slope", 10))) return false;
        if (!(x0 <= x && x <= x0 + zoneSize && z0 <= z && z <= z0 + zoneSize)) return true;
        if (!(t.number("min altitude", 0) <= y && y <= t.number("max altitude", 20000))) return false;
        if (t.number("floating", 0) != 0) y = std::max(100., y);
        auto limit = [&](const char* key) { return std::min(10., std::max(.01, t.number(key, 1) * 2)); };
        const float scale = rng.uniform(limit("min height"), limit("max height"));
        const double lo = t.number("vertical offset min", 0), hi = t.number("vertical offset max", 0);
        const float dy = lo == hi ? float(lo) : rng.uniform(lo, hi);
        const int yaw = int(rng.uniform(0, 360) / 360.f * 255.f);
        if (t.number("avoid towns", 1) != 0 && inTown(x, z, t)) {}
        else if (road(x, z, float(t.number("road avoidance", 10)) * scale)) {}
        else {
          const int code = int((scale - .01f) * 25.5f);
          out.push_back({ &t, packAxis(x, x0), float(y) + dy * scale, packAxis(z, z0),
            code * (10 / 255.) + .01, yaw * 360 / 255.,
            t.number("slope align", 1) != 0, t.number("keep upright", 1) != 0, visibility });
        }
        if (depth > 8) return true; // guard against a mod with circular clusters
        for (const auto& ref : t.list("meshes")) {
          const auto child = world.db.find(ref.target);
          if (child == world.db.end()) continue;
          int count; float radius;
          cluster(child->second, rng, count, radius);
          const double margin = t.number("child cluster radius", 0) + child->second.number("child cluster radius", 0);
          for (int n = 0; n < count; ++n)
            tryMesh(child->second, around(pos, rng, 0, radius, margin), rng, depth + 1);
        }
        return true;
      }

      void populate(const Record& layerRecord, uint32_t biome) {
        visibility = int(layerRecord.number("visibility range", 1));
        const int32_t bias = int32_t((noise(int64_t(x0), int64_t(z0)) / 1073741824. - 1.) * 16777215);
        Random rng { std::mt19937(uint32_t(std::strtoll(layerRecord.uid.c_str(), nullptr, 10) - bias)) };
        for (const auto& ref : layerRecord.list("meshes")) {
          const auto found = world.db.find(ref.target);
          if (found == world.db.end()) continue;
          const Record& t = found->second;
          const bool clustered = t.number("clustered", 0) != 0, grassOnly = t.number("limit to grass areas", 0) != 0;
          int remaining = 0, attempts = ref.value[0];
          std::array<float, 2> centre {}, p {};
          float radius = 0;
          while (attempts > 0) {
            --attempts;
            if (remaining) {
              p = around(centre, rng, 5, radius, 0);
              --remaining;
            } else {
              if (clustered) {
                int length;
                cluster(t, rng, length, radius);
                remaining = std::max(length - 1, 0);
              }
              bool found22 = false;
              for (int k = 0; k < (grassOnly ? 22 : 1) && !found22; ++k) {
                const float px = rng.uniform(x0, x0 + zoneSize), pz = rng.uniform(z0, z0 + zoneSize);
                centre = p = { px, pz };
                const int ix = pixel(p[0] - float(tx)), iz = pixel(p[1] - float(tz));
                found22 = !grassOnly || int(layer(ix, iz, 0)) + int(layer(ix, iz, 1)) > 149;
              }
              if (!found22) { remaining = 0; continue; }
            }
            if (biomes.size() > 1 && world.biomeAt(p[0], p[1]) != biome) {
              // The game charges the whole remaining cluster for this.
              if (clustered) attempts -= remaining + 1;
              remaining = 0;
            } else if (!tryMesh(t, p, rng, 0)) remaining = 0;
          }
        }
      }

      void generate() {
        for (uint32_t biome : biomes)
          for (const auto& ref : world.biomeRecords[biome]->list("foliage")) {
            const auto it = world.db.find(ref.target);
            if (it != world.db.end()) populate(it->second, biome);
          }
      }

      Matrix rotation(const Scatter& p) const {
        if (!p.upright && !p.align) {
          const float value = float(1 - noise(int64_t(std::floor(p.x)), int64_t(std::floor(p.z))) / 1073741824.);
          uint32_t step = uint32_t(int32_t(value * 1e6f));
          double axis[3];
          for (int k = 2; k >= 0; --k) {
            step = step * 214013u + 2531011u;
            axis[k] = double((step >> 16) & 32767) + 1e-9;
          }
          const double length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
          const double a = axis[0] / length, b = axis[1] / length, c = axis[2] / length;
          const Matrix skew { 0, -c, b, c, 0, -a, -b, a, 0 }, square = multiply(skew, skew);
          const double angle = 360 * double(value) * 3.14159265358979323846 / 180;
          Matrix m { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
          for (int k = 0; k < 9; ++k) m[k] += -std::sin(angle) * skew[k] + (1 - std::cos(angle)) * square[k];
          return m;
        }
        const double t = p.yaw * 3.14159265358979323846 / 180;
        const Matrix yaw { std::cos(t), 0, -std::sin(t), 0, 1, 0, std::sin(t), 0, std::cos(t) };
        if (!p.align) return yaw;
        const int a = std::min(127, int(std::floor((p.x - x0) / 36))), b = std::min(127, int(std::floor((p.z - z0) / 36)));
        const float dx = cell(a + 1, b + 1) - cell(a, b + 1), dz = cell(a, b + 1) - cell(a, b);
        const double length = std::sqrt(double(dx) * dx + 1296. + double(dz) * dz);
        const double nx = -dx / length, ny = 36. / length, nz = -dz / length, k = 1 / (1 + ny);
        return multiply(yaw, { 1 - nx * nx * k, -nx, -nx * nz * k, nx, ny, nz, -nx * nz * k, -nz, 1 - nz * nz * k });
      }
    };

    void place(Cell& cell, const std::array<float, FamilyCount>& minimum, const Record& record, Family family, int mode,
               const std::array<float, 12>& pose) {
      const bool leaves = !record.text("leaves mesh").empty();
      const bool terrain = mode == int(Mode::Terrain), shared = terrain && family != Features;
      int biome = -1, region = -1;
      uint32_t dust = 0;
      if (terrain) {
        biome = biomeSet(biomeAt(pose[9], pose[11]));
        const int rx = int(std::floor((pose[9] + 147456.f) / regionSize)), rz = int(std::floor((pose[11] + 147456.f) / regionSize));
        region = std::clamp(rz, 0, regionCount - 1) * regionCount + std::clamp(rx, 0, regionCount - 1);
        // Scattered rocks keep one region per session, as in the game. Zones
        // are built nearest first, so the first one is a good guess.
        if (shared) region = rockRegions.try_emplace({ &record, biome }, region).first->second;
      } else if (mode != int(Mode::Emissive) && (mode != int(Mode::Foliage) || family == Features))
        dust = groundColour(pose[9], pose[11]); // not on leaves and cards
      // All parts of an object share the largest scaled diagonal, so trunk
      // and leaves always appear together.
      auto extent = [&](const Mesh& m) {
        double d2 = 0;
        for (int row = 0; row < 3; ++row) {
          const double length2 = double(pose[row * 3]) * pose[row * 3] + double(pose[row * 3 + 1]) * pose[row * 3 + 1]
            + double(pose[row * 3 + 2]) * pose[row * 3 + 2];
          const double side = m.upper[row] - m.lower[row];
          d2 += length2 * side * side;
        }
        return float(std::sqrt(d2));
      };
      std::array<std::shared_ptr<const Mesh>, 2> shapes { mesh(record.text("mesh")), leaves ? mesh(record.text("leaves mesh")) : nullptr };
      float size = 0;
      for (const auto& s : shapes) if (s) size = std::max(size, extent(*s));
      if (!(size > 0) || size < minimum[family]) return;
      const double det = double(pose[0]) * (double(pose[4]) * pose[8] - double(pose[5]) * pose[7])
        - double(pose[1]) * (double(pose[3]) * pose[8] - double(pose[5]) * pose[6])
        + double(pose[2]) * (double(pose[3]) * pose[7] - double(pose[4]) * pose[6]);
      if (!(det > 1.e-9)) { ++mirrored; return; }
      for (int leaf = 0; leaf < 2; ++leaf) {
        if (!shapes[leaf]) continue;
        const int index = model({ &record, leaf != 0, mode, family }, leaf ? -1 : biome, leaf ? -1 : region, shared && !leaf, leaf ? 0u : dust);
        if (index >= 0) cell.items[family].push_back({ uint32_t(index), size, pose });
      }
    }

    // ---- Ground colours of scattered rocks ----
    // The game keeps one entity per rock record and biome, and its material
    // keeps the region map of the first place it was needed at. That depends on
    // where a session went, so it is read back from the game's own draws. A
    // page draw joins all rocks of one vertex format, distance class and
    // material, so its index count tells which rocks share its region.
    static constexpr float pageSize = 2304.f;
    using RockKey = std::pair<const Record*, int>; // record, biome
    using RockGroups = std::map<std::tuple<uint64_t, int, int>, std::vector<std::pair<RockKey, uint32_t>>>; // format, class, biome
    using RockPages = std::map<std::pair<int, int>, RockGroups>;
    std::map<RockKey, int> rockRegions;
    std::set<RockKey> rocksKnown; // confirmed by a draw
    std::unordered_map<int, RockPages> rockZones;
    std::deque<int> rockOrder;

    const RockPages& rockPages(int zone) {
      const auto it = rockZones.find(zone);
      if (it != rockZones.end()) return it->second;
      if (rockOrder.size() >= 64) { rockZones.erase(rockOrder.front()); rockOrder.pop_front(); }
      rockOrder.push_back(zone);
      RockPages& pages = rockZones[zone];
      Generator g(*this, zone % zoneCount, zone / zoneCount);
      g.generate();
      for (const auto& p : g.out) {
        if (int(p.record->number("material type", 0)) != int(Mode::Terrain)) continue;
        const auto shape = mesh(p.record->text("mesh"));
        if (!shape) continue;
        const RockKey key { p.record, biomeSet(biomeAt(p.x, p.z)) };
        auto& list = pages[{ int(std::floor(p.x / pageSize)), int(std::floor(p.z / pageSize)) }][{ shape->format, p.visibility, key.second }];
        auto e = std::find_if(list.begin(), list.end(), [&](const auto& o) { return o.first == key; });
        if (e == list.end()) e = list.insert(e, { key, 0 });
        for (uint32_t n : shape->sections) e->second += n;
      }
      return pages;
    }

    // The rocks that must be in a page draw of this many indices.
    std::vector<RockKey> rocksInDraw(int pageX, int pageZ, uint32_t indices, int region) {
      const int x = (pageX >> 1) + 32, z = (pageZ >> 1) + 32;
      if (x < 0 || z < 0 || x >= zoneCount || z >= zoneCount) return {};
      const auto& pages = rockPages(z * zoneCount + x);
      const auto page = pages.find({ pageX, pageZ });
      if (page == pages.end()) return {};
      for (const bool trust : { true, false }) {
        std::vector<RockKey> found;
        int solutions = 0;
        for (const auto& [kind, list] : page->second) {
          uint64_t total = 0, fixed = 0;
          std::vector<std::pair<RockKey, uint32_t>> open;
          std::vector<RockKey> sure;
          for (const auto& e : list) {
            total += e.second;
            if (!trust || !rocksKnown.count(e.first)) open.push_back(e);
            else if (rockRegions[e.first] == region) { fixed += e.second; sure.push_back(e.first); }
          }
          if (total < indices || fixed > indices) continue;
          if (open.size() > 16) {
            // Too many combinations. Only a draw of everything is certain.
            if (total != indices) return {};
            open.clear(); sure.clear();
            for (const auto& e : list) sure.push_back(e.first);
            fixed = total;
          }
          uint32_t always = ~0u;
          int hits = 0;
          for (uint32_t mask = 0; mask < 1u << open.size(); ++mask) {
            uint64_t sum = fixed;
            for (size_t i = 0; i < open.size(); ++i) if (mask >> i & 1) sum += open[i].second;
            if (sum == indices) { ++hits; always &= mask; }
          }
          if (!hits) continue;
          if (++solutions > 1) return {};
          found = std::move(sure);
          for (size_t i = 0; i < open.size(); ++i) if (always >> i & 1) found.push_back(open[i].first);
        }
        if (solutions) return found;
      }
      return {};
    }

    // Returns the models whose region was wrong, already replaced.
    std::vector<uint32_t> learn(const RockDraw& draw) {
      std::vector<uint32_t> changed;
      if (draw.region < 0 || draw.region >= regionCount * regionCount) return changed;
      for (const auto& key : rocksInDraw(draw.pageX, draw.pageZ, draw.indices, draw.region)) {
        rocksKnown.insert(key);
        const auto old = rockRegions.find(key);
        if (old != rockRegions.end() && old->second == draw.region) continue;
        rockRegions[key] = draw.region;
        const auto it = modelIndex.find(std::make_tuple(key.first, false, int(Mode::Terrain), key.second, sharedRegion, 0u));
        if (it == modelIndex.end() || it->second < 0) continue;
        auto next = std::make_shared<Model>(*models[it->second]);
        next->region = int16_t(draw.region);
        models[it->second] = std::move(next);
        changed.push_back(uint32_t(it->second));
      }
      return changed;
    }

    std::shared_ptr<Cell> build(int x, int z, const std::array<float, FamilyCount>& minimum) {
      auto cell = std::make_shared<Cell>();
      cell->x = x; cell->z = z;
      if (minimum[Vegetation] < kNever || minimum[Rocks] < kNever) {
        Generator g(*this, x, z);
        g.generate();
        auto& known = editCoverage().scatter;
        auto cellOf = [](float v) { return std::clamp(int(std::floor(v / Coverage::cellSize)) + Coverage::cells / 2, 0, Coverage::cells - 1); };
        for (int j = 0; j < 4; ++j) for (int i = 0; i < 4; ++i) known[size_t(z * 4 + j) * Coverage::cells + x * 4 + i] = 1;
        for (const auto& p : g.out) {
          const int mode = int(p.record->number("material type", 0));
          if (!drawnHere(*p.record, mode) || (mode == int(Mode::Terrain) && biomeSet(biomeAt(p.x, p.z)) < 0)) {
            known[size_t(cellOf(p.z)) * Coverage::cells + cellOf(p.x)] = 0;
            cell->nativeScatter = true;
          }
          const Family family = plant(*p.record) ? Vegetation : Rocks;
          if (minimum[family] == kNever) continue;
          const auto r = g.rotation(p);
          std::array<float, 12> pose;
          for (int k = 0; k < 9; ++k) pose[k] = float(r[k] * p.scale);
          pose[9] = p.x; pose[10] = p.y; pose[11] = p.z;
          placedClass = int8_t(p.visibility);
          place(*cell, minimum, *p.record, family, int(p.record->number("material type", 0)), pose);
        }
      }
      if (minimum[Features] < kNever)
        for (const auto& mark : landmarks[z * zoneCount + x]) {
          const auto r = quaternion(mark.rotation[0], mark.rotation[1], mark.rotation[2], mark.rotation[3]);
          std::array<float, 12> pose;
          for (int k = 0; k < 9; ++k) pose[k] = float(r[k] * mark.scale[k / 3]);
          std::copy_n(mark.position, 3, pose.data() + 9);
          const int mode = int(mark.record->number("texture mode", 0));
          // A missing file (stock Fractal Distiller) has no native draw either.
          if ((!drawnHere(*mark.record, mode) || (mode == int(Mode::Terrain) && biomeSet(biomeAt(pose[9], pose[11])) < 0))
              && !resolve(mark.record->text("mesh")).empty()) cell->nativeFeature = true;
          place(*cell, minimum, *mark.record, Features, mode, pose);
        }
      for (auto& list : cell->items)
        std::stable_sort(list.begin(), list.end(), [](const Placement& a, const Placement& b) { return a.size > b.size; });
      return cell;
    }

    // ---- Grass ----
    // The region map says how much grass grows where: red for the grass of a
    // whole biome, green for patches painted by hand. Like the game, this throws
    // random blades at each page of 1,152 units and keeps those the map, the
    // slope and the altitude allow. Up to the game's own reach every blade is
    // there, further out only the first quarter, sixteenth and so on of them,
    // larger.
    static constexpr float grassCell = 36.f, grassPage = 1152.f, grassStep = 384.f, grassFull = 3000.f;
    static constexpr int grassCells = 128, grassPageCells = 32, grassLevels = 5; // cells per zone and page
    static constexpr double grassTriangles = 1.6e6; // beyond the game's reach. For more than this levels change earlier
    // A level gives way to the next where its blades are this large on
    // screen, up to so many times that distance. The next one is there a little sooner.
    static constexpr float grassPixels = 3.f, grassRise = 1.25f, grassBand = 1.3f;
    static constexpr float grassEnough = .6f; // cover, see GrassZone::share
    static constexpr uint8_t grassClip = 153; // the game clips at 0.6
    struct GrassKind {
      const Record* record = nullptr;
      std::string sprite;
      int channel = 0, tint = -1;
      uint32_t seed = 0;
      float blades = 0.f; // on one fully grown cell
      float triangles = 0.f; // of those
      float size = 0.f;   // of a blade on average
      float opaque = 0.f, bare = 0.f; // part of the sprite, and what of its height has next to nothing, from the top
      float cover = 0.f;  // how often its blades cover the ground of a fully grown cell, seen from the side
      bool cross = false;
      float lowest = 0.f, highest = 0.f, steepest = 0.f;
    };
    struct GrassTint { std::vector<std::array<uint8_t, 3>> colour; }; // 128 x 128 places in a zone
    struct GrassZone {
      bool native = false;
      struct Layer {
        int kind;
        std::vector<uint8_t> paint;   // at the corners of the cells
        std::vector<uint8_t> allowed; // per cell
        std::array<float, 16> amount {}; // fully grown cells per page
        std::array<float, 16> distant {}; // the same for all levels but the first, see share
      };
      std::vector<Layer> layers;
      // Dense grass hides itself. This part of its blades is enough beyond
      // the finest level, per cell.
      std::vector<float> share;
    };
    struct GrassPatch {
      int model = -1; // none if no blade came up
      std::shared_ptr<const Transforms> place;
      uint64_t used = 0;
    };
    std::vector<GrassKind> grassKinds;
    std::map<std::pair<const Record*, int>, int> grassIndex;
    std::vector<GrassTint> grassTints;
    std::map<std::string, int> grassTintIndex;
    std::map<int, std::shared_ptr<const GrassZone>> grassZones;
    std::unordered_map<uint64_t, GrassPatch> grassPatches;
    std::unordered_map<uint64_t, uint64_t> grassShown; // when each patch was last wanted
    std::deque<std::pair<uint32_t, uint64_t>> spareModels; // and when they were given up
    std::vector<uint32_t> replacedModels; // since the last selection was published
    uint64_t grassTurn = 0;
    float grassCoarser = 0.f; // than grassPixels, for the triangles. 0 before the first selection
    bool grassPending = false; // not every patch was grown yet
    float grassX = kNever, grassZ = kNever;

    void sizeGrass(GrassKind& kind) const {
      kind.blades = float(std::max(0., kind.record->number("density", 0)) * .005 * grassDensity * grassCell * grassCell);
      if (kind.blades > 400.f) kind.blades = 0.f;
      kind.triangles = kind.blades * (kind.cross ? 4.f : 2.f);
      const auto middle = [&](const char* low, const char* high) { return .5f * (float(kind.record->number(low, 1)) * 9.f + float(kind.record->number(high, 1)) * 17.f); };
      kind.size = std::sqrt(std::max(middle("min width", "max width") * middle("min height", "max height"), 1.f));
      kind.cover = kind.blades * (kind.cross ? 2.f : 1.f) * kind.size * kind.size * kind.opaque / (grassCell * grassCell);
    }

    // A patch is seldom used again once left behind, so its place is reused.
    // Late enough that no selection still in use refers to it.
    int addGrassModel(Model&& m) { // ground tiles too
      auto made = std::make_shared<const Model>(std::move(m));
      if (!spareModels.empty() && spareModels.front().second + 64 < grassTurn) {
        const uint32_t index = spareModels.front().first;
        spareModels.pop_front();
        models[index] = std::move(made);
        replacedModels.push_back(index);
        return int(index);
      }
      models.push_back(std::move(made));
      return int(models.size()) - 1;
    }
    void dropGrass(uint64_t unusedFor) {
      for (auto it = grassPatches.begin(); it != grassPatches.end();) {
        if (it->second.used + unusedFor > grassTurn) { ++it; continue; }
        if (it->second.model >= 0) {
          models[it->second.model].reset();
          replacedModels.push_back(uint32_t(it->second.model));
          spareModels.push_back({ uint32_t(it->second.model), grassTurn });
        }
        it = grassPatches.erase(it);
      }
    }

    // The colour map is stretched over each zone and varies slowly.
    int grassTint(const std::string& path) {
      const auto known = grassTintIndex.find(path);
      if (known != grassTintIndex.end()) return known->second;
      int& slot = grassTintIndex[path];
      slot = -1;
      const fs::path file = resolve(path);
      if (file.empty()) return -1;
      Image image;
      try { image = loadImage(file); } catch (const std::exception&) { return -1; }
      GrassTint tint;
      tint.colour.resize(128 * 128);
      for (uint32_t i = 0; i < tint.colour.size(); ++i) {
        const uint32_t x0 = i % 128 * image.width / 128, x1 = std::max(x0 + 1, (i % 128 + 1) * image.width / 128);
        const uint32_t y0 = i / 128 * image.height / 128, y1 = std::max(y0 + 1, (i / 128 + 1) * image.height / 128);
        std::array<float, 3> sum {};
        for (uint32_t y = y0; y < y1; ++y) for (uint32_t x = x0; x < x1; ++x)
          for (int c = 0; c < 3; ++c) sum[c] += image.rgba[(size_t(y) * image.width + x) * 4 + c];
        for (int c = 0; c < 3; ++c) tint.colour[i][c] = uint8_t(std::clamp(sum[c] / float((x1 - x0) * (y1 - y0)) + .5f, 0.f, 255.f));
      }
      grassTints.push_back(std::move(tint));
      return slot = int(grassTints.size()) - 1;
    }

    // Returns -1 for grass the game cannot show either.
    int grassKind(const Record& record, int channel) {
      const auto key = std::make_pair(&record, channel);
      const auto known = grassIndex.find(key);
      if (known != grassIndex.end()) return known->second;
      int& slot = grassIndex[key];
      slot = -1;
      const fs::path sprite = resolve(record.text("grass sprite"));
      if (sprite.empty() || !loadableTexture(sprite)) return slot = -2;
      const Cutout shape = sprite.empty() ? Cutout { 0.f, 1.f } : cutoutOf(sprite, grassClip);
      if (!(shape.part > 0.f)) return -1;
      GrassKind kind;
      kind.record = &record;
      kind.sprite = sprite.u8string();
      kind.channel = channel;
      kind.seed = scramble(uint32_t(std::strtoll(record.uid.c_str(), nullptr, 10)) * 31u + uint32_t(channel));
      kind.cross = record.number("cross quads", 0) != 0;
      kind.opaque = shape.part;
      kind.bare = std::clamp(2.f * shape.depth - 1.f, 0.f, .9f);
      kind.lowest = float(record.number("min altitude", 0));
      kind.highest = float(record.number("max altitude", 20000));
      kind.steepest = float(record.number("max slope", 10));
      if (!record.text("color map").empty()) kind.tint = grassTint(record.text("color map"));
      sizeGrass(kind);
      grassKinds.push_back(std::move(kind));
      return slot = int(grassKinds.size()) - 1;
    }

    std::shared_ptr<const GrassZone> growGrass(int zone) {
      constexpr int side = grassCells;
      const int zx = zone % zoneCount, zz = zone / zoneCount;
      Generator g(*this, zx, zz);
      auto out = std::make_shared<GrassZone>();
      std::vector<uint32_t> cellBiome((side + 1) * (side + 1));
      for (int b = 0; b <= side; ++b) for (int a = 0; a <= side; ++a)
        cellBiome[b * (side + 1) + a] = biomeAt(float(g.x0 + (a + .5) * grassCell), float(g.z0 + (b + .5) * grassCell));
      // What the game compares with its slope limits, and the height.
      std::vector<float> steep(side * side), level(side * side);
      for (int b = 0; b < side; ++b) for (int a = 0; a < side; ++a) {
        steep[b * side + a] = std::max(std::abs(g.cell(a, b) - g.cell(std::max(a - 1, 0), b)), std::abs(g.cell(a, b) - g.cell(a, b + 1)));
        level[b * side + a] = (g.cell(a, b) + g.cell(a + 1, b) + g.cell(a, b + 1) + g.cell(a + 1, b + 1)) * .25f;
      }
      for (uint32_t biome : g.biomes)
        for (const auto& layerRef : biomeRecords[biome]->list("foliage")) {
          const Record* layer = find(layerRef.target);
          if (!layer) continue;
          for (const auto& ref : layer->list("grass")) {
            const Record* record = find(ref.target);
            const int index = record && record->kind == kGrass ? grassKind(*record, ref.value[0] != 0 ? 1 : 0) : -1;
            if (index == -2) out->native = true;
            if (index < 0) continue;
            const auto& kind = grassKinds[index];
            GrassZone::Layer made { index };
            made.paint.resize((side + 1) * (side + 1));
            made.allowed.resize(side * side);
            for (int b = 0; b <= side; ++b) for (int a = 0; a <= side; ++a) {
              const int px = zx % regionZones * side + a, pz = zz % regionZones * side + b;
              if (px > 1023 || pz > 1023 || (g.biomes.size() > 1 && cellBiome[b * (side + 1) + a] != biome)) continue;
              made.paint[b * (side + 1) + a] = g.layer(px, pz, kind.channel);
            }
            float total = 0.f;
            for (int b = 0; b < side; ++b) for (int a = 0; a < side; ++a) {
              const int i = b * side + a;
              if (steep[i] > kind.steepest || level[i] < kind.lowest || level[i] > kind.highest) continue;
              const uint8_t* p = &made.paint[b * (side + 1) + a];
              const float sum = float(int(p[0]) + p[1] + p[side + 1] + p[side + 2]) / 1020.f;
              if (!(sum > 0.f)) continue;
              made.allowed[i] = 1;
              made.amount[b / grassPageCells * 4 + a / grassPageCells] += sum;
              total += sum;
            }
            if (total > 0.f) out->layers.push_back(std::move(made));
          }
        }
      out->share.assign(side * side, 1.f);
      auto grownAt = [&](const GrassZone::Layer& layer, int i) {
        const uint8_t* p = &layer.paint[i / side * (side + 1) + i % side];
        return layer.allowed[i] ? float(int(p[0]) + p[1] + p[side + 1] + p[side + 2]) / 1020.f : 0.f;
      };
      for (int i = 0; i < side * side; ++i) {
        float cover = 0.f;
        for (const auto& layer : out->layers) cover += grownAt(layer, i) * grassKinds[layer.kind].cover;
        if (cover > grassEnough) out->share[i] = grassEnough / cover;
        for (auto& layer : out->layers) layer.distant[i / side / grassPageCells * 4 + i % side / grassPageCells] += grownAt(layer, i) * out->share[i];
      }
      return out;
    }

    // The blades of one or four pages, relative to the first corner.
    std::shared_ptr<Mesh> grassMesh(const GrassZone& grown, const GrassZone::Layer& layer, int zone, int a0, int b0, int cells, int level, float base) {
      const GrassKind& kind = grassKinds[layer.kind];
      const Record& r = *kind.record;
      const int zx = zone % zoneCount, zz = zone / zoneCount;
      auto shape = std::make_shared<Mesh>();
      shape->lower.fill(std::numeric_limits<float>::max());
      shape->upper.fill(-std::numeric_limits<float>::max());
      // x and z from the corner of the zone. The ground is known every 18 units.
      auto ground = [&](float x, float z) {
        const float u = x / 18.f, v = z / 18.f, fu = std::floor(u), fv = std::floor(v), f = u - fu, g = v - fv;
        const int m = zx * 256 + int(fu), n = zz * 256 + int(fv);
        return ((1 - g) * ((1 - f) * float(height.at(m, n)) + f * float(height.at(m + 1, n)))
          + g * ((1 - f) * float(height.at(m, n + 1)) + f * float(height.at(m + 1, n + 1)))) * float(9800. / 65535.) - base;
      };
      auto between = [&](const char* low, const char* high) {
        const float a = float(r.number(low, 1)) * 9.f;
        return std::array<float, 2> { a, float(r.number(high, 1)) * 17.f - a };
      };
      const float larger = std::ldexp(1.f, level);
      const auto wide = between("min width", "max width"), tall = between("min height", "max height");
      const float left = float(a0) * grassCell, front = float(b0) * grassCell;
      for (int pb = b0; pb < b0 + cells; pb += grassPageCells) for (int pa = a0; pa < a0 + cells; pa += grassPageCells) {
        if (!(layer.amount[pb / grassPageCells * 4 + pa / grassPageCells] > 0.f)) continue;
        uint32_t state = scramble(kind.seed ^ (uint32_t(zone) * 16u + uint32_t(pb / grassPageCells * 4 + pa / grassPageCells) + 1u) * 2654435761u);
        auto next = [&] { state += 0x9e3779b9u; return float(scramble(state) >> 8) * (1.f / 16777216.f); };
        const int tries = int(std::ldexp(kind.blades * float(grassPageCells * grassPageCells), -2 * level) + next());
        for (int i = 0; i < tries; ++i) {
          const float x = float(pa) * grassCell + next() * grassPage, z = float(pb) * grassCell + next() * grassPage;
          const float luck = next(), length = next(), turn = next() * 6.2831853f;
          const float u = x / grassCell, v = z / grassCell;
          const int a = std::min(int(u), grassCells - 1), b = std::min(int(v), grassCells - 1);
          if (!layer.allowed[b * grassCells + a]) continue;
          const uint8_t* p = &layer.paint[b * (grassCells + 1) + a];
          const float f = u - float(a), g = v - float(b);
          const float paint = (1 - g) * ((1 - f) * p[0] + f * p[1]) + g * ((1 - f) * p[grassCells + 1] + f * p[grassCells + 2]);
          if (luck * 255.f >= (level ? paint * grown.share[b * grassCells + a] : paint)) continue;
          uint32_t colour = 0xffffffffu;
          if (kind.tint >= 0) {
            const auto& map = grassTints[kind.tint].colour;
            const float s = std::clamp(x / zoneSize * 128.f - .5f, 0.f, 126.999f), t = std::clamp(z / zoneSize * 128.f - .5f, 0.f, 126.999f);
            const size_t at = size_t(t) * 128 + size_t(s);
            const float fs = s - std::floor(s), ft = t - std::floor(t);
            colour = 0xffu;
            for (int c = 0; c < 3; ++c)
              colour = colour << 8 | uint32_t((1 - ft) * ((1 - fs) * map[at][c] + fs * map[at + 1][c])
                + ft * ((1 - fs) * map[at + 128][c] + fs * map[at + 129][c]) + .5f);
          }
          const float half = (wide[0] + wide[1] * length) * .5f * larger, high = (tall[0] + tall[1] * length) * larger;
          for (int quad = 0; quad < (kind.cross ? 2 : 1); ++quad) {
            const float angle = turn + float(quad) * 1.5707963f, dx = std::cos(angle) * half, dz = std::sin(angle) * half;
            const uint32_t first = uint32_t(shape->vertices.size());
            for (int k = 0; k < 4; ++k) {
              const float side = k & 1 ? 1.f : -1.f, qx = x + side * dx, qz = z + side * dz;
              const Vertex vertex { { qx - left, ground(qx, qz) + (k < 2 ? high : 0.f), qz - front }, { 0.f, 1.f, 0.f }, { k & 1 ? 1.f : 0.f, k < 2 ? 0.f : 1.f } };
              for (int c = 0; c < 3; ++c) {
                shape->lower[c] = std::min(shape->lower[c], vertex.position[c]);
                shape->upper[c] = std::max(shape->upper[c], vertex.position[c]);
              }
              shape->vertices.push_back(vertex);
              shape->colours.push_back(colour);
            }
            for (uint32_t k : { 0u, 2u, 1u, 1u, 2u, 3u }) shape->indices.push_back(first + k);
          }
        }
      }
      if (shape->vertices.empty()) return nullptr;
      float d2 = 0.f;
      for (int c = 0; c < 3; ++c) d2 += (shape->upper[c] - shape->lower[c]) * (shape->upper[c] - shape->lower[c]);
      shape->diameter = std::sqrt(d2);
      return shape;
    }

    // Where this kind of grass gives way to the next level, which has a quarter of its
    // blades, each twice as large: they cover as much. That is where they are down to a
    // few pixels, and never within the game's reach. Where there is too much, the
    // change ends at that reach instead of starting there.
    float grassTurnsAt(const GrassKind& kind, int level, const View& view, float coarser) const {
      return std::ldexp(std::max(grassFull / std::min(coarser, grassBand), kind.size * view.focal / (grassPixels * coarser)), level);
    }

    // Raises the size at which levels change until the triangles are affordable.
    // In small steps, as every one moves all the borders between levels.
    void limitGrass(const View& view, const std::vector<std::pair<int, std::shared_ptr<const GrassZone>>>& zones) {
      struct Page { int kind; float distance, finest, others; }; // triangles, if all of its blades were there
      std::vector<Page> pages;
      for (const auto& zone : zones) for (const auto& layer : zone.second->layers) for (int p = 0; p < 16; ++p) {
        const float x = zoneCorner(zone.first % zoneCount) + (float(p % 4) + .5f) * grassPage, z = zoneCorner(zone.first / zoneCount) + (float(p / 4) + .5f) * grassPage;
        const float distance = std::hypot(x - grassX, z - grassZ);
        if (layer.amount[p] > 0.f && distance > grassFull && distance < view.range[Grass])
          pages.push_back({ layer.kind, distance, layer.amount[p] * grassKinds[layer.kind].triangles, layer.distant[p] * grassKinds[layer.kind].triangles });
      }
      auto cost = [&](float coarser) {
        double sum = 0;
        for (const Page& page : pages) for (int level = 0; level < grassLevels; ++level) {
          if (level && page.distance < grassTurnsAt(grassKinds[page.kind], level - 1, view, coarser)) break;
          if (level == grassLevels - 1 || page.distance < grassBand * grassTurnsAt(grassKinds[page.kind], level, view, coarser))
            sum += level ? std::ldexp(double(page.others), -2 * level) : double(page.finest);
        }
        return sum;
      };
      float wanted = 1.f;
      if (cost(1.f) > grassTriangles) {
        float low = 1.f, high = 32.f;
        for (int i = 0; i < 12; ++i) { const float middle = std::sqrt(low * high); (cost(middle) > grassTriangles * .9 ? low : high) = middle; }
        wanted = high;
      }
      const double now = grassCoarser > 0.f ? cost(grassCoarser) : 0.;
      if (!(grassCoarser > 0.f) || now > 2. * grassTriangles) { grassCoarser = wanted; return; }
      if (now <= grassTriangles && wanted > .8f * grassCoarser && (wanted > 1.f || grassCoarser == 1.f)) return;
      grassCoarser = std::clamp(wanted, grassCoarser / 1.04f, grassCoarser * 1.04f);
      grassPending |= grassCoarser != wanted;
    }

    void selectGrass(const View& view, Selection& out) {
      const float range = view.range[Grass];
      ++grassTurn;
      grassPending = false;
      if (!(range > 0.f)) { grassZones.clear(); dropGrass(0); grassCoarser = 0.f; return; }
      // Move in steps, so most movement changes nothing.
      const float step = view.slack > 0.f ? 0.f : grassStep;
      if (std::abs(view.x - grassX) > step || std::abs(view.z - grassZ) > step) { grassX = view.x; grassZ = view.z; }
      // A patch is there this much before its first blade shows, so that a new
      // selection changes nothing in sight.
      const float margin = std::max(view.slack, grassStep);
      // The game lets blades sink away in the last 13 % of its 3,000 units.
      const float end = range - std::max(.13f * range, std::min(.25f * range, range - grassFull));
      std::vector<std::pair<int, std::shared_ptr<const GrassZone>>> zones;
      for (int zone = 0; zone < zoneCount * zoneCount; ++zone) {
        const float nearest = zoneDistance(zone, grassX, grassZ);
        if (nearest >= range + 2.f * margin) {
          if (nearest > range + zoneSize) grassZones.erase(zone);
          continue;
        }
        auto& grown = grassZones[zone];
        if (!grown) grown = growGrass(zone);
        if (grown->native && nearest < 3000.f + margin) out.nativeGrass = true;
        if (!grown->layers.empty()) zones.push_back({ zone, grown });
      }
      limitGrass(view, zones);

      struct Want { float distance; int zone, layer, a, b, cells, level; bool last; Fade fade; };
      std::vector<Want> wanted;
      auto pageOf = [](int a, int b) { return b / grassPageCells * 4 + a / grassPageCells; };
      // Biomes sharing a kind have independent paint and fade histories.
      auto keyOf = [](int zone, int layer, int page, int level) { return uint64_t(zone) << 32 | uint64_t(layer) << 12 | uint64_t(page) << 3 | uint64_t(level); };
      constexpr uint64_t large = 1u << 7; // four pages in one
      for (const auto& zone : zones) for (int l = 0; l < int(zone.second->layers.size()); ++l) {
        const auto& layer = zone.second->layers[l];
        const auto& kind = grassKinds[layer.kind];
        for (int level = 0; level < grassLevels; ++level) {
          const float from = level ? grassTurnsAt(kind, level - 1, view, grassCoarser) : 0.f, to = grassTurnsAt(kind, level, view, grassCoarser);
          const bool last = level == grassLevels - 1 || to > .9f * range;
          for (int b = 0; b < grassCells; b += grassPageCells) for (int a = 0; a < grassCells; a += grassPageCells) {
            // Four pages in one mesh where that stays small. Does not depend on the
            // limit, which would replace all of them at once. The first two levels
            // are the same size where grass is dense: they change places so close to
            // the camera that a large patch would still be half in the ground.
            const int a4 = a / grassPageCells & ~1, b4 = b / grassPageCells & ~1;
            const auto& amount = level ? layer.distant : layer.amount;
            auto four = [&](const std::array<float, 16>& of) { return of[b4 * 4 + a4] + of[b4 * 4 + a4 + 1] + of[b4 * 4 + a4 + 4] + of[b4 * 4 + a4 + 5]; };
            const float together = four(amount);
            constexpr float most = 24000.f;
            const bool wide = std::ldexp(together * kind.triangles, -2 * level) < most
              && (level > 1 || four(layer.amount) * kind.triangles < most) && (level > 0 || grassTurnsAt(kind, 0, view, 1.f) > 5000.f);
            if (wide && (a4 * grassPageCells != a || b4 * grassPageCells != b)) continue; // part of the first
            const int cells = wide ? 2 * grassPageCells : grassPageCells;
            if (!((wide ? together : amount[pageOf(a, b)]) > 0.f)) continue;
            Fade fade;
            fade.half = .5f * float(cells) * grassCell;
            fade.x = zoneCorner(zone.first % zoneCount) + float(a) * grassCell + fade.half;
            fade.z = zoneCorner(zone.first / zoneCount) + float(b) * grassCell + fade.half;
            const float dx = fade.x - grassX, dz = fade.z - grassZ, distance = std::hypot(dx, dz);
            const float corner = fade.half * std::min((std::abs(dx) + std::abs(dz)) / std::max(distance, 1.f), 1.41421f); // see Fade::slope
            const uint64_t place = keyOf(zone.first, l, pageOf(a, b), level) | (wide ? large : 0);
            const auto before = grassShown.find(place);
            const float reach = corner + (before != grassShown.end() && before->second + 1 >= grassTurn ? 1.75f : 1.f) * margin;
            if (distance < from - reach || distance > (last ? range : grassBand * to) + reach) continue;
            grassShown[place] = grassTurn;
            fade.rise = { from, grassRise * from };
            fade.sink = { to, grassBand * to };
            fade.end = { end, range };
            wanted.push_back({ distance, zone.first, l, a, b, cells, level, last, fade });
          }
          if (last) break;
        }
      }
      for (auto it = grassShown.begin(); it != grassShown.end();) it = it->second == grassTurn ? std::next(it) : grassShown.erase(it);
      std::stable_sort(wanted.begin(), wanted.end(), [](const Want& a, const Want& b) { return a.distance < b.distance; });

      std::unordered_set<uint64_t> grown; // pages by level
      std::vector<std::pair<size_t, const Want*>> made; // and the batch of each
      const auto start = std::chrono::steady_clock::now();
      for (const auto& w : wanted) {
        const auto& zone = *grassZones[w.zone];
        const auto& layer = zone.layers[w.layer];
        const uint64_t place = keyOf(w.zone, w.layer, pageOf(w.a, w.b), w.level) | (w.cells > grassPageCells ? large : 0);
        auto found = grassPatches.find(place);
        if (found == grassPatches.end()) {
          if (std::chrono::steady_clock::now() - start > std::chrono::milliseconds(60)) { grassPending = true; continue; }
          const float x = zoneCorner(w.zone % zoneCount) + float(w.a) * grassCell, z = zoneCorner(w.zone / zoneCount) + float(w.b) * grassCell;
          const int middle = (w.cells / 2) * 2;
          const float y = float(height.at(w.zone % zoneCount * 256 + w.a * 2 + middle, w.zone / zoneCount * 256 + w.b * 2 + middle)) * float(9800. / 65535.);
          GrassPatch patch;
          if (auto shape = grassMesh(zone, layer, w.zone, w.a, w.b, w.cells, w.level, y)) {
            Model m;
            m.mesh = std::move(shape);
            m.family = Grass;
            m.mode = Mode::Foliage;
            m.twoSided = true;
            m.threshold = grassClip;
            m.level = int8_t(w.level);
            m.diffuse = grassKinds[layer.kind].sprite;
            prepareOpacity(m);
            patch.model = addGrassModel(std::move(m));
            Matrix4 t;
            t[3] = Vector4(x, y, z, 1.f);
            patch.place = std::make_shared<const Transforms>(Transforms { t });
          }
          found = grassPatches.emplace(place, std::move(patch)).first;
        }
        found->second.used = grassTurn;
        for (int pb = w.b; pb < w.b + w.cells; pb += grassPageCells) for (int pa = w.a; pa < w.a + w.cells; pa += grassPageCells)
          grown.insert(keyOf(w.zone, w.layer, pageOf(pa, pb), w.level));
        if (found->second.model < 0) continue;
        ++out.parts[Grass];
        made.push_back({ out.batches.size(), &w });
        out.batches.push_back({ uint32_t(found->second.model), found->second.place, w.fade });
        const Record& record = *grassKinds[layer.kind].record;
        const float low = float(record.number("min height", 1)) * 9.f, high = float(record.number("max height", 1)) * 17.f; // as in grassMesh
        auto& batchFade = out.batches.back().fade;
        batchFade.tall = std::ldexp(std::max(low, high), w.level);
        batchFade.low = std::min(low, high) / std::max(std::max(low, high), .001f);
        batchFade.bare = grassKinds[layer.kind].bare;
      }
      // Blades only make room for a level that is there. If the camera is ahead
      // of the selection, they stay up rather than leave a hole.
      for (const auto& [batch, w] : made) {
        const auto& layer = grassZones[w->zone]->layers[w->layer];
        bool finer = w->level > 0, coarser = !w->last;
        for (int pb = w->b; pb < w->b + w->cells; pb += grassPageCells) for (int pa = w->a; pa < w->a + w->cells; pa += grassPageCells) {
          const int page = pageOf(pa, pb);
          if (!(layer.amount[page] > 0.f)) continue;
          finer = finer && grown.count(keyOf(w->zone, w->layer, page, w->level - 1));
          coarser = coarser && grown.count(keyOf(w->zone, w->layer, page, w->level + 1));
        }
        auto& fade = out.batches[batch].fade;
        if (!finer) fade.rise = { -2.f, -1.f };
        if (!coarser) fade.sink = { Fade::never, 2.f * Fade::never };
      }
      out.grassCoarser = grassCoarser;
      out.grassPending = grassPending;
      dropGrass(16);
    }
    static uint32_t scramble(uint32_t v) {
      v ^= v >> 16; v *= 0x7feb352du; v ^= v >> 15; v *= 0x846ca68bu;
      return v ^ (v >> 16);
    }

    // ---- Ground ----
    // The game's own ground: tiles of 65 x 65 points taken straight from the
    // height map. Each level doubles the distance between points, from 18 units.
    // From level 3 up a tile keeps its size and loses points instead, because no
    // tile may span more than one entry of the game's list of blended biomes.
    static constexpr int groundLevels = 7, groundSide = 256, groundRoots = 32; // tiles of level 0, and roots
    static constexpr float groundTile = 1152.f;
    // Pixels of error the game accepts near the camera, far from it, and where
    // the change starts, from its three terrain settings.
    float groundNear = 5.f, groundFar = 35.f, groundChange = 7500.f;
    static constexpr float groundFine = 12000.f; // full tint and layer maps up to here
    static constexpr float heightUnit = float(9800. / 65535.);
    static int groundSpan(int level) { return 1 << std::min(level, 3); }
    struct Blend { std::array<uint32_t, 5> biomes; std::vector<uint8_t> tree; };
    std::vector<Blend> blends;
    std::string blendCopy;

    // Up to five biomes for each 9,216 units, and which of them occur in every
    // part of it down to 288 units, as a quadtree in Morton order.
    void loadBlends(const fs::path& land) {
      const Bytes data = readFile(land / "blendinfo.dat");
      Reader r { data, 0 };
      if (data.size() < 16 || std::memcmp(data.data(), "KBI1", 4)) throw std::runtime_error("unexpected blend list");
      r.skip(4);
      if (r.get<uint32_t>() != groundRoots || r.get<uint32_t>() != 32) throw std::runtime_error("unexpected blend list size");
      std::vector<Blend> made(size_t(groundRoots) * groundRoots);
      for (auto& b : made) b.biomes = r.get<std::array<uint32_t, 5>>();
      const uint32_t size = r.get<uint32_t>();
      if (size != 2048) throw std::runtime_error("unexpected blend tree");
      for (auto& b : made) {
        b.tree.push_back(r.get<uint8_t>());
        if ((b.tree[0] & 0xe0) == 0x20) continue; // one biome everywhere
        for (uint32_t i = 1; i < size; ++i) b.tree.push_back(r.get<uint8_t>());
      }
      const fs::path source = land / "blendmap.png";
      std::error_code ec;
      fs::create_directories(cache, ec);
      const fs::path copy = cache / ("blend-" + mapKey(source) + ".dds");
      if (!fs::is_regular_file(copy, ec)) {
        Image image = loadImage(source);
        if (image.width != 1024 || image.height != 1024) throw std::runtime_error("unexpected blend map size");
        writeDds(copy, std::move(image), 1024);
      }
      blendCopy = copy.u8string();
      blends = std::move(made);
    }

    struct GroundRoot { std::array<float, 16> one {}; std::array<float, 4> two {}; std::array<float, 4> rest {}; float low = 0.f, high = 0.f; };
    std::unordered_map<int, GroundRoot> groundRootsKnown;
    float heightAt(int x, int z) const {
      return float(height.at(uint32_t(std::clamp(x, 0, 16384)), uint32_t(std::clamp(z, 0, 16384)))) * heightUnit;
    }
    // Largest height difference between each level and the next finer ones.
    const GroundRoot& groundRoot(int rx, int rz) {
      const auto it = groundRootsKnown.find(rz * groundRoots + rx);
      if (it != groundRootsKnown.end()) return it->second;
      GroundRoot root;
      const uint32_t x0 = uint32_t(rx) * 512, z0 = uint32_t(rz) * 512;
      auto at = [&](int x, int z) { return int(height.at(x0 + uint32_t(x), z0 + uint32_t(z))); };
      std::array<int, 16> one {}; std::array<int, 4> two {}, rest {};
      int low = 65535, high = 0;
      for (int level = 1; level < groundLevels; ++level) {
        const int step = 1 << level, half = step / 2;
        for (int z = 0; z < 512; z += step) for (int x = 0; x < 512; x += step) {
          const int a = at(x, z), b = at(x + step, z), c = at(x, z + step);
          const int worst = std::max({ std::abs(2 * at(x + half, z) - a - b), std::abs(2 * at(x, z + half) - a - c), std::abs(2 * at(x + half, z + half) - b - c) });
          int& slot = level == 1 ? one[(z >> 7) * 4 + (x >> 7)] : level == 2 ? two[(z >> 8) * 2 + (x >> 8)] : rest[level - 3];
          slot = std::max(slot, worst);
          low = std::min(low, a); high = std::max(high, a);
        }
      }
      for (int i = 0; i < 16; ++i) two[(i >> 3) * 2 + (i & 3) / 2] = std::max(two[(i >> 3) * 2 + (i & 3) / 2], one[i]);
      for (int v : two) rest[0] = std::max(rest[0], v);
      for (int i = 1; i < 4; ++i) rest[i] = std::max(rest[i], rest[i - 1]);
      for (int i = 0; i < 16; ++i) root.one[i] = float(one[i]) * .5f * heightUnit;
      for (int i = 0; i < 4; ++i) { root.two[i] = float(two[i]) * .5f * heightUnit; root.rest[i] = float(rest[i]) * .5f * heightUnit; }
      root.low = float(low) * heightUnit; root.high = float(high) * heightUnit;
      return groundRootsKnown.emplace(rz * groundRoots + rx, root).first->second;
    }

    // Borders marked as coarse leave out every second point, like the tile next
    // to them, so there are no cracks between levels.
    std::shared_ptr<Mesh> groundMesh(int level, int span, int tx, int tz, int coarse) const {
      const int step = 1 << level, cells = 64 * span / step, side = cells + 1;
      const int x0 = tx * 64, z0 = tz * 64;
      const float spacing = 18.f * float(step);
      const float u0 = float(tx % 32) * groundTile + 18.f, v0 = float(tz % 32) * groundTile + 18.f;
      auto shape = std::make_shared<Mesh>();
      shape->vertices.resize(size_t(side) * side);
      float low = 1e9f, high = -1e9f;
      for (int j = 0; j < side; ++j) for (int i = 0; i < side; ++i) {
        Vertex& v = shape->vertices[size_t(j) * side + i];
        const int x = x0 + i * step, z = z0 + j * step;
        const float h = heightAt(x, z);
        const bool edge = (i == 0 && (coarse & 1)) || (i == cells && (coarse & 2)) || (j == 0 && (coarse & 4)) || (j == cells && (coarse & 8));
        // The game's normal: the sum over the six triangles around a point.
        const int d = edge ? 2 * step : step;
        const float n0 = heightAt(x, z - d) - h, n1 = heightAt(x + d, z - d) - h, n2 = heightAt(x + d, z) - h;
        const float n3 = heightAt(x, z + d) - h, n4 = heightAt(x - d, z + d) - h, n5 = heightAt(x - d, z) - h;
        float n[3] = { n0 - n1 - 2 * n2 - n3 + n4 + 2 * n5, 6.f * 18.f * float(d), 2 * n0 + n1 - n2 - 2 * n3 - n4 + n5 };
        const float scale = 1.f / std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        v.position[0] = float(i) * spacing; v.position[1] = h; v.position[2] = float(j) * spacing;
        for (int c = 0; c < 3; ++c) v.normal[c] = n[c] * scale;
        v.uv[0] = (u0 + v.position[0]) / 36900.f; v.uv[1] = (v0 + v.position[2]) / 36900.f;
        low = std::min(low, h); high = std::max(high, h);
      }
      auto point = [&](int i, int j) {
        if (((i == 0 && (coarse & 1)) || (i == cells && (coarse & 2))) && (j & 1)) --j;
        if (((j == 0 && (coarse & 4)) || (j == cells && (coarse & 8))) && (i & 1)) --i;
        return uint32_t(j * side + i);
      };
      shape->indices.reserve(size_t(cells) * cells * 6);
      auto add = [&](uint32_t a, uint32_t b, uint32_t c) {
        if (a == b || b == c || a == c) return;
        for (uint32_t k : { a, b, c }) shape->indices.push_back(k);
      };
      for (int j = 0; j < cells; ++j) for (int i = 0; i < cells; ++i) {
        const uint32_t a = point(i, j), b = point(i + 1, j), c = point(i, j + 1), d = point(i + 1, j + 1);
        add(a, c, b);
        add(b, c, d);
      }
      shape->lower = { 0.f, low, 0.f };
      shape->upper = { groundTile * float(span), high, groundTile * float(span) };
      shape->diameter = std::sqrt(2.f * shape->upper[0] * shape->upper[0] + (high - low) * (high - low));
      return shape;
    }

    struct GroundPatch { int model = -1; std::shared_ptr<const Transforms> place; uint64_t used = 0; };
    std::unordered_map<uint64_t, GroundPatch> groundPatches;
    std::vector<int8_t> groundBefore; // level of each small tile in the last selection
    std::array<uint8_t, regionCount * regionCount> groundMaps {}; // 1 reduced, 2 full
    std::map<int, World::RegionMaps> newMaps; // not published yet
    bool groundPending = false;

    // The biomes of one tile, the one with the remaining weight first.
    uint8_t groundSlots(int span, int tx, int tz) const {
      const Blend& blend = blends[size_t(tz / 8) * groundRoots + tx / 8];
      uint32_t index = 1024;
      for (int bit = 0; bit < 3; ++bit) index |= uint32_t(tx >> bit & 1) << (2 * bit + 4) | uint32_t(tz >> bit & 1) << (2 * bit + 5);
      while (span > 1) { index >>= 2; span >>= 1; }
      return blend.tree.size() == 1 ? blend.tree[0] : blend.tree[index >> 4];
    }
    bool groundBiomes(int span, int tx, int tz, Model& m) {
      const Blend& blend = blends[size_t(tz / 8) * groundRoots + tx / 8];
      const uint8_t used = groundSlots(span, tx, tz);
      int count = 0;
      for (int slot = 4; slot >= 0 && count < 4; --slot) {
        if (!(used >> slot & 1) || !blend.biomes[slot]) continue;
        const int set = biomeSet(blend.biomes[slot]);
        if (set < 0) continue;
        if (!count++) m.biome = int16_t(set);
        else { m.neighbours[count - 2] = int16_t(set); m.channels |= uint8_t(1u << slot); }
      }
      return count != 0;
    }

    void dropGround(uint64_t unusedFor) {
      for (auto it = groundPatches.begin(); it != groundPatches.end();) {
        if (it->second.used + unusedFor > grassTurn) { ++it; continue; }
        if (it->second.model >= 0) {
          models[it->second.model].reset();
          replacedModels.push_back(uint32_t(it->second.model));
          spareModels.push_back({ uint32_t(it->second.model), grassTurn });
        }
        it = groundPatches.erase(it);
      }
    }

    // The ground of the last selection, as it is drawn, see Skyline.
    std::vector<int8_t> skylineLevels;
    std::shared_ptr<Skyline> skylineKnown;
    std::shared_ptr<const Skyline> skylineOf(const std::vector<int8_t>& levels) {
      constexpr int perTile = Skyline::side / groundSide, samples = 16384 / Skyline::side;
      static_assert(perTile * Skyline::cell == groundTile);
      if (skylineKnown && skylineLevels == levels) return skylineKnown;
      auto made = skylineKnown ? std::make_shared<Skyline>(*skylineKnown) : std::make_shared<Skyline>();
      if (made->lowest.empty()) made->lowest.assign(size_t(Skyline::side) * Skyline::side, Skyline::unknown);
      skylineLevels.resize(levels.size(), -1);
      const auto levelIn = [](const std::vector<int8_t>& of, int x, int z) { return x < 0 || z < 0 || x >= groundSide || z >= groundSide ? -1 : int(of[size_t(z) * groundSide + x]); };
      for (int tz = 0; tz < groundSide; ++tz) for (int tx = 0; tx < groundSide; ++tx) {
        const int level = levelIn(levels, tx, tz);
        // Its own level, and to which sides it meets a coarser one.
        const auto kind = [&](const std::vector<int8_t>& of) {
          const int own = levelIn(of, tx, tz);
          return std::array<int, 3> { own, int(levelIn(of, tx - 1, tz) > own) | int(levelIn(of, tx + 1, tz) > own) << 1, int(levelIn(of, tx, tz - 1) > own) | int(levelIn(of, tx, tz + 1) > own) << 1 };
        };
        const auto now = kind(levels);
        if (kind(skylineLevels) == now) continue;
        for (int j = tz * perTile; j < (tz + 1) * perTile; ++j) for (int i = tx * perTile; i < (tx + 1) * perTile; ++i) {
          float low = Skyline::unknown;
          if (level >= 0) {
            // Every point of the triangles over this cell. Along a coarser tile
            // every second one is left out, so there one more to each side.
            const int step = 1 << level, a = i - tx * perTile, b = j - tz * perTile;
            const int alongZ = ((now[1] & 1) && a == 0) || ((now[1] & 2) && a == perTile - 1) ? step : 0;
            const int alongX = ((now[2] & 1) && b == 0) || ((now[2] & 2) && b == perTile - 1) ? step : 0;
            const int x0 = i * samples / step * step - alongX, x1 = ((i + 1) * samples + step - 1) / step * step + alongX;
            const int z0 = j * samples / step * step - alongZ, z1 = ((j + 1) * samples + step - 1) / step * step + alongZ;
            low = kNever;
            for (int z = z0; z <= z1; z += step) for (int x = x0; x <= x1; x += step) low = std::min(low, heightAt(x, z));
          }
          made->lowest[size_t(j) * Skyline::side + i] = low;
        }
      }
      skylineLevels = levels;
      made->finish();
      return skylineKnown = std::move(made);
    }

    // After selectGrass, which counts the turns for both.
    void selectGround(const View& view, Selection& out) {
      groundPending = false;
      const float range = view.range[Ground];
      if (!(range > 0.f) || blends.empty()) { dropGround(0); groundBefore.clear(); return; }
      std::vector<int8_t> levels(size_t(groundSide) * groundSide, -1);
      struct Tile { int level, x, z, span; };
      std::vector<Tile> tiles;
      const float half = 147456.f;
      auto distance = [&](int x, int z, int span, float low, float high) {
        const float x0 = float(x) * groundTile - half, z0 = float(z) * groundTile - half, size = float(span) * groundTile;
        const float dx = std::max({ x0 - view.x, view.x - x0 - size, 0.f }), dz = std::max({ z0 - view.z, view.z - z0 - size, 0.f });
        const float dy = std::max({ low - view.y, view.y - high, 0.f });
        return std::sqrt(dx * dx + dy * dy + dz * dz);
      };
      auto put = [&](int level, int x, int z) {
        for (int j = 0; j < groundSpan(level); ++j) for (int i = 0; i < groundSpan(level); ++i) levels[size_t(z + j) * groundSide + x + i] = int8_t(level);
      };
      const float pixels = std::max(view.height, 480.f);
      auto accepted = [&](float apart) {
        const float ratio = std::min(1.f, groundNear / groundFar), t = std::clamp((apart - groundChange) / groundChange, 0.f, 1.f);
        return groundNear / (t * ratio + 1.f - t);
      };
      for (int rz = 0; rz < groundRoots; ++rz) for (int rx = 0; rx < groundRoots; ++rx) {
        if (distance(rx * 8, rz * 8, 8, 0.f, 9800.f) >= range && distance(rx * 8, rz * 8, 8, view.y, view.y) >= range) continue;
        const GroundRoot& root = groundRoot(rx, rz);
        // Coarser needs a little more room than staying, so nothing flips back and forth.
        auto enough = [&](int level, int x, int z) {
          if (level == 0) return true;
          const float error = level == 1 ? root.one[(z & 7) / 2 * 4 + (x & 7) / 2] : level == 2 ? root.two[(z & 7) / 4 * 2 + (x & 7) / 4] : root.rest[level - 3];
          const int before = groundBefore.empty() ? level : groundBefore[size_t(z) * groundSide + x];
          const float apart = std::max(distance(x, z, groundSpan(level), root.low, root.high) - view.slack, 1.f) / view.shape;
          const float allowed = accepted(apart) * (before >= 0 && before < level ? .8f : 1.f);
          return std::max(error, 1.8f * float(1 << level)) * pixels <= allowed * apart;
        };
        int level = groundLevels - 1;
        while (level >= 3 && !enough(level, rx * 8, rz * 8)) --level;
        if (level >= 3) { put(level, rx * 8, rz * 8); continue; }
        for (int q = 0; q < 4; ++q) {
          const int x = rx * 8 + (q & 1) * 4, z = rz * 8 + (q >> 1) * 4;
          if (enough(2, x, z)) { put(2, x, z); continue; }
          for (int p = 0; p < 4; ++p) {
            const int a = x + (p & 1) * 2, b = z + (p >> 1) * 2;
            put(enough(1, a, b) ? 1 : 0, a, b);
            if (levels[size_t(b) * groundSide + a] == 0) for (int c = 1; c < 4; ++c) put(0, a + (c & 1), b + (c >> 1));
          }
        }
      }
      // Neighbours differ by one level at most.
      auto levelAt = [&](int x, int z) { return x < 0 || z < 0 || x >= groundSide || z >= groundSide ? -1 : int(levels[size_t(z) * groundSide + x]); };
      auto each = [&](auto&& visit) {
        for (int z = 0; z < groundSide; ++z) for (int x = 0; x < groundSide; ++x) {
          const int level = levelAt(x, z), span = level < 0 ? 1 : groundSpan(level);
          if (level >= 0 && !(x % span) && !(z % span)) visit(level, x, z, span);
        }
      };
      for (bool again = true; again;) {
        again = false;
        each([&](int level, int x, int z, int span) {
          int finest = level;
          for (int k = 0; k < span; ++k)
            for (int near_ : { levelAt(x - 1, z + k), levelAt(x + span, z + k), levelAt(x + k, z - 1), levelAt(x + k, z + span) })
              if (near_ >= 0) finest = std::min(finest, near_);
          if (finest >= level - 1) return;
          again = true;
          const int next = level - 1, part = groundSpan(next);
          for (int j = 0; j < span; j += part) for (int i = 0; i < span; i += part) put(next, x + i, z + j);
        });
      }
      // Four equal tiles become one, if it does not need more than four biomes.
      each([&](int level, int x, int z, int span) {
        if (level < 3) {
          const int a = x & ~(2 * span - 1), b = z & ~(2 * span - 1);
          const uint8_t used = groundSlots(2 * span, a, b) & 31;
          int count = 0;
          for (int slot = 0; slot < 5; ++slot) count += used >> slot & 1;
          if (count <= 4 && levelAt(a, b) == level && levelAt(a + span, b) == level && levelAt(a, b + span) == level && levelAt(a + span, b + span) == level) {
            if (a == x && b == z) tiles.push_back({ level, x, z, 2 * span });
            return;
          }
        }
        tiles.push_back({ level, x, z, span });
      });
      auto away = [&](const Tile& t) { return distance(t.x, t.z, t.span, view.y, view.y); };
      std::stable_sort(tiles.begin(), tiles.end(), [&](const Tile& a, const Tile& b) { return away(a) < away(b); });
      groundBefore = levels;
      std::vector<int8_t> drawn = levels;
      auto absent = [&](const Tile& t) {
        for (int j = 0; j < t.span; ++j) for (int i = 0; i < t.span; ++i) drawn[size_t(t.z + j) * groundSide + t.x + i] = -1;
      };

      const auto start = std::chrono::steady_clock::now();
      std::vector<Batch> batches;
      float missing = kNever;
      auto place = [&](int x, int z) {
        Matrix4 t;
        t[3] = Vector4(float(x) * groundTile - half, 0.f, float(z) * groundTile - half, 1.f);
        return std::make_shared<const Transforms>(Transforms { t });
      };
      // Coarse tiles hold few triangles, so those that look alike share a mesh.
      struct Piece { Tile tile; int coarse; };
      struct Group { Model look; std::vector<Piece> pieces; float apart = 0.f; };
      std::map<std::tuple<int, bool, int, int, int, int, int>, Group> groups;
      for (const auto& t : tiles) {
        const int span = t.span;
        const int region = t.z / 32 * regionCount + t.x / 32;
        const float apart = away(t);
        const bool fine = apart - view.slack < groundFine * view.shape;
        const uint8_t need = fine ? 2 : 1;
        if (!(groundMaps[region] & need)) {
          // Written once per region and installation, then read from the cache.
          if (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(300)) {
            auto& made = newMaps[region];
            if (fine) fineMaps(region, made); else { const auto reduced = maps(region); made.colour = reduced.colour; made.overlay = reduced.overlay; }
            groundMaps[region] |= need;
          } else { groundPending = true; missing = std::min(missing, apart); absent(t); continue; }
        }
        int coarse = 0;
        if (levelAt(t.x - 1, t.z) > t.level) coarse |= 1;
        if (levelAt(t.x + span, t.z) > t.level) coarse |= 2;
        if (levelAt(t.x, t.z - 1) > t.level) coarse |= 4;
        if (levelAt(t.x, t.z + span) > t.level) coarse |= 8;
        if (t.level >= 4) {
          Model m;
          if (!groundBiomes(span, t.x, t.z, m)) { missing = std::min(missing, apart); absent(t); continue; }
          auto& group = groups[{ region, fine, m.biome, m.neighbours[0], m.neighbours[1], m.neighbours[2], m.channels }];
          if (group.pieces.empty()) { group.look = std::move(m); group.apart = apart; }
          group.pieces.push_back({ t, coarse });
          continue;
        }
        const uint64_t key = uint64_t(span) << 36 | uint64_t(t.level) << 32 | uint64_t(fine) << 28 | uint64_t(coarse) << 24 | uint64_t(t.z) << 8 | uint64_t(t.x);
        auto found = groundPatches.find(key);
        if (found == groundPatches.end()) {
          Model m;
          GroundPatch made;
          if (groundBiomes(span, t.x, t.z, m)) {
            m.mesh = groundMesh(t.level, span, t.x, t.z, coarse);
            m.family = Ground;
            m.mode = Mode::Ground;
            m.region = int16_t(region);
            m.fineMaps = fine;
            made.model = addGrassModel(std::move(m));
            made.place = place(t.x, t.z);
          }
          found = groundPatches.emplace(key, std::move(made)).first;
        }
        found->second.used = grassTurn;
        if (found->second.model < 0) { missing = std::min(missing, apart); absent(t); continue; }
        ++out.parts[Ground];
        batches.push_back({ uint32_t(found->second.model), found->second.place });
      }
      for (auto& [look, group] : groups) {
        auto& pieces = group.pieces;
        std::sort(pieces.begin(), pieces.end(), [](const Piece& a, const Piece& b) { return std::tie(a.tile.z, a.tile.x) < std::tie(b.tile.z, b.tile.x); });
        uint64_t key = 1469598103934665603ull;
        auto mix = [&](uint64_t v) { key = (key ^ v) * 1099511628211ull; key ^= key >> 29; };
        mix(uint64_t(std::get<0>(look)) << 1 | uint64_t(std::get<1>(look)));
        for (const auto& p : pieces) mix(uint64_t(p.tile.level) << 40 | uint64_t(p.coarse) << 32 | uint64_t(p.tile.z) << 16 | uint64_t(p.tile.x));
        key |= 1ull << 63; // single tiles never have it
        auto found = groundPatches.find(key);
        if (found == groundPatches.end()) {
          const int x0 = pieces.front().tile.x, z0 = pieces.front().tile.z;
          auto whole = std::make_shared<Mesh>();
          whole->lower = { 1e9f, 1e9f, 1e9f };
          whole->upper = { -1e9f, -1e9f, -1e9f };
          for (const auto& p : pieces) {
            const auto part = groundMesh(p.tile.level, p.tile.span, p.tile.x, p.tile.z, p.coarse);
            const float dx = float(p.tile.x - x0) * groundTile, dz = float(p.tile.z - z0) * groundTile;
            const uint32_t first = uint32_t(whole->vertices.size());
            for (Vertex v : part->vertices) { v.position[0] += dx; v.position[2] += dz; whole->vertices.push_back(v); }
            for (uint32_t i : part->indices) whole->indices.push_back(first + i);
            const float offset[3] = { dx, 0.f, dz };
            for (int c = 0; c < 3; ++c) {
              whole->lower[c] = std::min(whole->lower[c], part->lower[c] + offset[c]);
              whole->upper[c] = std::max(whole->upper[c], part->upper[c] + offset[c]);
            }
          }
          float d2 = 0.f;
          for (int c = 0; c < 3; ++c) d2 += (whole->upper[c] - whole->lower[c]) * (whole->upper[c] - whole->lower[c]);
          whole->diameter = std::sqrt(d2);
          group.look.mesh = std::move(whole);
          group.look.family = Ground;
          group.look.mode = Mode::Ground;
          group.look.region = int16_t(std::get<0>(look));
          group.look.fineMaps = std::get<1>(look);
          GroundPatch made;
          made.model = addGrassModel(std::move(group.look));
          made.place = place(x0, z0);
          found = groundPatches.emplace(key, std::move(made)).first;
        }
        found->second.used = grassTurn;
        ++out.parts[Ground];
        batches.push_back({ uint32_t(found->second.model), found->second.place });
      }
      dropGround(12);
      out.ground = missing > .5f * range;
      out.skyline = skylineOf(drawn);
      out.batches.insert(out.batches.begin(), batches.begin(), batches.end());
    }

    // ---- Buildings ----

    void findSaves() {
      saves = game / "save";
      const Bytes text = readFile(game / "settings.cfg");
      const std::string s(text.begin(), text.end());
      wchar_t local[MAX_PATH] {};
      const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
      if (n && n < MAX_PATH && s.find("User save location=1") != std::string::npos) saves = fs::path(local) / "kenshi/save";
    }

    // The game's own view settings. Its menu can change them at any time.
    fs::file_time_type settingsTime {};
    float objectRange = 1000.f, grassDensity = 1.f, foliageRange = 0.f, viewDistance = 0.f;
    // Scattered objects are of two kinds with a distance of their own, see Selector.
    void raise(View& view) const {
      if (!view.least) return;
      auto atLeast = [&](Family family, float to) {
        if (float& range = view.range[family]; range > 1.f) range = std::clamp(to, range, std::max(range, 300000.f));
      };
      // The game's far end of everything.
      atLeast(Features, 10.f * viewDistance);
      atLeast(Ground, 10.f * viewDistance);
      atLeast(Buildings, objectRange);
    }
    bool readSettings() {
      std::error_code ec;
      const auto time = fs::last_write_time(game / "settings.cfg", ec);
      if (ec || time == settingsTime) return false;
      settingsTime = time;
      const Bytes text = readFile(game / "settings.cfg");
      const std::string s(text.begin(), text.end());
      auto value = [&](const std::string& key, float low, float high, float& out) {
        const size_t at = s.find(key);
        const float v = at == std::string::npos ? -1.f : std::strtof(s.c_str() + at + key.size(), nullptr);
        if (v >= low && v <= high) out = v;
      };
      value("objects view range=", 100.f, 1e6f, objectRange);
      const float before = grassDensity;
      value("grass density=", 0.f, 10.f, grassDensity);
      value("foliage range=", 0.f, 100.f, foliageRange);
      value("view distance=", 100.f, 1e6f, viewDistance);
      float detail = (35.f - groundNear) / 30.f, distant = (35.f - groundFar) / 30.f, change = groundChange / 10.f;
      value("terrain detail=", 0.f, 1.f, detail);
      value("terrain distant=", 0.f, 1.f, distant);
      value("terrain threshold=", 1.f, 1e5f, change);
      groundNear = (1.f - detail) * 30.f + 5.f;
      groundFar = (1.f - distant) * 30.f + 5.f;
      groundChange = change * 10.f;
      if (grassDensity != before) {
        for (auto& kind : grassKinds) sizeGrass(kind);
        grassZones.clear();
        grassShown.clear();
        grassCoarser = 0.f;
        dropGrass(0);
      }
      return true;
    }

    // For an unknown version of the game. It writes a zone to a temporary
    // _current folder when it unloads. The rest of the save is not known then.
    fs::path workingSave() const {
      fs::path best;
      fs::file_time_type newest {};
      std::error_code ec;
      for (const auto& item : fs::directory_iterator(saves, ec)) {
        if (item.path().filename().u8string().rfind("_current", 0) != 0) continue;
        const auto zone = item.path() / "zone";
        const auto time = fs::last_write_time(item.path(), ec);
        if (!ec && fs::is_directory(zone, ec) && (best.empty() || time > newest)) { best = zone; newest = time; }
      }
      return best;
    }

    // Buildings the player looks into or has looked into, from the game's memory. They count where no
    // file has them, as for everything built since the last save, or has them otherwise.
    struct Live { LiveBuilding as; std::shared_ptr<const Building> building; int zone; bool open; };
    std::vector<Live> live;
    std::string lastLoaded; // the save they were found in
    static bool onePlace(const Building& a, const Building& b) {
      // Different ones do share a place: the pieces of a defensive wall.
      return a.kind == b.kind && std::abs(a.position[0] - b.position[0]) < .1f && std::abs(a.position[2] - b.position[2]) < .1f && std::abs(a.position[1] - b.position[1]) < 200.f;
    }
    // The height in a file and the one in memory differ in the last digits.
    static bool alike(const Building& a, const Building& b) {
      if (!onePlace(a, b) || a.parts.size() != b.parts.size()) return false;
      for (size_t i = 0; i < a.parts.size(); ++i) {
        if (a.parts[i].model != b.parts[i].model || a.parts[i].floor != b.parts[i].floor) return false;
        for (int k = 0; k < 12; ++k) if (std::abs(a.parts[i].pose[k] - b.parts[i].pose[k]) > (k < 9 ? .0005f : .05f)) return false;
      }
      return true;
    }
    bool openBuildings(const std::vector<LiveBuilding>& now) {
      bool changed = false;
      for (auto& l : live) l.open = false;
      for (const auto& b : now) {
        const auto known = std::find_if(live.begin(), live.end(), [&](const Live& l) { return l.as == b; });
        if (known != live.end()) { known->open = true; continue; }
        const Record* record = find(b.record);
        bool sound = record && record->kind == kBuilding;
        for (float v : b.position) sound &= std::isfinite(v) && std::abs(v) < 2e5f;
        float length = 0.f;
        for (float v : b.rotation) length += v * v;
        sound &= std::abs(length - 1.f) < .01f;
        if (!sound) continue;
        const int x = std::clamp(int(std::floor(b.position[0] / zoneSize)) + 32, 0, zoneCount - 1), z = std::clamp(int(std::floor(b.position[2] / zoneSize)) + 32, 0, zoneCount - 1);
        const int zone = z * zoneCount + x;
        std::shared_ptr<const Building> made;
        try { made = stand(*record, b.position, quaternion(b.rotation[0], b.rotation[1], b.rotation[2], b.rotation[3]), b.destroyed, zone); }
        catch (const std::exception&) {}
        // Something else has taken its place.
        live.erase(std::remove_if(live.begin(), live.end(), [&](const Live& l) { return !l.open && made && l.building && onePlace(*l.building, *made); }), live.end());
        live.push_back({ b, std::move(made), zone, true });
        changed = true;
      }
      return changed;
    }

    // The files that hold the state of the zones, as the game itself looks for them: the working
    // folder, then the loaded save. That one has all the player's buildings. Zones in neither are as in
    // the level files. False if it cannot be told now.
    struct ZoneFile { fs::path path; fs::file_time_type stamp; };
    static fs::path zoneFolder(const std::string& save) {
      std::error_code ec;
      // Its letters are UTF-8 or those of the system. The wrong reading of them can throw.
      try { if (auto folder = fs::u8path(save) / "zone"; fs::is_directory(folder, ec)) return folder; } catch (const std::exception&) {}
      try { if (auto folder = fs::path(save) / "zone"; fs::is_directory(folder, ec)) return folder; } catch (const std::exception&) {}
      return {};
    }
    bool zoneFiles(std::unordered_map<int, ZoneFile>& out, std::string& loaded) const {
      std::vector<fs::path> folders;
      std::error_code ec;
      if (const auto read = readSave.load(std::memory_order_acquire)) {
        SaveFolders now;
        if (!read(now) || now.busy) return false;
        loaded = now.loaded;
        for (const std::string* save : { &now.loaded, &now.working }) if (!save->empty()) folders.push_back(zoneFolder(*save));
      } else folders.push_back(workingSave());
      for (const auto& folder : folders) {
        if (folder.empty()) continue;
        for (fs::directory_iterator item(folder, ec), end; !ec && item != end; item.increment(ec)) {
          int x = -1, z = -1, length = 0;
          const std::wstring name = item->path().filename().wstring();
          if (swscanf(name.c_str(), L"zone.%d.%d.zone%n", &x, &z, &length) != 2 || length != int(name.size())) continue;
          if (x < 0 || z < 0 || x >= zoneCount || z >= zoneCount) continue;
          std::error_code failed;
          const auto stamp = item->last_write_time(failed);
          if (!failed) out[z * zoneCount + x] = { item->path(), stamp };
        }
        if (ec) return false;
      }
      return true;
    }

    // Height the game stands buildings on. Never below the water.
    float ground(float x, float z) const {
      const int i = std::clamp(int(std::floor(x / zoneSize)) + 32, 0, zoneCount - 1), j = std::clamp(int(std::floor(z / zoneSize)) + 32, 0, zoneCount - 1);
      const double u = std::clamp((double(x) - zoneCorner(i)) / 36, 0., 128.), v = std::clamp((double(z) - zoneCorner(j)) / 36, 0., 128.);
      const int a = std::min(127, int(u)), b = std::min(127, int(v));
      const double f = u - a, g = v - b;
      auto at = [&](int m, int n) { return double(float(height.at(i * 256 + m * 2, j * 256 + n * 2)) * float(9800. / 65535.)); };
      return float(std::max(100., (1 - g) * ((1 - f) * at(a, b) + f * at(a + 1, b)) + g * ((1 - f) * at(a, b + 1) + f * at(a + 1, b + 1))));
    }

    const Record* find(const std::string& uid) const {
      const auto it = db.find(uid);
      return it == db.end() ? nullptr : &it->second;
    }

    // The part's own material, else the building's, else its town's.
    const Record* material(const Record& part, const Record& building, float x, float z) const {
      const std::vector<Reference>* list = &part.list("material");
      if (list->empty()) list = &building.list("material");
      if (list->empty()) {
        const Town* nearest = nullptr;
        double best = 0;
        for (const auto& t : towns) {
          const double d = (t.x - x) * (t.x - x) + (t.z - z) * (t.z - z);
          if (!nearest || d < best) { nearest = &t; best = d; }
        }
        if (nearest) list = &nearest->record->list("material");
      }
      const Record* m = find(list->empty() ? "742-gamedata.base" : list->front().target);
      if (!m) m = find("360-gamedata.base");
      // A material that names others picks one at random per building.
      if (m && !m->list("material").empty()) m = m->list("material").size() == 1 ? find(m->list("material").front().target) : nullptr;
      return m;
    }

    int partModel(const std::string& path, const Record* spec, uint32_t dust) {
      const auto key = std::make_tuple(path, spec, dust);
      const auto it = partIndex.find(key);
      if (it != partIndex.end()) return it->second;
      int& slot = partIndex[key];
      slot = -1;
      const auto shape = mesh(path);
      if (!shape || !spec) return -1;
      auto text = [&](const char* name) { return resolve(spec->text(name)).u8string(); };
      Model m;
      m.mesh = shape;
      m.name = fs::u8path(path).stem().u8string();
      m.family = Buildings;
      std::string plain = m.name;
      for (char& c : plain) if (c >= 'A' && c <= 'Z') c += 32;
      m.dark = plain.find("black") != std::string::npos && plain.find("blackmarket") == std::string::npos;
      m.inner = !m.dark && (plain.find("interior") != std::string::npos || plain.find("bottom") != std::string::npos);
      m.webs = plain.find("webs") != std::string::npos;
      // A mesh of nothing but windows. One that is a wall as well is called something else.
      while (!plain.empty() && plain.back() >= '0' && plain.back() <= '9') plain.pop_back();
      m.pane = plain.size() > 7 && plain.compare(plain.size() - 7, 7, "windows") == 0 && (plain[plain.size() - 8] == '-' || plain[plain.size() - 8] == '_');
      m.dust = dust;
      m.diffuse = text("texture map"); m.normal = text("normal map"); m.metal = text("metalness map");
      const int type = int(spec->number("material type", 0));
      if (m.diffuse.empty() || type < 0 || type > 3 || !textures(*spec, { "texture map", "normal map", "metalness map" })) return -1;
      if (type == 3 && !shape->colours.empty()) {
        if (!textures(*spec, { "texture map 2", "normal map 2", "metalness map 2" })) return -1;
        m.mode = Mode::Dual;
        m.diffuse2 = text("texture map 2"); m.normal2 = text("normal map 2"); m.metal2 = text("metalness map 2");
        if (m.diffuse2.empty()) return -1;
      } else if (type == 1 || type == 2) {
        m.twoSided = type == 2;
        m.mode = type == 2 ? Mode::Foliage : Mode::Object;
        if (!m.normal.empty()) {
          const auto known = transparency.find(m.normal);
          const bool clear = known != transparency.end() ? known->second
            : transparency[m.normal] = hasTransparency(fs::u8path(m.normal));
          if (clear) m.threshold = uint8_t(std::clamp(int(spec->number("alpha threshold", 128)), 0, 255));
        }
      }
      m.gloss = float(std::clamp(spec->number("specular mult", 0), 0., 10.));
      const double tx = spec->number("tile X", 1), ty = spec->number("tile Y", 1);
      if (tx != 0 && ty != 0) { m.tile[0] = float(tx); m.tile[1] = float(ty); }
      prepareOpacity(m);
      slot = int(models.size());
      models.push_back(std::make_shared<const Model>(std::move(m)));
      return slot;
    }

    struct Site {
      const Record* building;
      Matrix rotation;
      bool destroyed;
      const Record* skin; // owner of the default material
      uint32_t dust = 0;
      Building out {};
    };
    // The game seeds the C library's generator with the building's position,
    // so the same variants come out every time.
    struct Dice {
      uint32_t state;
      static uint32_t seed(float x, float z) {
        const uint32_t a = uint32_t(int64_t(x)) ^ 0xdeadbeefu, b = uint32_t(int64_t(z)) ^ 0xdeadbeefu;
        return ((a >> 2) + 0x9e3779b9u + a * 64u + b) ^ a;
      }
      float next() { state = state * 214013u + 2531011u; return float(((state >> 16) & 0x7fffu) / 32768.); }
    };
    // Picks parts in the game's order. Entries of group 0 are independent,
    // every other group gives one of its entries.
    std::vector<const Record*> choose(const std::vector<Reference>& list, Dice& dice) const {
      struct Group { int id; std::vector<std::pair<float, const Record*>> entries; float total = 0.f; };
      std::vector<Group> groups; // order of the game's hash table
      std::vector<const Record*> out;
      for (const auto& ref : list) {
        const int id = ref.value[0], chance = ref.value[1];
        if (!id) {
          if (!chance || std::min(99, int(dice.next() * 100.f)) < chance) out.push_back(find(ref.target));
          continue;
        }
        auto group = std::find_if(groups.begin(), groups.end(), [&](const Group& g) { return g.id == id; });
        if (group == groups.end()) {
          // New groups go first, or before others in the same of 17 buckets.
          auto at = std::find_if(groups.begin(), groups.end(), [&](const Group& g) { return uint64_t(int64_t(g.id)) % 17 == uint64_t(int64_t(id)) % 17; });
          group = groups.insert(at == groups.end() ? groups.begin() : at, Group { id });
        }
        const Record* target = find(ref.target);
        if (!target || chance <= 0) continue;
        group->total += float(chance);
        group->entries.push_back({ group->total, target });
      }
      for (const auto& g : groups) {
        if (g.entries.empty()) continue;
        size_t i = 0;
        if (g.entries.size() > 1) {
          const float roll = dice.next() * g.total;
          while (i + 1 < g.entries.size() && !(g.entries[i].first > roll)) ++i;
        }
        out.push_back(g.entries[i].second);
      }
      return out;
    }

    // What a part hangs in: the building itself, or the part above it. Child
    // parts inherit its position and scale.
    struct Frame { std::array<double, 3> at; double scale = 1.; int joint = -1; };

    // FUN_14055f6e0, FUN_14055e150 and FUN_1405607f0, turning parts FUN_140556250.
    void addParts(Site& site, const Record& owner, const Frame& root, const Frame& parent, bool moving, Dice& dice, int depth) {
      const double own = site.building->number("scale", 1);
      const bool ownerTurns = depth > 0 && owner.number("rotation function", 0) > 0;
      for (const Record* part : choose(owner.list("parts"), dice)) {
        if (!part || part->kind != kPart) continue;
        const int turns = int(part->number("rotation function", 0));
        const bool moves = moving || part->number("is door", 0) != 0 || turns != 0;
        // A destroyed building shows its destroyed meshes. A part without one
        // stays as it is on the ground floor and is gone above. So are stairs.
        std::string path = part->text("phs or mesh");
        bool gone = false;
        if (site.destroyed) {
          const bool stairs = part->number("is stairs", 0) != 0;
          if (!part->text("destroyed mesh").empty()) path = part->text("destroyed mesh");
          else if (stairs) path.clear();
          else gone = part->number("building floor", 0) != 0;
        }
        const bool named = path.size() > 5 && _stricmp(path.c_str() + path.size() - 5, ".mesh") == 0, shown = named && !gone;
        const double s = parent.scale * own;
        // The offset of a marker is where people stand to use the building.
        const bool marker = part->number("is for position marker", 0) != 0;
        const double offset[3] = { marker ? 0. : part->number("offset X", 0), marker ? 0. : part->number("offset Y", 0), marker ? 0. : part->number("offset Z", 0) };
        std::array<double, 3> position = parent.at;
        for (int c = 0; c < 3; ++c) for (int r = 0; r < 3; ++r) position[c] += offset[r] * s * site.rotation[r * 3 + c];
        // Turning parts take a random speed and a random start. One with a
        // collision shape of its own never turns.
        const bool turning = named && (turns > 0 || ownerTurns) && part->text("xml collision").empty();
        const float vary = turning && turns != Building::Joint::Blades ? .95f + .1f * dice.next() : 1.f;
        const float start = turning && shown ? 6.2831853f * dice.next() : 0.f;
        const bool byItself = turning && (turns == Building::Joint::Steady || turns == Building::Joint::Blades || turns == Building::Joint::Vane);
        int joint = -1;
        if (shown && (byItself || parent.joint >= 0)) {
          Building::Joint j;
          j.parent = parent.joint;
          if (byItself) {
            constexpr float degree = 6.2831853f / 360.f;
            j.kind = turns;
            j.axis = std::clamp(int(part->number("rotation axis", 2)), 0, 2);
            j.slow = float(part->number("rotation speed min", 0)) * degree;
            j.fast = float(part->number("rotation speed max", 0)) * degree;
            j.windLow = float(part->number("wind speed rotation min", 0));
            j.windHigh = std::max(float(part->number("wind speed rotation max", 100)), j.windLow);
            if (turns == Building::Joint::Blades) j.fast = std::max(j.fast, j.slow);
            j.start = start;
            j.factor = vary;
          }
          j.scale = float(own);
          for (int k = 0; k < 3; ++k) j.offset[k] = float(offset[k] * own);
          for (int k = 0; k < 9; ++k) j.frame[k] = float(site.rotation[k] * parent.scale);
          for (int k = 0; k < 3; ++k) j.frame[9 + k] = float(parent.at[k]);
          joint = int(site.out.joints.size());
          site.out.joints.push_back(j);
        }
        if (shown) {
          const int index = partModel(path, material(*part, *site.skin, site.out.position[0], site.out.position[2]), site.dust);
          if (index >= 0) {
            const Mesh& shape = *models[index]->mesh;
            Building::Part p;
            p.model = uint32_t(index);
            p.radius = float(shape.diameter * .5 * s);
            p.distant = shape.diameter * .5f > 100.f || site.building->number("links together", 0) != 0;
            p.moving = moves;
            p.joint = joint;
            p.floor = site.destroyed ? 0 : std::clamp(int(part->number("building floor", 0)), 0, 3); // FUN_14055f6e0
            for (int k = 0; k < 9; ++k) p.pose[k] = float(site.rotation[k] * s);
            for (int k = 0; k < 3; ++k) p.pose[9 + k] = float(position[k]);
            for (int c = 0; c < 3; ++c) {
              p.centre[c] = p.pose[9 + c];
              for (int r = 0; r < 3; ++r) p.centre[c] += (shape.lower[r] + shape.upper[r]) * .5f * p.pose[r * 3 + c];
            }
            site.out.parts.push_back(p);
          }
        }
        // Without an object of its own to hang on, a child hangs in the building.
        if (depth < 6) addParts(site, *part, root, shown ? Frame { position, s, joint } : root, moves, dice, depth + 1);
      }
      // Every light takes a random number as well, its brightness varies.
      for (const auto& inst : owner.instances)
        if (const Record* light = inst.target.empty() ? nullptr : find(inst.target); light && light->kind == kLight) dice.next();
    }

    // A finished building with all its parts. Null if nothing of it can be drawn here.
    std::shared_ptr<const Building> stand(const Record& building, const std::array<float, 3>& position, const Matrix& rotation, bool destroyed, int zone) {
      Site site { &building, rotation, destroyed, &building };
      site.out.zone = zone;
      site.out.kind = &building;
      site.out.position = position;
      site.dust = groundColour(position[0], position[2]);
      const std::array<double, 3> at { position[0], position[1], position[2] };
      Dice dice { Dice::seed(position[0], position[2]) };
      const Frame root { at };
      addParts(site, building, root, root, false, dice, 0);
      // Closed doors, in place of the door buildings the game adds nearby.
      // A destroyed building gets none.
      if (!destroyed) for (const auto& door : building.list("doors"))
        if (const Record* leaf = find(door.target); leaf && leaf->kind == kBuilding) {
          site.skin = leaf;
          addParts(site, *leaf, root, root, true, dice, 0);
        }
      if (std::none_of(site.out.parts.begin(), site.out.parts.end(), [](const auto& part) { return !part.moving; })) return nullptr;
      for (const auto& part : site.out.parts) site.out.size = std::max(site.out.size, 2 * part.radius);
      return std::make_shared<const Building>(std::move(site.out));
    }

    std::vector<std::shared_ptr<const Building>> buildings(int index, const fs::path& saved) {
      const std::string name = "zone." + std::to_string(index % zoneCount) + "." + std::to_string(index / zoneCount) + ".zone";
      auto list = [](const Database& d) -> const Record* {
        for (const auto& entry : d) if (entry.second.kind == kList && entry.first.find("buildinglist") != std::string::npos) return &entry.second;
        return nullptr;
      };
      // A saved zone lists every building that still stands.
      Database zone;
      auto wanted = [](int kind) { return kind == kList || kind == kState; };
      if (!saved.empty()) mergeLayer(zone, saved, wanted);
      const Record* placed = list(zone);
      if (!placed) { zone = level(name); placed = list(zone); }
      std::vector<std::shared_ptr<const Building>> out;
      if (!placed) return out;
      using Handle = std::pair<int, int>;
      struct Placed {
        const Instance* source;
        const Record* building;
        float lift, height = 0.f;
        bool shown = true, destroyed = false, resolved = false;
        std::optional<Handle> parent;
      };
      std::vector<Placed> placements;
      std::map<Handle, size_t> handles;
      // An empty handle has type 11 and leftover values in its other fields.
      auto handle = [](const Record& r, const std::string& prefix) -> std::optional<Handle> {
        if (r.number((prefix + "TYPE").c_str(), 11) == 11) return std::nullopt;
        return Handle { int(r.number((prefix + "C").c_str(), 0)), int(r.number((prefix + "I").c_str(), 0)) };
      };
      for (const auto& inst : placed->instances) {
        const Record* building = inst.target.empty() ? nullptr : find(inst.target);
        if (!building || building->kind != kBuilding) continue;
        const float* t = inst.transform;
        if (!std::all_of(t, t + 7, [](float f) { return std::isfinite(f); }) || !(t[1] > -1000.f)) continue;
        Placed p { &inst, building, t[1] };
        for (const auto& uid : inst.states) {
          const auto s = zone.find(uid);
          if (s == zone.end() || s->second.kind != kState) continue;
          const Record& r = s->second;
          if (r.number("is complete", 1) == 0 || r.number("is inside building", 0) != 0 || handle(r, "isInsideBuilding")) p.shown = false;
          p.destroyed |= r.number("destroyed", 0) != 0;
          if (r.number("player furniture Y offset", 0) != 0) p.lift = float(r.number("player furniture Y offset", 0));
          if (const auto parent = handle(r, "mounted")) p.parent = parent;
          if (const auto own = handle(r, "handle")) handles.try_emplace(*own, placements.size());
        }
        placements.push_back(p);
      }
      // A mounted building stands relative to the one it is mounted on.
      std::function<void(Placed&, int)> resolve = [&](Placed& p, int depth) {
        if (p.resolved) return;
        float base = 0.f;
        if (p.parent) {
          const auto it = handles.find(*p.parent);
          if (it == handles.end() || depth > 8) p.shown = false;
          else {
            Placed& parent = placements[it->second];
            resolve(parent, depth + 1);
            base = parent.height;
          }
        } else base = ground(p.source->transform[0], p.source->transform[2]);
        p.height = base + p.lift;
        p.resolved = true;
      };
      for (auto& p : placements) {
        resolve(p, 0);
        if (!p.shown) continue;
        const float* t = p.source->transform;
        if (auto made = stand(*p.building, { t[0], p.height, t[2] }, quaternion(t[3], t[4], t[5], t[6]), p.destroyed, index)) out.push_back(std::move(made));
      }
      return out;
    }

    static bool same(const Building& a, const Building& b) {
      if (a.position != b.position || a.parts.size() != b.parts.size()) return false;
      for (size_t i = 0; i < a.parts.size(); ++i)
        if (a.parts[i].model != b.parts[i].model || a.parts[i].pose != b.parts[i].pose) return false;
      return true;
    }

    // Buildings of all zones in range, reread when the game saves a zone or loads a save.
    struct Zone { fs::file_time_type stamp {}; fs::path file; std::vector<std::shared_ptr<const Building>> buildings; };
    std::unordered_map<int, Zone> zones;
    bool updateBuildings(const View& view, int limit, bool& pending) {
      const float range = view.range[Buildings];
      pending = false;
      bool changed = false;
      std::vector<std::pair<float, int>> near_;
      for (int i = 0; i < zoneCount * zoneCount; ++i) {
        const float distance = zoneDistance(i, view.x, view.z);
        if (range > 0 && distance <= range) near_.push_back({ distance, i });
        else if (!(range > 0) || distance > range + zoneSize) changed |= zones.erase(i) != 0;
      }
      std::sort(near_.begin(), near_.end());
      std::unordered_map<int, ZoneFile> files;
      std::string loaded;
      if (!near_.empty() && !zoneFiles(files, loaded)) return changed; // all stays as it is until the next look
      const auto now = fs::file_time_type::clock::now();
      for (const auto& entry : near_) {
        const int i = entry.second;
        fs::path file;
        fs::file_time_type stamp {};
        if (const auto it = files.find(i); it != files.end()) { file = it->second.path; stamp = it->second.stamp; }
        auto known = zones.find(i);
        if (known != zones.end() && known->second.file == file && known->second.stamp == stamp) continue;
        // Leave a file the game may still be writing.
        if (!file.empty() && now - stamp < std::chrono::seconds(1) && now >= stamp) { pending = true; if (known != zones.end()) continue; file.clear(); stamp = {}; }
        if (limit-- <= 0) { pending = true; break; }
        Zone next { stamp, file };
        try { next.buildings = buildings(i, file); }
        catch (const std::exception&) { ++limit; continue; } // retry on the next poll without committing the bad stamp
        for (auto& b : next.buildings) {
          bool found = false;
          if (known != zones.end())
            for (const auto& old : known->second.buildings) if (same(*b, *old)) { b = old; found = true; break; }
          // What was only in the game's memory is in the file now.
          if (!found) for (const auto& l : live) if (l.building && alike(*b, *l.building)) { b = l.building; break; }
        }
        // Or it is gone.
        const auto over = std::remove_if(live.begin(), live.end(), [&](const Live& l) { return !l.open && l.zone == i; });
        if (over != live.end()) { live.erase(over, live.end()); changed = true; }
        if (known == zones.end() ? !next.buildings.empty() : known->second.buildings != next.buildings) changed = true;
        zones[i] = std::move(next);
      }
      // They end with their save. The game writes a zone to a file when the player leaves it.
      if (!pending) {
        const bool other = std::exchange(lastLoaded, loaded) != loaded;
        const auto over = std::remove_if(live.begin(), live.end(), [&](const Live& l) { return !l.open && (other || zoneDistance(l.zone, view.x, view.z) > 4.f * zoneSize); });
        if (over != live.end()) { live.erase(over, live.end()); changed = true; }
      }
      return changed;
    }

    std::shared_ptr<const Structures> structures;
    uint32_t fromMemory = 0; // of these
    std::shared_ptr<const Structures> collect(const View& view) {
      auto out = std::make_shared<Structures>();
      const float range = view.range[Buildings];
      std::set<const Building*> before;
      if (structures) for (const auto& b : structures->buildings) before.insert(b.get());
      auto add = [&](const std::shared_ptr<const Building>& b) {
        const float dx = b->position[0] - view.x, dz = b->position[2] - view.z;
        const float reach = range * (before.count(b.get()) ? 1.04f : 1.f);
        if (range > 0 && dx * dx + dz * dz <= reach * reach) out->buildings.push_back(b);
      };
      std::vector<bool> filed(live.size());
      for (const auto& zone : zones)
        for (const auto& b : zone.second.buildings) {
          bool other = false; // the game itself has something else there
          for (size_t i = 0; i < live.size(); ++i) {
            if (!live[i].building || !onePlace(*b, *live[i].building)) continue;
            if (alike(*b, *live[i].building)) filed[i] = true;
            else other = true;
          }
          if (!other) add(b);
        }
      fromMemory = 0;
      for (size_t i = 0; i < live.size(); ++i) if (live[i].building && !filed[i]) { add(live[i].building); ++fromMemory; }
      std::sort(out->buildings.begin(), out->buildings.end());
      if (!structures || structures->buildings != out->buildings) structures = std::move(out);
      return structures;
    }

    std::map<fs::path, std::string> mapKeys;
    const std::string& mapKey(const fs::path& source) {
      auto& key = mapKeys[source];
      if (key.empty()) {
        const auto bytes = readFile(source);
        if (bytes.empty()) throw std::runtime_error("cannot read terrain map");
        key = "v2-" + std::to_string(std::hash<std::string_view>{}({ reinterpret_cast<const char*>(bytes.data()), bytes.size() }));
      }
      return key;
    }
    RegionMaps maps(int region) {
      const std::string suffix = std::to_string(region % regionCount) + "." + std::to_string(region / regionCount);
      const fs::path folder = game / "data/newland/land/overlaymaps";
      RegionMaps result;
      std::error_code ec;
      fs::create_directories(cache, ec);
      for (int k = 0; k < 2; ++k) {
        const fs::path source = orReplaced(folder / ((k ? "new_overlay." : "colour.") + suffix + ".png"));
        const fs::path copy = cache / ((k ? "overlay." : "colour.") + suffix + "-" + mapKey(source) + ".dds");
        if (!fs::is_regular_file(copy, ec)) writeDds(copy, k ? overlay(region) : loadImage(source), k ? 512 : 1024);
        (k ? result.overlay : result.colour) = copy.u8string();
      }
      return result;
    }
    void fineMaps(int region, RegionMaps& result) {
      const std::string suffix = std::to_string(region % regionCount) + "." + std::to_string(region / regionCount);
      const fs::path source = orReplaced(game / "data/newland/land/overlaymaps" / ("colour." + suffix + ".png"));
      const fs::path second = orReplaced(game / "data/newland/land/overlaymaps" / ("new_overlay." + suffix + ".png"));
      std::error_code ec;
      fs::create_directories(cache, ec);
      const fs::path colour = cache / ("colour-full." + suffix + "-" + mapKey(source) + ".dds");
      const fs::path layers_ = cache / ("overlay-full." + suffix + "-" + mapKey(second) + ".dds");
      if (!fs::is_regular_file(colour, ec)) writeDds(colour, loadImage(source), 2048);
      if (!fs::is_regular_file(layers_, ec)) writeDds(layers_, overlay(region), 1024);
      result.fineColour = colour.u8string();
      result.fineOverlay = layers_.u8string();
    }
  };

  // ---- Selection --------------------------------------------------------------------------

  struct Selector {
    struct Candidate { uint32_t model, kind; Family family; bool own; float pixels; const Placement* placement; };
    struct Previous { uint64_t key; std::shared_ptr<const Transforms> transforms; std::shared_ptr<const Groups> groups; };
    std::vector<Candidate> candidates;
    std::vector<uint32_t> start, slot;
    std::unordered_map<uint32_t, Previous> previous;
    float common = 0.f; // smallest size for the budget, 0 if there is room for all
    std::unordered_map<uint32_t, float> limits; // of the kinds with a higher one

    // What culling by area needs to know about a list.
    static std::shared_ptr<const Groups> groupsOf(const Transforms& list, const Model& model) {
      auto out = std::make_shared<Groups>();
      const Mesh& mesh = *model.mesh;
      float middle[3], size = 0.f;
      for (int c = 0; c < 3; ++c) {
        middle[c] = .5f * (mesh.lower[c] + mesh.upper[c]);
        size += (mesh.upper[c] - mesh.lower[c]) * (mesh.upper[c] - mesh.lower[c]);
      }
      size = .5f * std::sqrt(size);
      for (uint32_t i = 0; i < uint32_t(list.size()); ++i) {
        const Matrix4& t = list[i];
        const uint32_t key = areaKey(model.family, t[3].x, t[3].z);
        if (out->empty() || out->back().key != key) out->push_back({ key, i, 0, { kNever, kNever, kNever }, { -kNever, -kNever, -kNever }, 0.f, -kNever, 0.f });
        Group& g = out->back();
        ++g.count;
        float scale = 0.f;
        for (int r = 0; r < 3; ++r) scale = std::max(scale, lengthSqr(t[r].xyz()));
        g.radius = std::max(g.radius, size * std::sqrt(scale));
        float up = 0.f, centreY = t[3].y;
        for (int r = 0; r < 3; ++r) { up += std::abs(t[r].y) * .5f * (mesh.upper[r] - mesh.lower[r]); centreY += t[r].y * middle[r]; }
        g.top = std::max(g.top, centreY + up);
        g.tall = std::max(g.tall, 2.f * up);
        // It shrinks towards its place at the end of its range, see Fade::scale.
        for (int c = 0; c < 3; ++c) {
          const float place = t[3][c], centre = place + t[0][c] * middle[0] + t[1][c] * middle[1] + t[2][c] * middle[2];
          g.lower[c] = std::min({ g.lower[c], place, centre });
          g.upper[c] = std::max({ g.upper[c], place, centre });
        }
      }
      return out;
    }
    static void gatherAreas(Selection& out) {
      std::unordered_map<uint32_t, uint32_t> known;
      auto crowd = std::make_shared<Crowd>();
      for (Batch& batch : out.batches) {
        if (!batch.groups) continue;
        batch.firstGroup = uint32_t(crowd->areaOf.size());
        for (const Group& g : *batch.groups) {
          const auto [it, added] = known.try_emplace(g.key, uint32_t(crowd->areas.size()));
          if (added) crowd->areas.push_back({ g.key, g.lower, g.upper, g.radius, g.top, g.tall });
          Area& a = crowd->areas[it->second];
          for (int c = 0; c < 3; ++c) { a.lower[c] = std::min(a.lower[c], g.lower[c]); a.upper[c] = std::max(a.upper[c], g.upper[c]); }
          a.radius = std::max(a.radius, g.radius);
          a.top = std::max(a.top, g.top);
          a.tall = std::max(a.tall, g.tall);
          crowd->areaOf.push_back(it->second);
          crowd->groupBoxes.add(g.lower, g.upper, g.radius);
        }
      }
      for (const Area& a : crowd->areas) crowd->areaBoxes.add(a.lower, a.upper, a.radius);
      out.crowd = std::move(crowd);
    }

    // What the game itself would show always stays. The rest shares a limit, up
    // to eight times higher for the kinds of which there are very many, so that
    // thousands of far plants cannot push out rocks close by.
    void share(const View& view, uint32_t kinds) {
      if (!view.budget) { limits.clear(); common = 0.f; return; }
      std::vector<float> limit(kinds, common);
      for (const auto& l : limits) if (l.first < kinds) limit[l.first] = l.second;
      size_t kept = 0, own = 0;
      for (const auto& c : candidates) { kept += c.own || c.pixels > limit[c.kind]; own += c.own; }
      // Limits stay as they are for as long as they do. New ones move the edge
      // of everything they apply to.
      if (kept <= view.budget && (common <= 0.f || kept > view.budget / 100 * 85)) return;
      limits.clear();
      common = 0.f;
      if (candidates.size() <= view.budget) return;
      constexpr float many = 10000.f, visible = 3.f; // pixels, so that the setting does not change what counts as many
      std::vector<float> weight(kinds, 0.f);
      for (const auto& c : candidates) if (c.pixels >= visible) ++weight[c.kind];
      for (float& w : weight) w = std::clamp(std::sqrt(w / many), 1.f, 8.f);
      std::vector<float> order;
      order.reserve(candidates.size() - own);
      for (const auto& c : candidates) if (!c.own) order.push_back(c.pixels / weight[c.kind]);
      const size_t room = size_t(view.budget / 100) * 95, left = room > own ? room - own : 0;
      if (order.size() <= left) return;
      std::nth_element(order.begin(), order.begin() + left, order.end(), std::greater<float>());
      common = order[left];
      for (uint32_t k = 0; k < kinds; ++k) if (weight[k] > 1.f) limits[k] = common * weight[k];
    }

    // The size limit begins at .85 of Fade::own, which is then the game's own end.
    static constexpr float leastReach = 1.18f, leastPixels = 3.f;
    std::shared_ptr<const Selection> run(const View& view, const std::vector<std::shared_ptr<const Model>>& known, uint32_t kinds, float foliageRange,
        const std::unordered_map<int, std::shared_ptr<const Cell>>& cells) {
      const uint32_t models = uint32_t(known.size());
      const std::array<float, 3> ownRange { 0.f, foliageRange * 1000.f, foliageRange * 8000.f }; // see World::scatterRange
      auto own = [&](const Model& m) { return m.farClass > 0 && m.farClass < 3 ? ownRange[m.farClass] : 0.f; };
      // What the game shows itself stays, a little beyond its end so that nothing shrinks before.
      const float smallest = view.least ? std::min(view.pixels, leastPixels) : view.pixels;
      auto kept = [&](const Model& m, int family) { return view.least && view.range[family] > 1.f ? leastReach * own(m) : 0.f; };
      auto out = std::make_shared<Selection>();
      out->view = view;
      out->pixels = view.pixels;
      candidates.clear();
      for (const auto& entry : cells) {
        const float away = zoneDistance(entry.first, view.x, view.z), nearest = std::max(away - view.slack, 0.f);
        for (int f = 0; f < Buildings; ++f) {
          const float furthest = std::max(view.range[f], view.least && view.range[f] > 1.f && f != Features ? leastReach * ownRange[2] : 0.f);
          if (away > furthest) continue;
          const float limit = view.range[f] * view.range[f];
          for (const auto& p : entry.second->items[f]) {
            // Largest first. Nothing further down this list can be visible.
            if (p.size * view.focal < smallest * nearest) break;
            const float dx = p.pose[9] - view.x, dz = p.pose[11] - view.z, d2 = dx * dx + dz * dz;
            const Model& m = *known[p.model];
            const float keep = kept(m, f);
            const bool stays = d2 <= keep * keep;
            if (d2 > limit && !stays) continue;
            // Horizontal distance, also off screen, so turning changes nothing.
            const float pixels = p.size * view.focal / std::max(std::sqrt(d2) - view.slack, 1.f);
            if (pixels < (stays ? smallest : view.pixels)) { ++out->tooSmall; continue; }
            candidates.push_back({ p.model, m.kind, Family(f), std::sqrt(d2) - view.slack <= own(m), pixels, &p });
          }
        }
      }
      share(view, kinds);
      if (common > 0.f) {
        std::vector<float> limit(kinds, common);
        out->pixels = out->most = std::max(out->pixels, common);
        for (const auto& l : limits) if (l.first < kinds) { limit[l.first] = l.second; if (l.second > out->pixels) { out->most = std::max(out->most, l.second); ++out->cut; } }
        const size_t before = candidates.size();
        candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
          [&](const Candidate& c) { return !c.own && c.pixels <= limit[c.kind]; }), candidates.end());
        out->tooSmall += uint32_t(before - candidates.size());
      }
      start.assign(size_t(models) + 1, 0);
      for (const auto& c : candidates) { ++start[c.model + 1]; ++out->parts[c.family]; }
      for (size_t i = 0; i < models; ++i) start[i + 1] += start[i];
      slot.resize(candidates.size());
      { std::vector<uint32_t> at(start.begin(), start.end());
        for (uint32_t i = 0; i < candidates.size(); ++i) slot[at[candidates[i].model]++] = i; }
      std::unordered_map<uint32_t, Previous> next;
      for (uint32_t m = 0; m < models; ++m) {
        if (start[m] == start[m + 1]) continue;
        // Zones arrive in any order. Sort so an unchanged set stays identical.
        std::sort(slot.begin() + start[m], slot.begin() + start[m + 1], [&](uint32_t a, uint32_t b) {
          const auto &p = candidates[a].placement->pose, &q = candidates[b].placement->pose;
          return placedBefore(p[9], p[10], p[11], q[9], q[10], q[11]);
        });
        uint64_t key = 1469598103934665603ull;
        for (uint32_t i = start[m]; i < start[m + 1]; ++i) {
          uint32_t words[3];
          std::memcpy(words, candidates[slot[i]].placement->pose.data() + 9, sizeof(words));
          for (uint32_t w : words) key = (key ^ w) * 1099511628211ull;
        }
        const uint32_t count = start[m + 1] - start[m];
        const auto old = previous.find(m);
        std::shared_ptr<const Transforms> list;
        std::shared_ptr<const Groups> groups;
        const Model& model = *known[m];
        if (old != previous.end() && old->second.key == key && old->second.transforms->size() == count) {
          list = old->second.transforms;
          groups = old->second.groups;
        } else {
          auto made = std::make_shared<Transforms>(count);
          for (uint32_t i = 0; i < count; ++i) {
            const auto& pose = candidates[slot[start[m] + i]].placement->pose;
            Matrix4& t = (*made)[i];
            for (int r = 0; r < 4; ++r) t[r] = Vector4(pose[r * 3], pose[r * 3 + 1], pose[r * 3 + 2], r == 3 ? 1.f : 0.f);
          }
          list = std::move(made);
          if (model.family == Vegetation || model.family == Rocks) groups = groupsOf(*list, model);
        }
        next.emplace(m, Previous { key, list, groups });
        out->batches.push_back({ m, std::move(list), {}, std::move(groups) });
        // Gone a little before the list ends, as the camera may be ahead of it.
        const auto cut = limits.find(model.kind);
        Fade& fade = out->batches.back().fade;
        const float keep = kept(model, model.family);
        fade.ownLimit = 1.1f * smallest / model.whole;
        fade.limit = 1.1f * std::max(cut != limits.end() ? cut->second : common, view.pixels) / model.whole;
        fade.own = std::max(own(model), keep);
        fade.range = .97f * std::max(view.range[model.family], keep);
      }
      previous = std::move(next);
      gatherAreas(*out);
      return out;
    }
  };

  // ---- Background thread ----------------------------------------------------------------

  // Triangles by place, to look for walls next to a point.
  struct WallGrid {
    struct Triangle { std::array<float, 3> a, u, v, n; };
    static constexpr float cell = 32.f;
    std::vector<Triangle> triangles;
    std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
    static int index(float v) { return int(std::floor(v / cell)); }
    static uint64_t key(int x, int y, int z) { return uint64_t(uint32_t(x) & 0x1fffff) << 42 | uint64_t(uint32_t(y) & 0x1fffff) << 21 | (uint32_t(z) & 0x1fffff); }
    template<typename Place>
    void add(const Mesh& mesh, Place&& place, float steepest) {
      for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        std::array<float, 3> p[3];
        for (int k = 0; k < 3; ++k) p[k] = place(mesh.vertices[mesh.indices[i + k]].position);
        Triangle t { p[0] };
        for (int c = 0; c < 3; ++c) { t.u[c] = p[1][c] - p[0][c]; t.v[c] = p[2][c] - p[0][c]; }
        for (int c = 0; c < 3; ++c) t.n[c] = t.u[(c + 1) % 3] * t.v[(c + 2) % 3] - t.u[(c + 2) % 3] * t.v[(c + 1) % 3];
        const float length = std::sqrt(t.n[0] * t.n[0] + t.n[1] * t.n[1] + t.n[2] * t.n[2]);
        if (!(length > 1e-6f)) continue;
        for (float& n : t.n) n /= length;
        if (std::abs(t.n[1]) > steepest) continue; // not a wall
        int low[3], high[3];
        for (int c = 0; c < 3; ++c) {
          low[c] = index(std::min({ p[0][c], p[1][c], p[2][c] }));
          high[c] = index(std::max({ p[0][c], p[1][c], p[2][c] }));
        }
        for (int x = low[0]; x <= high[0]; ++x) for (int y = low[1]; y <= high[1]; ++y) for (int z = low[2]; z <= high[2]; ++z)
          cells[key(x, y, z)].push_back(uint32_t(triangles.size()));
        triangles.push_back(t);
      }
    }
    // False if there is no wall this close to the triangle, and true if that takes too long to tell.
    bool possible(const std::array<float, 3>* p, float reach) const {
      int low[3], high[3];
      for (int c = 0; c < 3; ++c) {
        low[c] = index(std::min({ p[0][c], p[1][c], p[2][c] }) - reach);
        high[c] = index(std::max({ p[0][c], p[1][c], p[2][c] }) + reach);
      }
      if (int64_t(high[0] - low[0] + 1) * (high[1] - low[1] + 1) * (high[2] - low[2] + 1) > 200) return true;
      for (int x = low[0]; x <= high[0]; ++x) for (int y = low[1]; y <= high[1]; ++y) for (int z = low[2]; z <= high[2]; ++z)
        if (cells.count(key(x, y, z))) return true;
      return false;
    }
    // Whether a wall runs along here within reach of the point, on either side.
    bool beside(const std::array<float, 3>& at, const std::array<float, 3>& n, float reach) const {
      int low[3], high[3];
      for (int c = 0; c < 3; ++c) {
        low[c] = index(at[c] - std::abs(n[c]) * reach);
        high[c] = index(at[c] + std::abs(n[c]) * reach);
      }
      for (int x = low[0]; x <= high[0]; ++x) for (int y = low[1]; y <= high[1]; ++y) for (int z = low[2]; z <= high[2]; ++z) {
        const auto found = cells.find(key(x, y, z));
        if (found == cells.end()) continue;
        for (uint32_t i : found->second) {
          const auto& t = triangles[i];
          const float along = n[0] * t.n[0] + n[1] * t.n[1] + n[2] * t.n[2];
          if (std::abs(along) < .7f) continue;
          const float s[3] = { t.a[0] - at[0], t.a[1] - at[1], t.a[2] - at[2] };
          const float distance = (s[0] * t.n[0] + s[1] * t.n[1] + s[2] * t.n[2]) / along;
          if (std::abs(distance) > reach) continue;
          const float q[3] = { n[0] * distance - s[0], n[1] * distance - s[1], n[2] * distance - s[2] };
          const float uu = t.u[0] * t.u[0] + t.u[1] * t.u[1] + t.u[2] * t.u[2], uv = t.u[0] * t.v[0] + t.u[1] * t.v[1] + t.u[2] * t.v[2];
          const float vv = t.v[0] * t.v[0] + t.v[1] * t.v[1] + t.v[2] * t.v[2], qu = q[0] * t.u[0] + q[1] * t.u[1] + q[2] * t.u[2];
          const float qv = q[0] * t.v[0] + q[1] * t.v[1] + q[2] * t.v[2], det = uu * vv - uv * uv;
          const float b = (qu * vv - qv * uv) / det, c = (qv * uu - qu * uv) / det;
          if (b >= -1e-4f && c >= -1e-4f && b + c <= 1.0001f) return true;
        }
      }
      return false;
    }
  };

  // Marks the triangles of loose pieces that are thin in two directions:
  // beams, logs, posts, lumps of plaster. They cover no opening.
  static std::vector<uint8_t> thinPieces(const Mesh& mesh, float least) {
    using Place = std::array<float, 3>;
    struct Hash { size_t operator()(const Place& p) const {
      uint32_t words[3]; std::memcpy(words, p.data(), sizeof(words));
      uint64_t h = 1469598103934665603ull;
      for (uint32_t w : words) h = (h ^ w) * 1099511628211ull;
      return size_t(h ^ (h >> 32));
    } };
    std::unordered_map<Place, uint32_t, Hash> places; // vertices differ in their normals as well
    places.reserve(mesh.vertices.size());
    std::vector<uint32_t> place(mesh.vertices.size()), owner;
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
      const auto& p = mesh.vertices[i].position;
      const auto added = places.try_emplace({ p[0], p[1], p[2] }, uint32_t(owner.size()));
      if (added.second) owner.push_back(uint32_t(owner.size()));
      place[i] = added.first->second;
    }
    auto root = [&](uint32_t i) { while (owner[i] != i) i = owner[i] = owner[owner[i]]; return i; };
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
      for (int k = 1; k < 3; ++k) owner[root(place[mesh.indices[i + k]])] = root(place[mesh.indices[i]]);
    struct Piece {
      double n = 0, sum[3] {}, product[3][3] {}, axes[3][3] {}, low[3], high[3];
      Piece() { std::fill_n(low, 3, 1e30); std::fill_n(high, 3, -1e30); }
    };
    std::unordered_map<uint32_t, Piece> pieces;
    for (const auto& p : places) {
      auto& piece = pieces[root(p.second)];
      ++piece.n;
      for (int a = 0; a < 3; ++a) {
        piece.sum[a] += p.first[a];
        for (int b = 0; b < 3; ++b) piece.product[a][b] += double(p.first[a]) * p.first[b];
      }
    }
    // Its own axes: those of the spread of its vertices.
    for (auto& entry : pieces) {
      auto& p = entry.second;
      double m[3][3];
      for (int a = 0; a < 3; ++a) for (int b = 0; b < 3; ++b) {
        m[a][b] = p.product[a][b] / p.n - p.sum[a] * p.sum[b] / (p.n * p.n);
        p.axes[a][b] = a == b;
      }
      for (int turn = 0; turn < 24; ++turn) {
        const int a = turn % 3 == 2 ? 1 : 0, b = turn % 3 == 0 ? 1 : 2;
        if (std::abs(m[a][b]) < 1e-9) continue;
        const double angle = .5 * std::atan2(2 * m[a][b], m[b][b] - m[a][a]), c = std::cos(angle), s = std::sin(angle);
        for (int k = 0; k < 3; ++k) { const double x = m[k][a], y = m[k][b]; m[k][a] = c * x - s * y; m[k][b] = s * x + c * y; }
        for (int k = 0; k < 3; ++k) { const double x = m[a][k], y = m[b][k]; m[a][k] = c * x - s * y; m[b][k] = s * x + c * y; }
        for (int k = 0; k < 3; ++k) { const double x = p.axes[k][a], y = p.axes[k][b]; p.axes[k][a] = c * x - s * y; p.axes[k][b] = s * x + c * y; }
      }
    }
    for (const auto& p : places) {
      auto& piece = pieces[root(p.second)];
      for (int a = 0; a < 3; ++a) {
        const double along = p.first[0] * piece.axes[0][a] + p.first[1] * piece.axes[1][a] + p.first[2] * piece.axes[2][a];
        piece.low[a] = std::min(piece.low[a], along);
        piece.high[a] = std::max(piece.high[a], along);
      }
    }
    std::vector<uint8_t> thin(mesh.indices.size() / 3);
    for (size_t i = 0; i < thin.size(); ++i) {
      const auto& p = pieces[root(place[mesh.indices[i * 3]])];
      double size[3];
      for (int a = 0; a < 3; ++a) size[a] = p.high[a] - p.low[a];
      std::sort(size, size + 3);
      thin[i] = size[1] < least;
    }
    return thin;
  }

  // What keeps light out of a building whose floors from `above` up are hidden:
  // their parts, without what would stand in the rooms that are shown. Next to
  // a wall that is shown a hidden one has nothing to close, and in front of it,
  // it would leave it dark.
  std::vector<Cover> makeCover(const Building& building, int above, const std::function<const Model*(uint32_t)>& model) {
    constexpr float least = 20.f, reach = 24.f, steepest = .5f;
    using Point = std::array<float, 3>;
    auto placed = [&](const Building::Part& part) {
      return [&part, &building](const float* p) {
        Point out;
        for (int c = 0; c < 3; ++c) out[c] = p[0] * part.pose[c] + p[1] * part.pose[3 + c] + p[2] * part.pose[6 + c] + (part.pose[9 + c] - building.position[c]);
        return out;
      };
    };
    WallGrid walls;
    for (const auto& part : building.parts)
      if (const Model* m = part.moving || part.floor >= above ? nullptr : model(part.model); m && !m->pane) walls.add(*m->mesh, placed(part), steepest);
    std::vector<Cover> out;
    for (uint32_t i = 0; i < building.parts.size(); ++i) {
      const auto& part = building.parts[i];
      const Model* m = part.moving || part.floor < above ? nullptr : model(part.model);
      if (!m || m->dark || m->pane || m->webs) continue;
      const Mesh& mesh = *m->mesh;
      const float scale = std::sqrt(part.pose[0] * part.pose[0] + part.pose[1] * part.pose[1] + part.pose[2] * part.pose[2]);
      const auto thin = thinPieces(mesh, least / std::max(scale, 1e-3f));
      const auto place = placed(part);
      auto made = std::make_shared<Mesh>();
      std::vector<uint32_t> moved(mesh.vertices.size(), UINT32_MAX);
      struct Corner { Vertex v; uint32_t colour, original; };
      auto emit = [&](const Corner& c) {
        if (c.original != UINT32_MAX && moved[c.original] != UINT32_MAX) return moved[c.original];
        const uint32_t index = uint32_t(made->vertices.size());
        made->vertices.push_back(c.v);
        if (!mesh.colours.empty()) made->colours.push_back(c.colour);
        if (c.original != UINT32_MAX) moved[c.original] = index;
        return index;
      };
      // Large triangles are cut up where only part of them is next to a wall.
      // Returns whether all of it stays. What is left of others is written out.
      std::function<bool(const std::array<Corner, 3>&, int)> sort = [&](const std::array<Corner, 3>& t, int depth) -> bool {
        Point p[3], centre, n;
        for (int k = 0; k < 3; ++k) p[k] = place(t[k].v.position);
        if (!walls.possible(p, reach)) return true;
        float edge[3];
        for (int k = 0; k < 3; ++k) {
          const auto &a = p[k], &b = p[(k + 1) % 3];
          edge[k] = (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]);
          centre[k] = (p[0][k] + p[1][k] + p[2][k]) / 3.f;
        }
        const int longest = int(std::max_element(edge, edge + 3) - edge);
        bool split = edge[longest] > 24.f * 24.f && depth < 16;
        if (!split) {
          for (int c = 0; c < 3; ++c) {
            const int a = (c + 1) % 3, b = (c + 2) % 3;
            n[c] = (p[1][a] - p[0][a]) * (p[2][b] - p[0][b]) - (p[1][b] - p[0][b]) * (p[2][a] - p[0][a]);
          }
          const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
          if (!(length > 1e-6f)) return true;
          for (float& c : n) c /= length;
          return !walls.beside(centre, n, reach);
        }
        std::array<Corner, 3> one = t, two = t;
        Corner middle {};
        const Corner &a = t[longest], &b = t[(longest + 1) % 3];
        for (int c = 0; c < 3; ++c) {
          middle.v.position[c] = .5f * (a.v.position[c] + b.v.position[c]);
          middle.v.normal[c] = .5f * (a.v.normal[c] + b.v.normal[c]);
        }
        for (int c = 0; c < 2; ++c) middle.v.uv[c] = .5f * (a.v.uv[c] + b.v.uv[c]);
        for (int c = 0; c < 32; c += 8) middle.colour |= ((((a.colour >> c) & 255u) + ((b.colour >> c) & 255u)) / 2u) << c;
        middle.original = UINT32_MAX;
        one[(longest + 1) % 3] = middle;
        two[longest] = middle;
        const bool first = sort(one, depth + 1), second = sort(two, depth + 1);
        if (first && second) return true;
        if (first) for (const auto& c : one) made->indices.push_back(emit(c));
        if (second) for (const auto& c : two) made->indices.push_back(emit(c));
        return false;
      };
      for (size_t f = 0; f + 2 < mesh.indices.size(); f += 3) {
        if (thin[f / 3]) continue;
        std::array<Corner, 3> t;
        for (int k = 0; k < 3; ++k) {
          const uint32_t index = mesh.indices[f + k];
          t[k] = { mesh.vertices[index], mesh.colours.empty() ? ~0u : mesh.colours[index], index };
        }
        if (sort(t, 0)) for (const auto& c : t) made->indices.push_back(emit(c));
      }
      if (made->indices.empty()) continue;
      made->lower.fill(std::numeric_limits<float>::max());
      made->upper.fill(-std::numeric_limits<float>::max());
      float d2 = 0.f;
      for (const auto& v : made->vertices)
        for (int c = 0; c < 3; ++c) {
          made->lower[c] = std::min(made->lower[c], v.position[c]);
          made->upper[c] = std::max(made->upper[c], v.position[c]);
        }
      for (int c = 0; c < 3; ++c) d2 += (made->upper[c] - made->lower[c]) * (made->upper[c] - made->lower[c]);
      made->diameter = std::sqrt(d2);
      out.push_back({ i, std::move(made) });
    }
    return out;
  }

  World::World(fs::path game, fs::path cache) : m_impl(std::make_unique<Impl>()) {
    m_impl->game = std::move(game);
    m_impl->cache = std::move(cache);
    m_thread = std::thread([this] { run(); });
    SetThreadPriority(m_thread.native_handle(), THREAD_PRIORITY_BELOW_NORMAL);
  }

  World::~World() {
    { std::lock_guard lock(m_mutex); m_stop = true; }
    m_wake.notify_all();
    if (m_thread.joinable()) m_thread.join();
  }

  std::string World::error() const { std::lock_guard lock(m_mutex); return m_error; }

  void World::request(const View& view) {
    {
      std::lock_guard lock(m_mutex);
      if (m_viewSerial && view == m_view) return;
      m_view = view;
      ++m_viewSerial;
    }
    m_wake.notify_one();
  }

  void World::open(std::vector<LiveBuilding> now, bool reset) {
    std::lock_guard lock(m_mutex);
    if (!reset && now == m_open) return;
    m_resetBuildings |= reset;
    m_open = std::move(now);
    m_openChanged = true;
    m_wake.notify_one();
  }
  void World::report(const std::vector<RockDraw>& draws) {
    {
      std::lock_guard lock(m_mutex);
      if (m_rockDraws.size() > 1024) return;
      m_rockDraws.insert(m_rockDraws.end(), draws.begin(), draws.end());
    }
    m_wake.notify_one();
  }

  std::shared_ptr<const Selection> World::selection() const { std::lock_guard lock(m_mutex); return m_selection; }
  std::shared_ptr<const Model> World::model(uint32_t index) const {
    std::lock_guard lock(m_mutex);
    return index < m_models.size() ? m_models[index] : nullptr;
  }
  std::shared_ptr<const Biome> World::biome(int index) const {
    std::lock_guard lock(m_mutex);
    return index >= 0 && size_t(index) < m_biomes.size() ? m_biomes[index] : nullptr;
  }
  World::RegionMaps World::regionMaps(int region) const {
    std::lock_guard lock(m_mutex);
    return region >= 0 && region < regionCount * regionCount ? m_regions[region] : RegionMaps {};
  }
  std::string World::blendMap() const { std::lock_guard lock(m_mutex); return m_blendMap; }
  World::Stats World::stats() const { std::lock_guard lock(m_mutex); return m_stats; }

  void World::run() {
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point start) { return std::chrono::duration<float, std::milli>(Clock::now() - start).count(); };
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Impl& impl = *m_impl;
    constexpr int zones = zoneCount * zoneCount;
    // Smallest size kept in each built zone, per family.
    std::vector<std::array<float, FamilyCount>> built(zones);
    for (auto& b : built) b.fill(kNever);
    std::unordered_map<int, std::shared_ptr<const Cell>> cells;
    Selector selector;
    try {
      const auto start = Clock::now();
      impl.load();
      { std::lock_guard lock(m_mutex); m_stats.loadMs = ms(start); m_blendMap = impl.blendCopy; }
      m_state.store(State::Ready, std::memory_order_release);
      uint64_t selected = 0, listed = 0;
      bool changed = false; // zones built since the last selection
      bool sitesPending = false;
      auto lastSites = Clock::now() - std::chrono::hours(1);
      auto lastTowns = lastSites;
      auto lastSelection = Clock::now();
      std::vector<std::pair<float, int>> work; // nearest last
      std::vector<RockDraw> draws;
      std::vector<LiveBuilding> open;
      bool opening = false, resetBuildings = false;
      std::set<std::tuple<int, int, uint32_t, int, size_t>> solved;
      View view, asked;
      for (;;) {
        uint64_t serial;
        {
          std::unique_lock lock(m_mutex);
          auto ready = [&] { return m_stop || (m_viewSerial && (m_viewSerial != selected || !work.empty() || changed || sitesPending || !m_rockDraws.empty() || m_openChanged)); };
          // Building state follows the save, which changes without a request.
          if (m_viewSerial && (m_view.range[Buildings] > 0 || readTowns.load(std::memory_order_acquire))) m_wake.wait_for(lock, std::chrono::seconds(1), ready);
          else m_wake.wait(lock, ready);
          if (m_stop) break;
          view = asked = m_view;
          serial = m_viewSerial;
          draws = std::exchange(m_rockDraws, {});
          if ((opening = std::exchange(m_openChanged, false))) open = m_open;
          resetBuildings = std::exchange(m_resetBuildings, false);
        }
        impl.raise(view);
        if (resetBuildings) {
          impl.live.clear();
          lastSites = Clock::now() - std::chrono::hours(1);
          changed = true;
        }
        if (opening && impl.openBuildings(open)) changed = true;
        if (const auto read = readTowns.load(std::memory_order_acquire); read && ms(lastTowns) > 1000.f) {
          lastTowns = Clock::now();
          std::vector<LiveTown> now;
          if (!read(now)) now.clear();
          const auto stale = impl.updateTowns(std::move(now));
          for (int zone : stale) if (cells.count(zone)) built[zone].fill(kNever);
          if (!stale.empty()) { listed = 0; solved.clear(); }
        }
        for (const auto& draw : draws) {
          // The same draw is worth another look only once more rocks are known.
          if (!solved.insert({ draw.pageX, draw.pageZ, draw.indices, draw.region, impl.rocksKnown.size() }).second) continue;
          const auto replaced = impl.learn(draw);
          if (replaced.empty()) continue;
          RegionMaps maps = regionMaps(draw.region);
          if (maps.colour.empty()) maps = impl.maps(draw.region);
          std::lock_guard lock(m_mutex);
          m_regions[draw.region].colour = std::move(maps.colour);
          m_regions[draw.region].overlay = std::move(maps.overlay);
          for (uint32_t index : replaced) if (index < m_models.size()) m_models[index] = impl.models[index];
          changed = true;
        }
        if (solved.size() > 8192) solved.clear();
        const float scale = view.focal > 0 && view.pixels > 0 ? view.focal / view.pixels : 0.f;
        // Smallest useful object of a family at this distance.
        const float leastScale = std::max(scale, view.focal / Selector::leastPixels);
        auto needed = [&](float distance, int family) {
          const float range = view.range[family], from = std::max(distance - view.slack, 0.f);
          if (view.least && range > 1.f && (family == Vegetation || family == Rocks) && distance <= Selector::leastReach * impl.foliageRange * 8000.f)
            return leastScale > 0 ? from / leastScale : 0.f;
          if (distance > range || !(range > 0)) return kNever;
          return scale > 0 ? from / scale : 0.f;
        };
        if (listed != serial) {
          listed = serial;
          work.clear();
          const float range = std::max(*std::max_element(view.range.begin(), view.range.begin() + Buildings),
            view.least ? Selector::leastReach * impl.foliageRange * 8000.f : 0.f);
          for (int i = 0; i < zones; ++i) {
            const float distance = zoneDistance(i, view.x, view.z);
            bool stale = false;
            for (int f = 0; f < Buildings; ++f) stale |= needed(distance, f) < built[i][f];
            if (stale) work.push_back({ distance, i });
            else if (distance > range + 2 * zoneSize && cells.erase(i)) built[i].fill(kNever);
          }
          std::sort(work.begin(), work.end(), std::greater<>());
        }
        if (selected != serial || sitesPending || ms(lastSites) > 1000.f) {
          const auto begin = Clock::now();
          if (impl.updateBuildings(view, 4, sitesPending)) changed = true;
          if (impl.readSettings()) {
            m_smallPartRange.store(impl.objectRange, std::memory_order_relaxed);
            m_foliageRange.store(impl.foliageRange, std::memory_order_relaxed);
            changed = true;
            if (asked.least) { // the zones to build follow these settings
              view = asked;
              impl.raise(view);
              listed = 0;
            }
          }
          lastSites = Clock::now();
          uint32_t count = 0;
          for (const auto& zone : impl.zones) count += uint32_t(zone.second.buildings.size());
          std::lock_guard lock(m_mutex);
          for (size_t m = m_models.size(); m < impl.models.size(); ++m) m_models.push_back(impl.models[m]);
          m_stats.buildings = count;
          m_stats.buildingMs = ms(begin);
        }
        // Zones near the camera come first, then a selection, then the rest.
        const bool urgent = !work.empty() && work.back().first < zoneSize;
        if (!urgent && (selected != serial || (changed && (work.empty() || ms(lastSelection) > 200.f)))) {
          const auto begin = Clock::now();
          auto result = std::const_pointer_cast<Selection>(selector.run(view, impl.models, uint32_t(impl.kinds.size()), impl.foliageRange, cells));
          result->complete = work.empty() ? kNever : work.back().first;
          result->structures = impl.collect(view);
          result->live = impl.fromMemory;
          impl.selectGrass(view, *result);
          impl.selectGround(view, *result);
          changed = impl.grassPending || impl.groundPending;
          impl.editCoverage();
          impl.coverageShared = true;
          result->coverage = impl.coverage;
          // The same native shaders serve landmarks and whole pages of scatter.
          // While an unsupported page is in native reach, keep its draws together.
          for (const auto& entry : cells) {
            const auto& cell = *entry.second;
            if (!cell.nativeScatter && !cell.nativeFeature) continue;
            const float distance = zoneDistance(entry.first, view.x, view.z) - view.slack;
            if ((cell.nativeScatter && distance <= Selector::leastReach * impl.foliageRange * 8000.f + zoneSize)
                || (cell.nativeFeature && distance <= 10.f * impl.viewDistance + zoneSize)) {
              result->coverage.reset();
              break;
            }
          }
          for (const auto& b : result->structures->buildings) result->parts[Buildings] += uint32_t(b->parts.size());
          selected = serial;
          uint32_t stored = 0;
          for (const auto& entry : cells) stored += entry.second->count();
          std::lock_guard lock(m_mutex);
          for (uint32_t index : std::exchange(impl.replacedModels, {})) if (index < m_models.size()) m_models[index] = impl.models[index];
          for (size_t m = m_models.size(); m < impl.models.size(); ++m) m_models.push_back(impl.models[m]);
          for (size_t b = m_biomes.size(); b < impl.biomeSets.size(); ++b) m_biomes.push_back(impl.biomeSets[b]);
          for (auto& entry : std::exchange(impl.newMaps, {})) {
            auto& known = m_regions[entry.first];
            if (!entry.second.colour.empty()) { known.colour = entry.second.colour; known.overlay = entry.second.overlay; }
            if (!entry.second.fineColour.empty()) { known.fineColour = entry.second.fineColour; known.fineOverlay = entry.second.fineOverlay; }
          }
          m_selection = std::move(result);
          m_stats.selectMs = ms(begin);
          m_stats.placements = stored;
          lastSelection = Clock::now();
          continue;
        }
        if (work.empty()) continue;
        const auto [distance, index] = work.back();
        work.pop_back();
        // Build ahead by a zone and a half, or every step would redo the ring.
        std::array<float, FamilyCount> minimum;
        minimum[Buildings] = kNever;
        for (int f = 0; f < Buildings; ++f) minimum[f] = needed(std::max(0.f, distance - 1.5f * zoneSize), f);
        const auto begin = Clock::now();
        std::shared_ptr<const Cell> cell = impl.build(index % zoneCount, index / zoneCount, minimum);
        std::set<int> regions;
        for (const auto& list : cell->items)
          for (const auto& p : list) if (impl.models[p.model]->region >= 0) regions.insert(impl.models[p.model]->region);
        std::vector<std::pair<int, RegionMaps>> maps;
        for (int region : regions) {
          { std::lock_guard lock(m_mutex); if (!m_regions[region].colour.empty()) continue; }
          maps.emplace_back(region, impl.maps(region));
        }
        built[index] = minimum;
        cells[index] = std::move(cell);
        changed = true;
        std::lock_guard lock(m_mutex);
        for (size_t m = m_models.size(); m < impl.models.size(); ++m) m_models.push_back(impl.models[m]);
        for (size_t b = m_biomes.size(); b < impl.biomeSets.size(); ++b) m_biomes.push_back(impl.biomeSets[b]);
        for (auto& entry : maps) { m_regions[entry.first].colour = std::move(entry.second.colour); m_regions[entry.first].overlay = std::move(entry.second.overlay); }
        m_stats.cells = uint32_t(cells.size());
        m_stats.models = uint32_t(m_models.size());
        m_stats.zonesPending = uint32_t(work.size());
        m_stats.zoneMs = ms(begin);
      }
    } catch (const std::exception& e) {
      { std::lock_guard lock(m_mutex); m_error = e.what(); m_selection.reset(); }
      m_state.store(State::Failed, std::memory_order_release);
    }
    if (SUCCEEDED(com)) CoUninitialize();
  }
}
