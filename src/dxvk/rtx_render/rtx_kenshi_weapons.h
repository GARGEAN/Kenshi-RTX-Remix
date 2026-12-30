#pragma once

// Kenshi's weapons come without metal maps: blades, guards, pommels and scabbard
// bands are as dull as the leather next to them. This makes the missing maps from
// each weapon's own picture while the game runs. Nothing is written to disk and
// nothing in the game changes.
//
// All melee weapons share one layout: the blade on the left, the handle and below
// it the metal fittings in the middle, the scabbard and below it its metal bands on
// the right. What is metal there differs by picture, see areas(). Only the game's
// own pictures are changed: a weapon retextured by a mod is left alone.
//
// CPU only, so it can be tested offline.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace dxvk::kenshi_weapons {

  struct Picture {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> rgba;
  };
  inline size_t pictureBytes(uint32_t width, uint32_t height) { return size_t((width + 3) / 4) * ((height + 3) / 4) * 16; } // BC3

  // ---- Block compression --------------------------------------------------------

  inline void unpack565(uint16_t c, int (&out)[3]) {
    const int r = c >> 11, g = (c >> 5) & 63, b = c & 31;
    out[0] = r << 3 | r >> 2; out[1] = g << 2 | g >> 4; out[2] = b << 3 | b >> 2;
  }
  inline void colourPalette(uint16_t a, uint16_t b, int (&p)[4][3]) {
    unpack565(a, p[0]); unpack565(b, p[1]);
    for (int c = 0; c < 3; ++c) { p[2][c] = (2 * p[0][c] + p[1][c] + 1) / 3; p[3][c] = (p[0][c] + 2 * p[1][c] + 1) / 3; }
  }
  inline void valuePalette(uint8_t a, uint8_t b, int (&p)[8]) {
    p[0] = a; p[1] = b;
    if (a > b) for (int i = 1; i < 7; ++i) p[i + 1] = ((7 - i) * a + i * b + 3) / 7;
    else { for (int i = 1; i < 5; ++i) p[i + 1] = ((5 - i) * a + i * b + 2) / 5; p[6] = 0; p[7] = 255; }
  }

  inline Picture decode(const uint8_t* data, uint32_t width, uint32_t height) {
    Picture out { width, height, {} };
    out.rgba.resize(size_t(width) * height * 4);
    for (uint32_t by = 0; by < height; by += 4) for (uint32_t bx = 0; bx < width; bx += 4, data += 16) {
      uint16_t a, b; uint32_t bits; uint64_t values = 0;
      std::memcpy(&a, data + 8, 2); std::memcpy(&b, data + 10, 2); std::memcpy(&bits, data + 12, 4); std::memcpy(&values, data + 2, 6);
      int p[4][3], v[8];
      colourPalette(a, b, p);
      valuePalette(data[0], data[1], v);
      for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t x = bx + i % 4, y = by + i / 4;
        if (x >= width || y >= height) continue;
        uint8_t* t = &out.rgba[(size_t(y) * width + x) * 4];
        for (int c = 0; c < 3; ++c) t[c] = uint8_t(p[bits >> (2 * i) & 3][c]);
        t[3] = uint8_t(v[values >> (3 * i) & 7]);
      }
    }
    return out;
  }

  inline void encodeValues(const uint8_t (&px)[16], uint8_t* out) {
    const auto ends = std::minmax_element(px, px + 16);
    const uint8_t low = *ends.first, high = *ends.second;
    out[0] = high; out[1] = low;
    uint64_t bits = 0;
    if (high != low) {
      int p[8];
      valuePalette(high, low, p);
      for (int i = 0; i < 16; ++i) {
        int best = 0, error = 1 << 20;
        for (int k = 0; k < 8; ++k) if (const int e = std::abs(p[k] - px[i]); e < error) { error = e; best = k; }
        bits |= uint64_t(best) << (3 * i);
      }
    }
    std::memcpy(out + 2, &bits, 6);
  }

  inline void encodeColour(const uint8_t (&px)[16][4], uint8_t* out) {
    float mean[3] {}, spread[6] {};
    for (const auto& t : px) for (int c = 0; c < 3; ++c) mean[c] += t[c] / 16.f;
    for (const auto& t : px) {
      const float r = t[0] - mean[0], g = t[1] - mean[1], b = t[2] - mean[2];
      spread[0] += r * r; spread[1] += r * g; spread[2] += r * b; spread[3] += g * g; spread[4] += g * b; spread[5] += b * b;
    }
    float axis[3] = { .299f, .587f, .114f };
    for (int n = 0; n < 6; ++n) {
      const float x = axis[0] * spread[0] + axis[1] * spread[1] + axis[2] * spread[2];
      const float y = axis[0] * spread[1] + axis[1] * spread[3] + axis[2] * spread[4];
      const float z = axis[0] * spread[2] + axis[1] * spread[4] + axis[2] * spread[5];
      const float most = std::max({ std::abs(x), std::abs(y), std::abs(z) });
      if (most < 1e-4f) break;
      axis[0] = x / most; axis[1] = y / most; axis[2] = z / most;
    }
    const float size = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
    float low = 1e9f, high = -1e9f;
    for (const auto& t : px) {
      const float at = ((t[0] - mean[0]) * axis[0] + (t[1] - mean[1]) * axis[1] + (t[2] - mean[2]) * axis[2]) / size;
      low = std::min(low, at); high = std::max(high, at);
    }
    float ends[2][3];
    for (int c = 0; c < 3; ++c) { ends[0][c] = mean[c] + axis[c] * high; ends[1][c] = mean[c] + axis[c] * low; }
    const auto pack = [](const float (&v)[3]) {
      const auto part = [](float x, float top) { return uint16_t(std::clamp(x / 255.f * top + .5f, 0.f, top)); };
      return uint16_t(part(v[0], 31.f) << 11 | part(v[1], 63.f) << 5 | part(v[2], 31.f));
    };
    int least = INT32_MAX;
    for (int round = 0; round < 3; ++round) {
      uint16_t a = pack(ends[0]), b = pack(ends[1]);
      if (a < b) { std::swap(a, b); std::swap(ends[0], ends[1]); }
      int p[4][3];
      colourPalette(a, b, p);
      uint32_t bits = 0;
      int total = 0;
      static constexpr float share[4] = { 1.f, 0.f, 2.f / 3.f, 1.f / 3.f };
      float aa = 0.f, ab = 0.f, bb = 0.f, ax[3] {}, bx[3] {};
      for (int i = 0; i < 16; ++i) {
        int best = 0, error = INT32_MAX;
        for (int k = 0; k < 4; ++k) {
          const int r = p[k][0] - px[i][0], g = p[k][1] - px[i][1], u = p[k][2] - px[i][2];
          if (const int e = r * r + g * g + u * u; e < error) { error = e; best = k; }
        }
        bits |= uint32_t(best) << (2 * i);
        total += error;
        const float s = share[best], t = 1.f - s;
        aa += s * s; ab += s * t; bb += t * t;
        for (int c = 0; c < 3; ++c) { ax[c] += s * px[i][c]; bx[c] += t * px[i][c]; }
      }
      if (total < least) {
        least = total;
        std::memcpy(out, &a, 2); std::memcpy(out + 2, &b, 2); std::memcpy(out + 4, &bits, 4);
      }
      const float det = aa * bb - ab * ab;
      if (!total || std::abs(det) < 1e-4f) break;
      for (int c = 0; c < 3; ++c) {
        ends[0][c] = (ax[c] * bb - bx[c] * ab) / det;
        ends[1][c] = (bx[c] * aa - ax[c] * ab) / det;
      }
    }
  }

  // ---- What is metal --------------------------------------------------------------

  enum Kind : uint8_t { Blade, Fitting, Band, Sheet, Rivet, Ranger, Eagle, Tooth, Spring, Untouched };
  struct Area { Kind kind; int x0, y0, x1, y1; }; // for 1024 texels. Rivets: centre and radius
  constexpr int kRanger = 16, kEagle = 17, kTooth = 18, kSpring = 19, kRecipes = 19;

  // Files the recipes were made for. 1 to 15 are the grades from rusted junk to Meitou.
  inline std::string fileOf(int recipe) {
    static const char* const bows[] = { "Crossbow01_DIF_HI", "Eagles_Cross_DIF_HI", "Tooth-Pick_DIF_HI", "Spring-Bat_DIF_HI" };
    if (recipe >= kRanger) return std::string("data/items/materials/") + bows[recipe - kRanger] + ".dds";
    return std::string("data/items/weapons/tex/") + char('0' + recipe / 10) + char('0' + recipe % 10) + "_HI.dds";
  }

  // The game's own pictures, by the content of each of their levels: it may load
  // them without the finest ones. A picture changed by a mod is not among them.
  constexpr uint32_t kSmallest = 32;
  inline uint64_t contentOf(const uint8_t* data, size_t bytes) {
    uint64_t h = 0xcbf29ce484222325ull ^ bytes;
    for (; bytes >= 8; bytes -= 8, data += 8) { uint64_t v; std::memcpy(&v, data, 8); h = (h ^ v) * 0x100000001b3ull; h ^= h >> 32; }
    return h;
  }
  inline std::unordered_map<uint64_t, int> readPictures(const std::filesystem::path& game) {
    std::unordered_map<uint64_t, int> out;
    for (int recipe = 1; recipe <= kRecipes; ++recipe) {
      std::ifstream file(game / fileOf(recipe), std::ios::binary);
      uint32_t header[32] {};
      if (!file.read(reinterpret_cast<char*>(header), sizeof(header)) || header[0] != 0x20534444u || header[21] != 0x35545844u) continue; // DXT5
      std::vector<uint8_t> data;
      for (uint32_t size = header[4], level = 0; header[3] == header[4] && size <= 4096 && size >= kSmallest && level < std::max(header[7], 1u); ++level, size /= 2) {
        data.resize(pictureBytes(size, size));
        if (!file.read(reinterpret_cast<char*>(data.data()), std::streamsize(data.size()))) break;
        out.emplace(contentOf(data.data(), data.size()), recipe);
      }
    }
    return out;
  }

  inline std::vector<Area> areas(int recipe) {
    constexpr Area blade { Blade, 0, 0, 384, 1024 }, fitting { Fitting, 405, 594, 705, 1024 }, band { Band, 707, 892, 1024, 1024 };
    constexpr Area sheath { Sheet, 707, 0, 1024, 892 }, handle { Sheet, 405, 0, 707, 594 }; // rusted sheet metal on some
    constexpr Area trim { Sheet, 352, 256, 404, 594 }, strip { Fitting, 352, 594, 404, 1024 };
    std::vector<Area> out;
    switch (recipe) {
    case 1: out = { blade }; break;
    case 2: out = { blade, sheath, handle }; break;
    case 3: out = { blade, sheath, handle, band }; break;
    case 4: out = { blade, band }; break;
    case 6: out = { blade, sheath, band }; break;
    case 9: out = { blade, fitting, band, sheath, trim, strip }; break;
    case 10: out = { blade, fitting, trim, strip }; break; // its band is wood
    case 11: out = { blade, fitting, band, trim, strip }; break;
    case 5: case 7: case 8: case 12: case 13: case 14: case 15: out = { blade, fitting, band }; break;
    case kRanger: out = { { Ranger, 0, 0, 1024, 1024 }, { Untouched, 620, 78, 838, 132 }, { Untouched, 196, 358, 408, 406 }, { Untouched, 986, 524, 1024, 1016 } }; break;
    case kEagle: out = { { Eagle, 0, 0, 1024, 1024 }, { Untouched, 209, 966, 890, 1024 } }; break;
    case kTooth: out = { { Tooth, 0, 0, 1024, 1024 }, { Untouched, 0, 904, 522, 1024 } }; break;
    case kSpring: out = { { Spring, 0, 0, 1024, 1024 } }; break;
    }
    if (recipe == 8) for (int x : { 776, 905 }) for (int y : { 74, 281, 521, 757 }) out.push_back({ Rivet, x, y, 10, 0 });
    if (recipe == 9 || recipe == 11 || recipe == 12)
      for (const auto& at : { std::pair(503, 11), std::pair(439, 236), std::pair(564, 238), std::pair(560, 477) }) out.push_back({ Rivet, at.first, at.second, 9, 0 });
    return out;
  }

  struct Finish { float bright, rougher, contrast; }; // how much of the painted contrast stays
  inline Finish finishOf(Kind kind) {
    static constexpr Finish all[] = { { .45f, 0.f, .75f }, { .27f, .10f, .8f }, { .24f, .18f, .8f }, { .24f, .22f, .8f }, { .45f, .05f, .6f },
      { .28f, .05f, .8f }, { .36f, .05f, .8f }, { .13f, .05f, .8f }, { .24f, .05f, .8f } };
    return all[kind];
  }
  // Roughness of a clean place.
  inline float cleanOf(int recipe) {
    static constexpr float all[] = { .40f, .52f, .50f, .48f, .45f, .42f, .40f, .38f, .36f, .30f, .27f, .25f, .21f, .18f, .16f, .13f, .40f, .34f, .36f, .32f };
    return all[recipe];
  }
  // Rust, wood and leather are brown: (red - blue) / brightest channel, from metal to not metal.
  inline std::pair<float, float> brownOf(int recipe, Kind kind) {
    switch (recipe) {
    case kTooth: return { .45f, .65f };
    case kSpring: return { .24f, .30f };
    case kRanger: return { .26f, .38f };
    case kEagle: return { .20f, .28f };
    case 1: return { .32f, .44f };
    case 6: case 7: case 8: if (kind == Blade) return { .28f, .46f };
    }
    return { .24f, .35f };
  }

  // ---- Polishing --------------------------------------------------------------------

  struct Settings {
    float strength = 1.f; // 0: as the game has it, 1: polished, 2: like new
    float gain = 1.f;     // what the renderer multiplies the gloss by
    bool operator==(const Settings& o) const { return strength == o.strength && gain == o.gain; }
  };
  struct Polished {
    uint32_t width = 0, height = 0;                 // 0: nothing to polish
    uint32_t metalWidth = 0, metalHeight = 0;       // of armour only: its metal comes in a dye mask, BC1
    std::vector<std::vector<uint8_t>> colour, metal; // BC3 with the gloss in alpha, and BC4, each with all mips
    std::vector<uint8_t> rgba, metalness;           // the finest level uncompressed, for tests
  };

  struct Curves {
    float linear[256];
    uint8_t encoded[4097]; // by square root
    Curves() {
      for (int i = 0; i < 256; ++i) { const float v = float(i) / 255.f; linear[i] = v <= .04045f ? v / 12.92f : std::pow((v + .055f) / 1.055f, 2.4f); }
      for (int i = 0; i <= 4096; ++i) {
        const float v = float(i) / 4096.f * float(i) / 4096.f;
        encoded[i] = uint8_t(std::clamp((v <= .0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.f / 2.4f) - .055f) * 255.f + .5f, 0.f, 255.f));
      }
    }
    uint8_t encode(float v) const { return encoded[int(std::sqrt(std::clamp(v, 0.f, 1.f)) * 4096.f + .5f)]; }
  };
  inline const Curves& curves() { static const Curves c; return c; }
  inline float ramp(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
  }

  inline void polishFinest(const Picture& p, int recipe, const Settings& settings, Polished& out) {
    const auto& curve = curves();
    const int w = int(p.width), h = int(p.height);
    const float share = std::clamp(settings.strength, 0.f, 1.f), extra = std::clamp(settings.strength - 1.f, 0.f, 1.f);
    out.rgba = p.rgba;
    out.metalness.assign(size_t(w) * h, 0);
    const auto texel = [&](int x, int y) { return &p.rgba[(size_t(y) * w + x) * 4]; };
    const auto light = [&](const uint8_t* t) { return .2126f * curve.linear[t[0]] + .7152f * curve.linear[t[1]] + .0722f * curve.linear[t[2]]; };
    const auto brown = [&](int x, int y) {
      int sum[3] {};
      for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
        const uint8_t* t = texel(std::clamp(x + dx, 0, w - 1), std::clamp(y + dy, 0, h - 1));
        for (int c = 0; c < 3; ++c) sum[c] += t[c];
      }
      return float(sum[0] - sum[2]) / std::max(float(std::max({ sum[0], sum[1], sum[2] })), .02f * 9.f * 255.f);
    };
    bool any = false;
    std::vector<float> amount;
    for (const Area& area : areas(recipe)) {
      const float scale = float(w) / 1024.f;
      int x0 = area.x0 * w / 1024, y0 = area.y0 * h / 1024, x1 = area.x1 * w / 1024, y1 = area.y1 * h / 1024;
      if (area.kind == Untouched) {
        for (int y = y0; y < y1; ++y) {
          std::memcpy(&out.rgba[(size_t(y) * w + x0) * 4], texel(x0, y), size_t(x1 - x0) * 4);
          std::memset(&out.metalness[size_t(y) * w + x0], 0, size_t(x1 - x0));
        }
        continue;
      }
      const float centreX = float(area.x0) * scale, centreY = float(area.y0) * scale, radius = float(area.x1) * scale;
      if (area.kind == Rivet) {
        const int reach = int(std::ceil(radius)) + 2;
        x0 = std::max(int(centreX) - reach, 0); x1 = std::min(int(centreX) + reach, w);
        y0 = std::max(int(centreY) - reach, 0); y1 = std::min(int(centreY) + reach, h);
      }
      // What is metal, and how light and glossy that is.
      const auto range = brownOf(recipe, area.kind);
      amount.assign(size_t(x1 - x0) * (y1 - y0), 0.f);
      std::array<uint32_t, 4097> lights {};
      std::array<uint32_t, 256> glosses {};
      uint32_t count = 0;
      size_t at = 0;
      for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x, ++at) {
        const uint8_t* t = texel(x, y);
        const float m = area.kind == Rivet ? std::clamp(radius + .5f - std::hypot(float(x) - centreX, float(y) - centreY), 0.f, 1.f)
          : 1.f - ramp(range.first, range.second, brown(x, y));
        amount[at] = m;
        const float l = light(t);
        if (m <= .5f || l <= .004f) continue;
        ++lights[int(std::sqrt(l) * 4096.f + .5f)];
        ++glosses[t[3]];
        ++count;
      }
      if (count < 30) continue;
      any = true;
      const auto place = [&](const auto& bins, float part) {
        uint32_t left = uint32_t(part * float(count));
        size_t i = 0;
        while (i + 1 < bins.size() && bins[i] <= left) left -= bins[i++];
        return float(i);
      };
      const float middle = place(lights, .5f) / 4096.f, ref = std::max(middle * middle, .002f);
      const float dull = place(glosses, .05f) / 255.f, glossy = place(glosses, .95f) / 255.f;
      const Finish finish = finishOf(area.kind);
      const float keptTint = area.kind == Sheet ? .6f : .35f;
      at = 0;
      for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x, ++at) {
        const float m = amount[at] * share;
        if (m < 1.f / 512.f) continue;
        const uint8_t* t = texel(x, y);
        uint8_t* o = &out.rgba[(size_t(y) * w + x) * 4];
        const float l = light(t), q = float(t[3]) / 255.f;
        const float level = std::clamp(finish.bright * std::pow(l / ref, finish.contrast), finish.bright * .25f, .80f);
        for (int c = 0; c < 3; ++c) {
          const float own = curve.linear[t[c]];
          const float steel = std::clamp((1.f + (own / std::max(l, 1e-3f) - 1.f) * keptTint) * level, 0.f, .9f);
          o[c] = curve.encode(own + (steel - own) * m);
        }
        const float worn = glossy - dull > .03f ? std::clamp((q - dull) / (glossy - dull), 0.f, 1.f) : std::clamp(.5f + (l / ref - 1.f) * .5f, 0.f, 1.f);
        float rough = std::clamp(cleanOf(recipe) + finish.rougher + .20f * (1.f - worn), .10f, .85f);
        rough = std::max(rough * (1.f - .5f * extra), .06f);
        const float gloss = std::min((1.f - rough) / std::max(settings.gain, .05f), 1.f);
        o[3] = uint8_t(std::clamp((q + (gloss - q) * m) * 255.f + .5f, 0.f, 255.f));
        uint8_t& made = out.metalness[size_t(y) * w + x];
        made = std::max(made, uint8_t(m * 255.f + .5f));
      }
    }
    if (any) { out.width = p.width; out.height = p.height; }
  }

  // original: the picture as it was, to keep what is not metal exactly as it was.
  inline void compress(const Picture& p, const uint8_t* original, Polished& out) {
    const auto& curve = curves();
    uint32_t w = out.width, h = out.height;
    std::vector<float> fine, half;
    for (uint32_t level = 0;; ++level) {
      const uint32_t across = (w + 3) / 4, down = (h + 3) / 4;
      auto& colour = out.colour.emplace_back(size_t(across) * down * 16);
      auto& metal = out.metal.emplace_back(size_t(across) * down * 8);
      for (uint32_t by = 0; by < down; ++by) for (uint32_t bx = 0; bx < across; ++bx) {
        uint8_t px[16][4], alpha[16], m[16];
        bool same = level == 0;
        for (uint32_t i = 0; i < 16; ++i) {
          const size_t at = size_t(std::min(by * 4 + i / 4, h - 1)) * w + std::min(bx * 4 + i % 4, w - 1);
          if (!level) {
            std::memcpy(px[i], &out.rgba[at * 4], 4);
            m[i] = out.metalness[at];
            same = same && !m[i] && !std::memcmp(px[i], &p.rgba[at * 4], 4);
          } else {
            const float* t = &fine[at * 5];
            for (int c = 0; c < 3; ++c) px[i][c] = curve.encode(t[c]);
            px[i][3] = uint8_t(t[3] + .5f); m[i] = uint8_t(t[4] + .5f);
          }
          alpha[i] = px[i][3];
        }
        const size_t block = size_t(by) * across + bx;
        if (same) std::memcpy(&colour[block * 16], original + block * 16, 16);
        else { encodeValues(alpha, &colour[block * 16]); encodeColour(px, &colour[block * 16 + 8]); }
        encodeValues(m, &metal[block * 8]);
      }
      if (w == 1 && h == 1) break;
      const uint32_t nw = std::max(1u, w / 2), nh = std::max(1u, h / 2);
      half.assign(size_t(nw) * nh * 5, 0.f);
      for (uint32_t y = 0; y < nh; ++y) for (uint32_t x = 0; x < nw; ++x) for (uint32_t k = 0; k < 4; ++k) {
        const size_t at = size_t(std::min(y * 2 + k / 2, h - 1)) * w + std::min(x * 2 + k % 2, w - 1);
        float* o = &half[(size_t(y) * nw + x) * 5];
        if (!level) {
          const uint8_t* t = &out.rgba[at * 4];
          for (int c = 0; c < 3; ++c) o[c] += .25f * curve.linear[t[c]];
          o[3] += .25f * float(t[3]); o[4] += .25f * float(out.metalness[at]);
        } else for (int c = 0; c < 5; ++c) o[c] += .25f * fine[at * 5 + c];
      }
      fine.swap(half);
      w = nw; h = nh;
    }
  }

  inline Polished polish(const uint8_t* data, uint32_t width, uint32_t height, int recipe, const Settings& settings) {
    Polished out;
    const Picture p = decode(data, width, height);
    polishFinest(p, recipe, settings, out);
    if (out.width) compress(p, data, out);
    return out;
  }
}
