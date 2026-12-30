#pragma once
#include <atomic>
#include <cstdint>

// How Kenshi's own light list is doing, for the menu. Written by its reader (d3d11_kenshi_lights.inl) and by
// SceneManager::setKenshiLights.
namespace dxvk::kenshi_light_list {
  enum State : uint32_t {
    Waiting,        // no lighting pass seen yet
    Active,         // lights come from the list
    Off,            // switched off: lights come from the drawn light volumes
    UnknownGame,    // game or OGRE version without known addresses: drawn volumes
    ReadFailed,     // the list could not be read: drawn volumes, for good after ten times
    Disagrees,      // the game drew lights the list does not have: drawn volumes until switched off and on
  };
  inline std::atomic<uint32_t> state { Waiting };
  inline std::atomic<uint32_t> listed { 0 };   // lights that exist in the loaded world
  inline std::atomic<uint32_t> lit { 0 };      // of these, on right now
  inline std::atomic<uint32_t> byDay { 0 };    // of these, on only through the by-day options
  inline std::atomic<uint32_t> sent { 0 };     // of the lit ones, within range and count
  inline std::atomic<uint32_t> compared { 0 }; // lights the game drew in the last compared frame
  inline std::atomic<uint32_t> matched { 0 };  // of these, on the list at the same place with the same power
}
