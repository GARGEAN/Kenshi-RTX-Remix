#pragma once

// Does for armour, helmets, prosthetic limbs, skeletons and the chain shirts painted on the body what
// rtx_kenshi_weapons.h does for weapons. Every picture has its own layout, so the metal places were marked by hand
// (rtx_kenshi_armour_marks.inl); rust inside them is told apart by its colour.
//
// The game gets the metal of these from the blue channel of the dye mask, whose red and green say where the dyes go.
// What is dyed is paint, not metal, so an item gets another set of maps with a dye mask than without. Skeletons and
// chain shirts belong to the character shader, which knows no metal; its masks carry ours in blue all the same
// (dress() in the .inl). Pictures and masks changed by a mod are left alone.
//
// CPU only, so it can be tested offline.

#include "rtx_kenshi_weapons.h"

namespace dxvk::kenshi_weapons {
#include "rtx_kenshi_armour_marks.inl"

  struct ArmourKind { float bright, rougher, contrast, tint, brownFrom, brownTo; };
  // Plates, chain mail, chain links, cage bars, limbs, and what is metal whatever
  // the mask says. Brown as in brownOf().
  static constexpr ArmourKind kArmourKinds[] = {
    { .27f, .00f, .8f, .45f, .26f, .42f }, { .30f, .08f, .8f, .40f, .30f, .55f }, { .15f, .05f, .8f, .40f, .30f, .50f },
    { .13f, .08f, .7f, .50f, .60f, .90f }, { .26f, .02f, .8f, .50f, .24f, .42f }, { .20f, .04f, .8f, .50f, .24f, .42f } };
  constexpr uint8_t kBare = 6; // its number in the marks

  enum class Part : uint8_t { Item, Body, Head, Shirt }; // as what the game draws a picture

