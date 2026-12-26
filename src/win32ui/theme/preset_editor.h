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

// keeps the presets and activates the named one, false leaves the editor open
using ApplyThemePresets = std::function<bool(const std::vector<ThemePreset>& presets, const std::wstring& active_name)>;

DWORD ShowThemePresetEditor(HWND owner, const std::vector<ThemePreset>& presets, const std::wstring& active_name, const ApplyThemePresets& apply);

} // namespace win32ui
