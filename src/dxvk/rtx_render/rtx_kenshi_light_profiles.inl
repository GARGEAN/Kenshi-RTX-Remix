// DX11_V849_KENSHI_LIGHT_PROFILES. Included once, at the end of rtx_light_manager.cpp.
#include "rtx_kenshi_light_profiles.h"
#include "rtx_kenshi_options.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>

namespace dxvk {
  namespace kenshi_light_profiles {
    namespace {
      // Kenshi's LIGHT records (gamedata.base, Newwworld.mod, rebirth.mod) as
      // analysis/scripts/kenshi-light-records.py reads them. The light shader carries
      // a record verbatim: diffuse as bytes / 255, radius as falloff.w and the FULL
      // cone angles as cosines of their halves. Cones are tenths of a degree with the
      // outer raised to the inner, as the harvest does (labs fluorescent is authored
      // 45/40). Points carry no cone. Identical records are one type.
      struct Record {
        bool spot;
        uint8_t r, g, b;
        int inner, outer;
        float radius;
        const char* name;
      };

      constexpr Record kRecords[] = {
        { false, 0xAC, 0xFB, 0xFB,    0,    0,   40.00f, "wall_light_blue_weak" },
        { false, 0x9D, 0xEB, 0xF9,    0,    0,   60.00f, "strip_light_blue" },
        { false, 0xFF, 0xCE, 0x5E,    0,    0,   70.00f, "torch_light" },
        { false, 0xFF, 0xCE, 0x5E,    0,    0,  140.00f, "campfire light" },
        { false, 0xF1, 0xFF, 0xA6,    0,    0,  140.00f, "streetlight point yellow" },
        { false, 0xFF, 0xCE, 0x5E,    0,    0,  150.00f, "HolyStreetTorch" },
        { false, 0xFF, 0xFF, 0xFF,    0,    0,  200.00f, "LIGHT (generic white point)" },
        { false, 0xDC, 0xAF, 0x6B,    0,    0,  300.00f, "Oil Lamp Hanging" },
        { false, 0xF5, 0xF5, 0x9C,    0,    0,  300.00f, "pack beast light" },
        { false, 0xFF, 0xD1, 0x90,    0,    0,  500.00f, "FlameTwisterOmni001" },
        { false, 0xFF, 0xB7, 0xAA,    0,    0, 3000.00f, "Effect_lightning1" },
        { true,  0xA7, 0xFE, 0xF5,  450,  600,   25.00f, "Streetlamp[Quad]01" },
        { true,  0xFB, 0xF3, 0xBF,  606,  769,   30.00f, "indoor_farm_light" },
        { true,  0x9D, 0xEB, 0xF9,  450,  450,   70.00f, "labs fluorescent light" },
        { true,  0xCE, 0xFD, 0xF0,  747, 1200,  100.00f, "LIGHT (generic spot 100)" },
        { true,  0xFF, 0xF4, 0xA8,  700,  900,  100.00f, "wall_light_yellow" },
        { true,  0xAC, 0xFB, 0xFB,  800, 1000,  110.00f, "wall_light_blue" },
        { true,  0xE9, 0xFF, 0x9B,  900, 1000,  120.00f, "indoor_lamp_light" },
        { true,  0xFF, 0xCE, 0x5E,  700,  900,  150.00f, "street_light_yellow_variant1" },
        { true,  0xF1, 0xFF, 0xA6,  800, 1200,  150.00f, "street_light_yellow_wide" },
        { true,  0x93, 0xF7, 0xFF,  900, 1000,  150.00f, "wall_light_blue_strong" },
        { true,  0xA8, 0xFF, 0xE2,  750, 1200,  170.00f, "street_light_for lampposts" },
        { true,  0xC0, 0xE4, 0xE4,  900, 1000,  200.00f, "indoor_lamp_light blue" },
        { true,  0xFF, 0xE0, 0x64,  900, 1000,  200.00f, "indoor_lamp_light_variant1" },
        { true,  0xFF, 0xFF, 0xFF,  750,  900,  200.00f, "white light" },
        { true,  0xF1, 0xE8, 0xB4,  400,  900,  300.00f, "street_light_yellow" },
        { true,  0xF1, 0xE8, 0xB4,  400,  900,  300.00f, "Streetlight-Droidtype-OmniLIGHT" },
        { true,  0xFF, 0xFF, 0xEC,  350,  500,  350.00f, "spotlight turret" },
        { true,  0xFF, 0xFF, 0xFF,  125,  242,  587.39f, "LIGHT (generic white spot 587)" },
        { true,  0xF1, 0xFF, 0xC4,  600,  800,  750.00f, "spotlight powerful" },
      };
      constexpr size_t kRecordCount = sizeof(kRecords) / sizeof(kRecords[0]);