  struct Armour {
    const char* file; int mask, marks;
    float bright, clean;              // of the kind's brightness, and the roughness of a clean place
    float brownFrom = 0, brownTo = 0; // where it differs from the kind's
    Part part = Part::Item;
  };
  static constexpr const char* kMasks[] = { "data/items/colormap_default.dds", // no dyes
    "data/items/armour/textures/samurai_masks_HI.dds", "data/items/armour/textures/Samurai6_masks_HI.dds", "data/items/armour/textures/barbarian_masks_HI.dds",
    "data/items/armour/textures/police_masks_HI.dds", "data/items/armour/textures/helmets_masks_HI.dds", "data/items/armour/textures/RagArmored_COL_HI.dds",
    "data/items/armour/textures/RobotMask_METAL_HI.dds",
    // Where the skin tone goes, on heads also the glowing eyes (green).
    "data/character/skins/robot/robot_mask2_HI.dds", "data/character/skins/robot/robot_mask_V1_HI.dds", "data/character/skins/robot/robot_mask_V2_HI.dds",
    "data/character/skins/robot/robot_mask_V3_HI.dds",
    "data/materials/white.dds", "data/items/colormap_all.dds" }; // everywhere: a body without a mask, a shirt that is dyed all over
  constexpr int kMaskWhite = 12, kMaskAll = 13;
  static constexpr Armour kArmour[] = {
    { "data/items/armour/samurai01/Samurai_d_HI.dds", 1, 0, 1.f, .36f },
    { "data/items/armour/samurai01/Samurai_RUSTED_DIF_HI.dds", 0, 0, .6f, .50f },
    { "data/items/armour/textures/Samurai6_D_HI.dds", 2, 1, 1.15f, .32f },
    { "data/items/armour/textures/Samurai6_dark_HI.dds", 2, 1, .32f, .32f },
    { "data/items/armour/textures/barbarian_d_plain_HI.dds", 3, 2, .95f, .42f },
    { "data/items/armour/textures/police_d_HI.dds", 4, 3, .75f, .40f },
    { "data/items/armour/textures/helmets_D_LO.dds", 5, 4, 1.05f, .34f },
    { "data/items/armour/textures/RagArmored_D_HI.dds", 6, 5, 1.f, .38f },
    { "data/items/armour/textures/Drifter1_D_HI.dds", 0, 6, .85f, .42f, .30f, .50f },
    { "data/items/armour/textures/Drifter2_pants_Light Armour_DIF_HI.dds", 0, 7, .85f, .34f },
    { "data/items/armour/textures/Tank_Iron-Clad_DIF_HI.dds", 0, 8, .45f, .40f, .34f, .62f },
    { "data/items/armour/textures/Hack Stopper_DIF_HI.dds", 0, 9, .60f, .38f, .45f, .65f },
    { "data/items/undershirt/Chain Vest ExtraBits+_ DIF_HI.dds", 0, 10, .4f, .38f, .14f, .28f },
    { "data/items/armour/textures/RobotMask_DIF_HI.dds", 7, 11, 1.1f, .30f },
    { "data/items/armour/textures/Assassin2_d_HI.dds", 0, 12, .85f, .40f },
    { "data/items/armour/textures/Drifter2_D_HI.dds", 0, 13, 1.f, .35f },
    { "data/items/armour/textures/Drifter3_D_HI.dds", 0, 14, .95f, .38f },
    { "data/items/undershirt/Hive_leather shirt_Belt-bit_DIF_HI.dds", 0, 15, 1.f, .32f },
    { "data/items/armour/textures/Haircut_Attachments.dds", 0, 16, 1.1f, .28f },
    { "data/items/armour/textures/dusthat_d_HI.dds", 0, 17, 1.f, .35f },
    { "data/items/armour/textures/Tagelmust_Chainmail_DIF_HI.dds", 0, 18, 1.f, .40f, .22f, .55f },
    { "data/items/armour/textures/Tagelmust_Chainmail_dark_DIF_HI.dds", 0, 18, .4f, .36f },
    { "data/character/skins/robot/Skeleton_MarkII_Limb-Replacer_DIF_HI.dds", 0, 19, 1.f, .32f, .22f, .38f },
    { "data/character/skins/robot/Robotic_Strong_Arm_DIF_HI.dds", 0, 20, 1.f, .36f },
    { "data/character/skins/robot/Replacement_RUNNER_Leg_DIF_HI.dds", 0, 21, 1.f, .36f },
    { "data/character/skins/robot/Robotic-Tough-Limbs_DIF_HI.dds", 0, 22, .9f, .38f, .50f, .70f },
    { "data/character/skins/robot/Robotic_Economy_Legs_DIF_HI.dds", 0, 23, .9f, .38f, .50f, .70f },
    { "data/character/skins/robot/robot_diffuse.dds", 8, 24, 1.f, .38f, .24f, .4f, Part::Body },
    { "data/character/skins/robot/Skeleton_MarkII_DIF_HI.dds", 12, 25, .91f, .32f, .55f, .75f, Part::Body },
    { "data/character/skins/robot/FaceRobot_V1_DIF_HI.dds", 9, 26, 1.1f, .34f, .45f, .7f, Part::Head },
    { "data/character/skins/robot/FaceRobot_V2_DIF_HI.dds", 10, 27, 1.1f, .32f, .45f, .7f, Part::Head },
    { "data/character/skins/robot/FaceRobot_V3_DIF_HI.dds", 11, 28, 1.04f, .34f, .5f, .75f, Part::Head },
    { "data/items/undershirt/Male_undershirts02_chain_D_HI.dds", 13, 29, 1.f, .36f, 0.f, 0.f, Part::Shirt },
    { "data/items/undershirt/Female_undershirts02_chain_D_HI.dds", 13, 30, 1.f, .36f, 0.f, 0.f, Part::Shirt },
    { "data/items/undershirt/Male_undershirts01_chain_D_HI.dds", 13, 31, 1.f, .36f, 0.f, 0.f, Part::Shirt },
    { "data/items/undershirt/Female_undershirts01_chain_D_HI.dds", 13, 32, 1.f, .36f, 0.f, 0.f, Part::Shirt },
    { "data/items/undershirt/HIVE_ChainmailVest_DIF_HI.dds", 13, 33, .9f, .36f, 0.f, 0.f, Part::Shirt },
    { "data/items/undershirt/Male_undershirts02_chaindark_D_HI.dds", 13, 29, .35f, .36f, .6f, .85f, Part::Shirt },
    { "data/items/undershirt/Female_undershirts02_chaindark_D_HI.dds", 13, 30, .35f, .36f, .6f, .85f, Part::Shirt },
    { "data/items/undershirt/Male_undershirts01_chaindark_D_HI.dds", 13, 31, .35f, .36f, .6f, .85f, Part::Shirt },
    { "data/items/undershirt/Female_undershirts01_chaindark_D_HI.dds", 13, 32, .35f, .36f, .6f, .85f, Part::Shirt },
    { "data/items/undershirt/HIVE_ChainmailVest-Blackened_DIF_HI.dds", 13, 33, .35f, .36f, .6f, .85f, Part::Shirt },
  };

