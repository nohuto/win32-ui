// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <functional>
#include <string>
#include <vector>

namespace win32ui
{

struct ThemePreset;

// activates the named preset
using ApplyThemePreset = std::function<void(const std::wstring& active_name)>;

// Apply and OK write path and presets first, the editor stays open when that fails
DWORD ShowThemePresetEditor(HWND owner, const std::wstring& path, std::vector<ThemePreset>* presets, const std::wstring& active_name, const ApplyThemePreset& apply);

} // namespace win32ui
