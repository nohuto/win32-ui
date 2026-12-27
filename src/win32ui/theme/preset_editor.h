// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <functional>
#include <string>

namespace win32ui
{

struct ThemePresetResult;

using ApplyThemePreset = std::function<void(const std::wstring& active_name)>;

// writes path before apply is called
void ShowThemePresetEditor(HWND owner, const std::wstring& path, std::wstring active_name, const ApplyThemePreset& apply);
// shows nothing without an error
void ShowThemePresetProblem(HWND owner, const std::wstring& path, const ThemePresetResult& result);

} // namespace win32ui