  // A picture's number: the weapon recipes, then the armour, then the masks.
  constexpr int kFirstArmour = 100, kArmourCount = int(std::size(kArmour)), kFirstMask = 200, kMaskCount = int(std::size(kMasks));
  inline bool isArmour(int picture) { return picture >= kFirstArmour && picture < kFirstArmour + kArmourCount; }
  inline bool isMask(int picture) { return picture >= kFirstMask; }
  inline std::string pathOf(int picture) {
    return isMask(picture) ? kMasks[picture - kFirstMask] : isArmour(picture) ? kArmour[picture - kFirstArmour].file : fileOf(picture);
  }

  // ---- The game's files -----------------------------------------------------------

  struct File {
    uint32_t type = 0, width = 0, height = 0; // type: 1, 3 or 5, as in DXT1
    std::vector<std::vector<uint8_t>> levels;
  };
  inline size_t levelBytes(uint32_t type, uint32_t width, uint32_t height) { return size_t((width + 3) / 4) * ((height + 3) / 4) * (type == 1 ? 8 : 16); }

  // Its levels from this width down, no finer ones. Empty if it is not as expected.
  inline File readFile(const std::filesystem::path& path, uint32_t width) {
    File out;
    std::ifstream file(path, std::ios::binary);
    uint32_t header[32] {};
    if (!file.read(reinterpret_cast<char*>(header), sizeof(header)) || header[0] != 0x20534444u || (header[21] & 0xffffffu) != 0x545844u) return out;
    out.type = (header[21] >> 24) - '0';
    uint32_t w = header[4], h = header[3];
    if ((out.type != 1 && out.type != 3 && out.type != 5) || !w || !h || w > 8192 || h > 8192) return {};
    for (uint32_t level = 0; level < std::max(header[7], 1u); ++level, w = std::max(w / 2, 1u), h = std::max(h / 2, 1u)) {
      const size_t bytes = levelBytes(out.type, w, h);
      if (w > width) { file.seekg(std::streamoff(bytes), std::ios::cur); continue; }
      std::vector<uint8_t> data(bytes);
      if (!file.read(reinterpret_cast<char*>(data.data()), std::streamsize(bytes))) break;
      if (out.levels.empty()) { out.width = w; out.height = h; }
      out.levels.push_back(std::move(data));
    }
    return out;
  }

  // The game's own pictures by the content of their levels, as in readPictures().
  // The finest are left out: with 200 MB they would delay the start of the game.
  constexpr uint32_t kLargestKnown = 512;
  inline void readArmourPictures(const std::filesystem::path& game, std::unordered_map<uint64_t, int>& out) {
    const auto add = [&](int picture) {
      const File file = readFile(game / pathOf(picture), kLargestKnown);
      for (size_t i = 0; i < file.levels.size() && (!i || (file.width >> i) >= kSmallest); ++i) out.emplace(contentOf(file.levels[i].data(), file.levels[i].size()), picture);
    };
    for (int i = 0; i < kArmourCount; ++i) add(kFirstArmour + i);
    for (int i = 0; i < kMaskCount; ++i) add(kFirstMask + i);
  }

  // ---- Marks ----------------------------------------------------------------------