      // Reconstructed cones round to the authored tenth; allow a little either way.
      constexpr int kConeTolerance = 2;
      // The panel's edit reaches the option only when options resolve at the end of
      // the frame; wait this long for it before trusting the option over the edit.
      constexpr uint32_t kPendingFrames = 30;

      struct TypeState {
        std::string label;
        bool spot = false;
        uint32_t frame = ~0u, count = 0, lastCount = 0;
        float radiusMin = std::numeric_limits<float>::infinity();
        float radiusMax = -std::numeric_limits<float>::infinity();
        float powerMin = std::numeric_limits<float>::infinity();
        float powerMax = -std::numeric_limits<float>::infinity();
      };

      std::mutex s_mutex;
      std::map<std::string, TypeState> s_types;        // met this session
      std::map<std::string, Profile> s_profiles;       // latest, as edited or loaded
      std::map<std::string, Profile> s_frameProfiles;  // what this frame's lights use
      std::string s_parsedText;
      bool s_parsedOnce = false;
      bool s_pending = false;
      uint32_t s_pendingSince = 0;
      std::string s_solo, s_frameSolo;
      uint32_t s_requestedLayout = 0, s_appliedLayout = 0;
      uint32_t s_frame = ~0u, s_latestFrame = 0;

      std::string groupKey(bool spot, uint8_t r, uint8_t g, uint8_t b, int inner, int outer) {
        char text[48];
        if (spot)
          std::snprintf(text, sizeof(text), "S-%02X%02X%02X-%.1f-%.1f", r, g, b, inner / 10.0f, outer / 10.0f);
        else
          std::snprintf(text, sizeof(text), "P-%02X%02X%02X", r, g, b);
        return text;
      }

      bool sameGroup(const Record& a, const Record& b) {
        return a.spot == b.spot && a.r == b.r && a.g == b.g && a.b == b.b
            && a.inner == b.inner && a.outer == b.outer;
      }

      // One colour and cone at several radii (torch 70, campfire 140, holy torch 150)
      // is split by radius. Every other group ignores radius, so a light that dims by
      // shrinking its radius keeps its type.
      const std::vector<std::string>& recordKeys() {
        static const std::vector<std::string> keys = [] {
          std::vector<std::string> result;
          for (const Record& record : kRecords) {
            std::string key = groupKey(record.spot, record.r, record.g, record.b, record.inner, record.outer);
            for (const Record& other : kRecords) {
              if (sameGroup(record, other) && other.radius != record.radius) {
                char suffix[24];
                std::snprintf(suffix, sizeof(suffix), "-r%.0f", record.radius);
                key += suffix;
                break;
              }
            }
            result.push_back(std::move(key));
          }
          return result;
        }();
        return keys;
      }

      std::string labelFor(const std::string& key) {
        std::vector<const char*> names;
        for (size_t i = 0; i < kRecordCount; ++i) {
          if (recordKeys()[i] != key) continue;
          if (std::none_of(names.begin(), names.end(),
                [&](const char* name) { return std::strcmp(name, kRecords[i].name) == 0; }))
            names.push_back(kRecords[i].name);
        }
        if (names.empty()) return "Unknown " + key;
        std::string label = names[0];
        for (size_t i = 1; i < names.size(); ++i) {
          label += " / ";
          label += names[i];
        }
        return label;
      }

