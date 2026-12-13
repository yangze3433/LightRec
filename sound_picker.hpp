#pragma once
#include "sound_options.hpp"
#include <windows.h>

namespace lr {
bool pickSound(HWND owner, SoundOptions& opts, bool replay);
// Returns unique process-tree roots. If an app has no current audio session,
// the selection must be corrected explicitly instead of recording the desktop.
std::vector<DWORD> soundProcesses(const std::vector<std::wstring>& apps);
}
