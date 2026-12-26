// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <functional>
#include <string>

namespace win32ui
{

struct ThemePresetResult;

// activates the named preset
using ApplyThemePreset = std::function<void(const std::wstring& active_name)>;

// reads path when it opens, Apply and OK write it first, the editor stays open when that fails
void ShowThemePresetEditor(HWND owner, const std::wstring& path, std::wstring active_name, const ApplyThemePreset& apply);
// result of SetThemeMode, shows nothing without an error
void ShowThemePresetProblem(HWND owner, const std::wstring& path, const ThemePresetResult& result);

} // namespace win32ui
