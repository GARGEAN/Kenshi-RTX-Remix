#pragma once

// Diagnostic file output: logs, boot breadcrumbs, metrics/traces and Ctrl+Alt+O
// captures. Crash dumps are separate (DXVK_KENSHI_CRASH_DUMPS).
//   0 = never, 1 = always, 2 = rtx.dx11.kenshiTelemetry as configured at launch.
// Loggers open their files during DLL load, before any option exists, so mode 2
// reads that key itself (user.conf > rtx.conf > dxvk.conf) once per DLL and keeps
// it for the process. Changing it takes a restart, not a rebuild.
#ifndef DXVK_KENSHI_DIAGNOSTIC_FILE_OUTPUT
#define DXVK_KENSHI_DIAGNOSTIC_FILE_OUTPUT 2
#endif

namespace dxvk::kenshi_telemetry {
  // util/config/config.cpp. Must not log: the logger's constructor calls it first.
  bool readLaunchFileOutput();

  inline bool fileOutputEnabled() {
#if DXVK_KENSHI_DIAGNOSTIC_FILE_OUTPUT == 0
    return false;
#elif DXVK_KENSHI_DIAGNOSTIC_FILE_OUTPUT == 1
    return true;
#else
    static const bool launchValue = readLaunchFileOutput();
    return launchValue;
#endif
  }
}