  constexpr int kMarkSize = 512;
  // For each place the kind plus one, or 0.
  inline std::vector<uint8_t> unpackMarks(const Marks& marks) {
    std::vector<uint8_t> out(size_t(kMarkSize) * kMarkSize, 0);
    const uint8_t* at = marks.data; const uint8_t* const end = marks.data + marks.size;
    const auto next = [&]() -> uint32_t { return at < end ? *at++ : 0u; };
    uint32_t range = 0xffffffffu, code = 0;
    for (int i = 0; i < 5; ++i) code = code << 8 | next();
    for (const uint8_t kind : marks.kinds) {
      if (!kind) break;
      std::array<uint16_t, 1024> odds;
      odds.fill(2048);
      std::vector<uint8_t> rows(size_t(kMarkSize + 2) * (kMarkSize + 5), 0);
      for (int y = 0; y < kMarkSize; ++y) {
        const uint8_t* r2 = &rows[size_t(y) * (kMarkSize + 5)]; const uint8_t* r1 = r2 + kMarkSize + 5; uint8_t* row = &rows[size_t(y + 2) * (kMarkSize + 5)];
        for (int x = 0; x < kMarkSize; ++x) {
          uint16_t& p = odds[row[x + 1] | row[x] << 1 | r1[x] << 2 | r1[x + 1] << 3 | r1[x + 2] << 4 | r1[x + 3] << 5 | r1[x + 4] << 6 | r2[x + 1] << 7 | r2[x + 2] << 8 | r2[x + 3] << 9];
          const uint32_t bound = (range >> 12) * p;
          if (code < bound) { range = bound; p += (4096 - p) >> 4; }
          else { code -= bound; range -= bound; p -= p >> 4; row[x + 2] = 1; out[size_t(y) * kMarkSize + x] = kind; }
          while (range < 1u << 24) { range <<= 8; code = code << 8 | next(); }
        }
      }
    }
    return out;
  }

  // ---- Polishing --------------------------------------------------------------------

