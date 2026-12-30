// Included in d3d11_rtx.cpp, inside namespace dxvk. Where the running game keeps the state of its zones.
//
// A zone the game has unloaded or saved since the save was loaded is in its working folder, _current1 or a later
// number, which starts empty. All others are in the save loaded or made last, or else as in the level files
// (FUN_140470fc0 and FUN_1409ffad0 in 1.0.68). Everything the player has built is only in there.
//
// Nothing is written and no game code is called. Runs on the thread of the scene worker.
namespace native_saves {
static const uint8_t* const* slot = nullptr;
struct Folders { char working[1024], loaded[1024]; bool busy; };

// A std::string of the game: up to 15 characters are kept in the object itself.
template<size_t N>
static bool text(const uint8_t* s, char (&out)[N]) {
  const uint64_t size = *reinterpret_cast<const uint64_t*>(s + 0x10), room = *reinterpret_cast<const uint64_t*>(s + 0x18);
  if (size > room || size >= N) return false;
  const char* from = room > 15 ? *reinterpret_cast<const char* const*>(s) : reinterpret_cast<const char*>(s);
  if (!from) return false;
  std::memcpy(out, from, size);
  out[size] = 0;
  return std::strlen(out) == size;
}

// No C++ unwinding objects in this SEH boundary.
static bool copy(Folders& out) {
  __try {
    out.working[0] = out.loaded[0] = 0;
    out.busy = false;
    const uint8_t* files = *slot;
    if (!files) return true; // nothing was loaded yet
    out.busy = *reinterpret_cast<const uint32_t*>(files + 0x1e0) == 1;
    return text(files + 0x148, out.working) && text(files + 0x120, out.loaded);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

static bool read(kenshi_world::SaveFolders& out) {
  // The game can change them meanwhile. Only what is the same twice counts.
  static Folders one, two;
  if (!copy(one) || !copy(two) || one.busy != two.busy || std::strcmp(one.working, two.working) || std::strcmp(one.loaded, two.loaded)) return false;
  out.working = one.working;
  out.loaded = one.loaded;
  out.busy = one.busy;
  return true;
}

static void initialize() {
  static bool attempted = false;
  if (attempted) return;
  attempted = true;
  const auto* exe = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
  const auto* profile = kenshi_executable::identify(exe);
  bool known = profile != nullptr;
  if (known) for (const auto& guard : profile->saveGuards) known &= kenshi_executable::matches(exe, guard.rva, guard.hex);
  if (!known) {
    Logger::warn("[kenshi-direct] unknown game version: buildings of the player are only taken from zones the game has written since loading");
    return;
  }
  // mov rax, [files] at the end of the function that returns it
  int32_t offset;
  std::memcpy(&offset, exe + profile->saveGuards[0].rva + 73, sizeof(offset));
  slot = reinterpret_cast<const uint8_t* const*>(exe + profile->saveGuards[0].rva + 77 + offset);
  kenshi_world::readSave.store(read, std::memory_order_release);
}
}