      void classify(const Dx11LightDesc& light, std::string& key, std::string& label, bool& spot) {
        spot = light.Type == DX11_LIGHT_SPOT;
        const auto byte = [](float c) {
          return static_cast<uint8_t>(std::lround(std::min(std::max(c, 0.0f), 1.0f) * 255.0f));
        };
        const uint8_t r = byte(light.Diffuse.r), g = byte(light.Diffuse.g), b = byte(light.Diffuse.b);
        constexpr float kTenthsPerRadian = 1800.0f / 3.14159265358979f;
        const int inner = spot ? static_cast<int>(std::lround(light.Theta * kTenthsPerRadian)) : 0;
        const int outer = spot ? static_cast<int>(std::lround(light.Phi * kTenthsPerRadian)) : 0;

        size_t best = kRecordCount;
        float bestDistance = std::numeric_limits<float>::infinity();
        for (size_t i = 0; i < kRecordCount; ++i) {
          const Record& record = kRecords[i];
          if (record.spot != spot || record.r != r || record.g != g || record.b != b)
            continue;
          if (spot && (std::abs(record.inner - inner) > kConeTolerance
                    || std::abs(record.outer - outer) > kConeTolerance))
            continue;
          const float distance = std::abs(record.radius - light.KenshiCullRadius);
          if (distance < bestDistance) {
            best = i;
            bestDistance = distance;
          }
        }

        if (best < kRecordCount) {
          key = recordKeys()[best];
          label = labelFor(key);
          return;
        }
        // Not a stock record (a mod, or one not met before): its own type, still
        // editable, keyed the same way.
        key = groupKey(spot, r, g, b, inner, outer);
        label = "Unknown " + key;
      }

      std::string trim(const std::string& text) {
        const size_t first = text.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return {};
        const size_t last = text.find_last_not_of(" \t\r\n");
        return text.substr(first, last - first + 1);
      }

      // <type>:b<brightness>:s<emitter size>:y<vertical offset>:t<tube 0/1>:l<tube length>,
      // entries separated by ';'. Unknown or malformed fields keep their defaults.
      std::map<std::string, Profile> parse(const std::string& text) {
        std::map<std::string, Profile> profiles;
        size_t start = 0;
        while (start <= text.size()) {
          size_t end = text.find(';', start);
          if (end == std::string::npos) end = text.size();
          const std::string entry = trim(text.substr(start, end - start));
          start = end + 1;

          const size_t colon = entry.find(':');
          const std::string key = trim(entry.substr(0, colon));
          if (key.empty()) continue;

          Profile profile;
          for (size_t field = colon; field != std::string::npos;) {
            const size_t next = entry.find(':', field + 1);
            const std::string token = trim(entry.substr(field + 1,
              next == std::string::npos ? std::string::npos : next - field - 1));
            field = next;
            if (token.size() < 2) continue;
            const float value = std::strtof(token.c_str() + 1, nullptr);
            if (!std::isfinite(value)) continue;
            switch (token[0]) {
            case 'b': profile.brightness = std::max(value, 0.0f); break;
            case 's': profile.emitterRadius = std::max(value, 0.0f); break;
            case 'y': profile.verticalOffset = value; break;
            case 't': profile.verticalTube = value != 0.0f; break;
            case 'l': profile.tubeLength = std::max(value, 0.1f); break;
            default: break;
            }
          }
          if (!profile.isDefault())
            profiles[key] = profile;
        }
        return profiles;
      }

      std::string serialize(const std::map<std::string, Profile>& profiles) {
        std::string text;
        for (const auto& [key, profile] : profiles) {
          char fields[160];
          std::snprintf(fields, sizeof(fields), ":b%.6g:s%.6g:y%.6g:t%d:l%.6g",
            profile.brightness, profile.emitterRadius, profile.verticalOffset,
            profile.verticalTube ? 1 : 0, profile.tubeLength);
          if (!text.empty()) text += ';';
          text += key;
          text += fields;
        }
        return text;
      }

      // A shape change re-makes that type's lights under new identities.
      void replaceProfiles(std::map<std::string, Profile>&& next) {
        const auto tube = [](const std::map<std::string, Profile>& profiles, const std::string& key) {
          const auto it = profiles.find(key);
          return it != profiles.end() && it->second.verticalTube;
        };
        bool reshaped = false;
        for (const auto& [key, profile] : next)
          reshaped |= profile.verticalTube != tube(s_profiles, key);
        for (const auto& [key, profile] : s_profiles)
          reshaped |= profile.verticalTube != tube(next, key);
        if (reshaped) ++s_requestedLayout;
        s_profiles = std::move(next);
      }

      void refreshFromOption(uint32_t frame) {
        const std::string& text = KenshiOptions::kenshiLightProfiles();
        if (s_parsedOnce && text == s_parsedText) {
          s_pending = false;
          return;
        }
        // Until the panel's own edit has resolved into the option, the option still
        // holds the previous text; reading it back would undo the edit.
        if (s_pending && frame - s_pendingSince < kPendingFrames)
          return;
        s_pending = false;
        replaceProfiles(parse(text));
        s_parsedText = text;
        s_parsedOnce = true;
      }