  inline Picture decodeLevel(uint32_t type, const uint8_t* data, uint32_t width, uint32_t height) {
    if (type == 5) return decode(data, width, height);
    Picture out { width, height, {} };
    out.rgba.resize(size_t(width) * height * 4);
    for (uint32_t by = 0; by < height; by += 4) for (uint32_t bx = 0; bx < width; bx += 4, data += type == 1 ? 8 : 16) {
      const uint8_t* colour = type == 1 ? data : data + 8;
      uint16_t a, b; uint32_t bits; uint64_t values = ~0ull;
      std::memcpy(&a, colour, 2); std::memcpy(&b, colour + 2, 2); std::memcpy(&bits, colour + 4, 4);
      if (type == 3) std::memcpy(&values, data, 8);
      int p[4][3];
      colourPalette(a, b, p);
      if (type == 1 && a <= b) for (int c = 0; c < 3; ++c) { p[2][c] = (p[0][c] + p[1][c]) / 2; p[3][c] = 0; }
      for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t x = bx + i % 4, y = by + i / 4;
        if (x >= width || y >= height) continue;
        uint8_t* t = &out.rgba[(size_t(y) * width + x) * 4];
        for (int c = 0; c < 3; ++c) t[c] = uint8_t(p[bits >> (2 * i) & 3][c]);
        t[3] = uint8_t((values >> (4 * i) & 15) * 17);
      }
    }
    return out;
  }

  // How much of a texel is metal, 0 to 255, and of which kind.
  struct Shares { std::vector<uint8_t> metal, kind; };

  inline Shares metalOf(const Picture& p, const Armour& armour, const Picture& dyes) {
    const int w = int(p.width), h = int(p.height);
    const auto marks = unpackMarks(kMarks[armour.marks]);
    Shares out;
    out.metal.assign(size_t(w) * h, 0); out.kind.assign(size_t(w) * h, 0);
    for (int y = 0; y < h; ++y) {
      const float v = (float(y) + .5f) * kMarkSize / float(h) - .5f; const int v0 = int(std::floor(v)); const float fv = v - float(v0);
      for (int x = 0; x < w; ++x) {
        const float u = (float(x) + .5f) * kMarkSize / float(w) - .5f; const int u0 = int(std::floor(u)); const float fu = u - float(u0);
        float share = 0.f, most = 0.f; uint8_t kind = 0;
        for (int k = 0; k < 4; ++k) {
          const uint8_t mark = marks[size_t(std::clamp(v0 + k / 2, 0, kMarkSize - 1)) * kMarkSize + std::clamp(u0 + k % 2, 0, kMarkSize - 1)];
          if (!mark) continue;
          const float part = (k / 2 ? fv : 1.f - fv) * (k % 2 ? fu : 1.f - fu);
          share += part;
          if (part > most || !kind) { most = part; kind = mark; }
        }
        share = std::clamp((share - .25f) * 2.f, 0.f, 1.f);
        if (share <= 0.f) continue;
        int sum[3] {};
        for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
          const uint8_t* t = &p.rgba[(size_t(std::clamp(y + dy, 0, h - 1)) * w + std::clamp(x + dx, 0, w - 1)) * 4];
          for (int c = 0; c < 3; ++c) sum[c] += t[c];
        }
        const float brown = float(sum[0] - sum[2]) / std::max(float(std::max({ sum[0], sum[1], sum[2] })), .02f * 9.f * 255.f);
        const ArmourKind& own = kArmourKinds[kind - 1];
        share *= 1.f - (armour.brownTo > 0.f ? ramp(armour.brownFrom, armour.brownTo, brown) : ramp(own.brownFrom, own.brownTo, brown));
        if (dyes.width && armour.part != Part::Shirt && (kind != kBare || armour.part == Part::Head)) {
          const uint8_t* d = &dyes.rgba[(size_t(y) * dyes.height / h * dyes.width + size_t(x) * dyes.width / w) * 4];
          share *= 1.f - std::min(float(kind == kBare ? d[1] : std::max(d[0], d[1])) / 127.5f, 1.f);
        }
        out.metal[size_t(y) * w + x] = uint8_t(share * 255.f + .5f); out.kind[size_t(y) * w + x] = kind;
      }
    }
    return out;
  }

  inline bool polishArmourFinest(Picture& p, const Armour& armour, const Settings& settings, Shares& shares) {
    const auto& curve = curves();
    const float share = std::clamp(settings.strength, 0.f, 1.f), extra = std::clamp(settings.strength - 1.f, 0.f, 1.f);
    const size_t count = size_t(p.width) * p.height;
    const auto light = [&](const uint8_t* t) { return .2126f * curve.linear[t[0]] + .7152f * curve.linear[t[1]] + .0722f * curve.linear[t[2]]; };
    struct Found { std::array<uint32_t, 4097> lights {}; std::array<uint32_t, 256> glosses {}; uint32_t count = 0; float ref = 0, dull = 0, glossy = 0; };
    std::vector<Found> kinds(std::size(kArmourKinds) + 1);
    for (size_t i = 0; i < count; ++i) {
      const uint8_t* t = &p.rgba[i * 4];
      if (shares.metal[i] <= 127) continue;
      const float l = light(t);
      if (l <= .004f) continue;
      Found& f = kinds[shares.kind[i]];
      ++f.lights[int(std::sqrt(l) * 4096.f + .5f)]; ++f.glosses[t[3]]; ++f.count;
    }
    bool any = false;
    for (auto& f : kinds) {
      if (f.count < 30) { f.count = 0; continue; }
      any = true;
      const auto place = [&](const auto& bins, float part) {
        uint32_t left = uint32_t(part * float(f.count));
        size_t i = 0;
        while (i + 1 < bins.size() && bins[i] <= left) left -= bins[i++];
        return float(i);
      };
      const float middle = place(f.lights, .5f) / 4096.f;
      f.ref = std::max(middle * middle, .002f); f.dull = place(f.glosses, .05f) / 255.f; f.glossy = place(f.glosses, .95f) / 255.f;
    }
    if (!any) return false;
    for (size_t i = 0; i < count; ++i) {
      uint8_t& metal = shares.metal[i];
      if (!metal) continue;
      const Found& f = kinds[shares.kind[i]];
      const float m = float(metal) / 255.f * share;
      if (!f.count || m < 1.f / 512.f) { metal = 0; continue; }
      const ArmourKind& kind = kArmourKinds[shares.kind[i] - 1];
      uint8_t* t = &p.rgba[i * 4];
      const float l = light(t), q = float(t[3]) / 255.f, bright = kind.bright * armour.bright;
      const float level = std::clamp(bright * std::pow(l / f.ref, kind.contrast), bright * .25f, std::min(bright * 2.2f, .8f));
      for (int c = 0; c < 3; ++c) {
        const float own = curve.linear[t[c]];
        const float steel = std::clamp((1.f + (own / std::max(l, 1e-3f) - 1.f) * kind.tint) * level, 0.f, .9f);
        t[c] = curve.encode(own + (steel - own) * m);
      }
      const float worn = f.glossy - f.dull > .03f ? std::clamp((q - f.dull) / (f.glossy - f.dull), 0.f, 1.f) : std::clamp(.5f + (l / f.ref - 1.f) * .5f, 0.f, 1.f);
      const float rough = std::max(std::clamp(armour.clean + kind.rougher + .20f * (1.f - worn), .10f, .85f) * (1.f - .5f * extra), .06f);
      const float gloss = std::min((1.f - rough) / std::max(settings.gain, .05f), 1.f);
      t[3] = uint8_t(std::clamp((q + (gloss - q) * m) * 255.f + .5f, 0.f, 255.f));
      metal = uint8_t(m * 255.f + .5f);
    }
    return true;
  }

  // Colour and gloss as BC3. Blocks without metal are taken over from the file.
  inline std::vector<std::vector<uint8_t>> compressArmour(const Picture& p, const std::vector<uint8_t>& metal, const File& file) {
    const auto& curve = curves();
    std::vector<std::vector<uint8_t>> out;
    uint32_t w = p.width, h = p.height;
    std::vector<float> fine, half;
    for (size_t level = 0; level < file.levels.size(); ++level) {
      const uint32_t across = (w + 3) / 4, down = (h + 3) / 4;
      auto& to = out.emplace_back(size_t(across) * down * 16);
      for (uint32_t by = 0; by < down; ++by) for (uint32_t bx = 0; bx < across; ++bx) {
        uint8_t px[16][4], alpha[16];
        bool same = true;
        for (uint32_t i = 0; i < 16; ++i) {
          const size_t at = size_t(std::min(by * 4 + i / 4, h - 1)) * w + std::min(bx * 4 + i % 4, w - 1);
          if (!level) { std::memcpy(px[i], &p.rgba[at * 4], 4); same = same && !metal[at]; }
          else {
            const float* t = &fine[at * 5];
            for (int c = 0; c < 3; ++c) px[i][c] = curve.encode(t[c]);
            px[i][3] = uint8_t(t[3] + .5f); same = same && t[4] < 1.f;
          }
          alpha[i] = px[i][3];
        }
        const size_t block = (size_t(by) * across + bx) * 16;
        const uint8_t* const own = &file.levels[level][block];
        if (same && file.type == 5) std::memcpy(&to[block], own, 16);
        else {
          if (same) for (uint32_t i = 0; i < 16; ++i) alpha[i] = uint8_t((own[i / 2] >> (i % 2 * 4) & 15) * 17); // DXT3
          encodeValues(alpha, &to[block]);
          if (same) std::memcpy(&to[block + 8], own + 8, 8); else encodeColour(px, &to[block + 8]);
        }
      }
      const uint32_t nw = std::max(1u, w / 2), nh = std::max(1u, h / 2);
      half.assign(size_t(nw) * nh * 5, 0.f);
      for (uint32_t y = 0; y < nh; ++y) for (uint32_t x = 0; x < nw; ++x) for (uint32_t k = 0; k < 4; ++k) {
        const size_t at = size_t(std::min(y * 2 + k / 2, h - 1)) * w + std::min(x * 2 + k % 2, w - 1);
        float* o = &half[(size_t(y) * nw + x) * 5];
        if (!level) {
          const uint8_t* t = &p.rgba[at * 4];
          for (int c = 0; c < 3; ++c) o[c] += .25f * curve.linear[t[c]];
          o[3] += .25f * float(t[3]); o[4] += .25f * float(metal[at]);
        } else for (int c = 0; c < 5; ++c) o[c] += .25f * fine[at * 5 + c];
      }
      fine.swap(half);
      w = nw; h = nh;
    }
    return out;
  }

  // The dye mask with the metal in blue, as BC1 with all levels.
  inline std::vector<std::vector<uint8_t>> maskWithMetal(const Picture& dyes, const std::vector<uint8_t>& metal, uint32_t width, uint32_t height, Part part, uint32_t& w, uint32_t& h) {
    const bool own = dyes.width >= 256; // not one of the small ones of a single colour
    w = own ? dyes.width : std::max(width / 2, 4u); h = own ? dyes.height : std::max(height / 2, 4u);
    std::vector<uint8_t> now(size_t(w) * h * 4), next;
    for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) {
      const uint32_t x0 = uint32_t(uint64_t(x) * width / w), y0 = uint32_t(uint64_t(y) * height / h);
      const uint32_t x1 = std::max(uint32_t(uint64_t(x + 1) * width / w), x0 + 1), y1 = std::max(uint32_t(uint64_t(y + 1) * height / h), y0 + 1);
      uint32_t sum = 0;
      for (uint32_t v = y0; v < y1; ++v) for (uint32_t u = x0; u < x1; ++u) sum += metal[size_t(v) * width + u];
      uint8_t* t = &now[(size_t(y) * w + x) * 4];
      if (dyes.width) std::memcpy(t, &dyes.rgba[(size_t(y) * dyes.height / h * dyes.width + size_t(x) * dyes.width / w) * 4], 4);
      if (part != Part::Item) t[2] = 0; // the game does not read it there
      if (part == Part::Body || part == Part::Shirt) t[1] = 0;
      t[2] = std::max(t[2], uint8_t(sum / ((x1 - x0) * (y1 - y0))));
    }
    std::vector<std::vector<uint8_t>> out;
    for (uint32_t lw = w, lh = h;;) {
      const uint32_t across = (lw + 3) / 4, down = (lh + 3) / 4;
      auto& to = out.emplace_back(size_t(across) * down * 8);
      for (uint32_t by = 0; by < down; ++by) for (uint32_t bx = 0; bx < across; ++bx) {
        uint8_t px[16][4];
        for (uint32_t i = 0; i < 16; ++i) std::memcpy(px[i], &now[(size_t(std::min(by * 4 + i / 4, lh - 1)) * lw + std::min(bx * 4 + i % 4, lw - 1)) * 4], 4);
        encodeColour(px, &to[(size_t(by) * across + bx) * 8]);
      }
      if (lw == 1 && lh == 1) break;
      const uint32_t nw = std::max(1u, lw / 2), nh = std::max(1u, lh / 2);
      next.assign(size_t(nw) * nh * 4, 0);
      for (uint32_t y = 0; y < nh; ++y) for (uint32_t x = 0; x < nw; ++x) for (int c = 0; c < 3; ++c) {
        uint32_t sum = 2;
        for (uint32_t k = 0; k < 4; ++k) sum += now[(size_t(std::min(y * 2 + k / 2, lh - 1)) * lw + std::min(x * 2 + k % 2, lw - 1)) * 4 + c];
        next[(size_t(y) * nw + x) * 4 + c] = uint8_t(sum / 4);
      }
      now.swap(next);
      lw = nw; lh = nh;
    }
    return out;
  }

  // width: of the finest level the game loaded. dyed: drawn with its dye mask.
  inline Polished polishArmour(const std::filesystem::path& game, int picture, bool dyed, uint32_t width, const Settings& settings, bool keep = false) {
    Polished out;
    const Armour& armour = kArmour[picture - kFirstArmour];
    const File file = readFile(game / armour.file, width);
    if (file.width != width || file.type == 1) return out;
    Picture dyes;
    if (dyed) {
      const File mask = readFile(game / kMasks[armour.mask], width);
      if (!mask.width) return out;
      dyes = decodeLevel(mask.type, mask.levels[0].data(), mask.width, mask.height);
    }
    Picture p = decodeLevel(file.type, file.levels[0].data(), file.width, file.height);
    Shares shares = metalOf(p, armour, dyes);
    if (!polishArmourFinest(p, armour, settings, shares)) return out;
    shares.kind = {};
    out.width = file.width; out.height = file.height;
    out.metal = maskWithMetal(dyes, shares.metal, out.width, out.height, armour.part, out.metalWidth, out.metalHeight);
    out.colour = compressArmour(p, shares.metal, file);
    if (keep) { out.rgba = std::move(p.rgba); out.metalness = std::move(shares.metal); }
    return out;
  }
}