      // Every light of one frame sees the same profiles, Solo and layout, so a shape
      // change never splits a frame between spheres and tubes.
      void beginFrame(uint32_t frame) {
        s_frame = frame;
        s_latestFrame = std::max(s_latestFrame, frame);
        refreshFromOption(frame);
        s_frameProfiles = s_profiles;
        s_frameSolo = s_solo;
        s_appliedLayout = s_requestedLayout;
      }
    }

    bool resolve(const Dx11LightDesc& light, uint32_t frame, Profile& profile) {
      std::lock_guard<std::mutex> lock(s_mutex);
      if (frame != s_frame)
        beginFrame(frame);

      std::string key, label;
      bool spot = false;
      classify(light, key, label, spot);

      TypeState& type = s_types[key];
      if (type.label.empty()) {
        type.label = label;
        type.spot = spot;
      }
      if (type.frame != frame) {
        type.lastCount = type.frame + 1u == frame ? type.count : 0u;
        type.count = 0;
        type.frame = frame;
      }
      ++type.count;
      type.radiusMin = std::min(type.radiusMin, light.KenshiCullRadius);
      type.radiusMax = std::max(type.radiusMax, light.KenshiCullRadius);
      type.powerMin = std::min(type.powerMin, light.KenshiPower);
      type.powerMax = std::max(type.powerMax, light.KenshiPower);

      const auto it = s_frameProfiles.find(key);
      profile = it != s_frameProfiles.end() ? it->second : Profile {};
      return s_frameSolo.empty() || s_frameSolo == key;
    }

    uint32_t layoutGeneration() {
      std::lock_guard<std::mutex> lock(s_mutex);
      return s_appliedLayout;
    }

    std::vector<TypeInfo> types() {
      std::lock_guard<std::mutex> lock(s_mutex);
      std::vector<TypeInfo> result;
      for (const auto& [key, state] : s_types) {
        TypeInfo info;
        info.key = key;
        info.label = state.label;
        info.spot = state.spot;
        info.seen = true;
        info.visible = state.frame == s_latestFrame ? std::max(state.count, state.lastCount)
                     : state.frame + 1u == s_latestFrame ? state.count : 0u;
        if (state.radiusMin <= state.radiusMax) {
          info.radiusMin = state.radiusMin;
          info.radiusMax = state.radiusMax;
          info.powerMin = state.powerMin;
          info.powerMax = state.powerMax;
        }
        const auto it = s_profiles.find(key);
        if (it != s_profiles.end()) info.profile = it->second;
        result.push_back(std::move(info));
      }
      for (const auto& [key, profile] : s_profiles) {
        if (s_types.count(key)) continue;
        TypeInfo info;
        info.key = key;
        info.label = labelFor(key);
        info.spot = !key.empty() && key[0] == 'S';
        info.profile = profile;
        result.push_back(std::move(info));
      }
      std::sort(result.begin(), result.end(),
        [](const TypeInfo& a, const TypeInfo& b) { return a.label < b.label; });
      return result;
    }

    void setProfile(const std::string& key, const Profile& profile) {
      std::lock_guard<std::mutex> lock(s_mutex);
      auto next = s_profiles;
      if (profile.isDefault())
        next.erase(key);
      else
        next[key] = profile;
      replaceProfiles(std::move(next));
      s_parsedText = serialize(s_profiles);
      s_parsedOnce = true;
      s_pending = true;
      s_pendingSince = s_latestFrame;
      KenshiOptions::kenshiLightProfilesObject().setDeferred(s_parsedText);
    }

    std::string solo() {
      std::lock_guard<std::mutex> lock(s_mutex);
      return s_solo;
    }

    void setSolo(const std::string& key) {
      std::lock_guard<std::mutex> lock(s_mutex);
      if (key == s_solo) return;
      s_solo = key;
      ++s_requestedLayout;
    }

    void resetObserved() {
      std::lock_guard<std::mutex> lock(s_mutex);
      for (auto& [key, state] : s_types) {
        const TypeState fresh;
        state.radiusMin = fresh.radiusMin;
        state.radiusMax = fresh.radiusMax;
        state.powerMin = fresh.powerMin;
        state.powerMax = fresh.powerMax;
      }
    }
  }
}
