// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <functional>

namespace win32ui
{

enum class TextRole;

TextRole GetTextRole(HWND label);
void SetThemeClass(HWND window, const wchar_t* dark_class = L"DarkMode_Explorer", const wchar_t* light_class = L"Explorer");
// for paint code without a dark version, turns its lightness over and keeps the hue, a light palette only tints it
void PaintTurned(HDC hdc, const RECT& rect, const std::function<void(HDC)>& paint);
// every tooltip of the thread
void ThemeTooltips();
BOOL CALLBACK RefreshLibraryControl(HWND window, LPARAM);
// colors, metrics and icons of every control, tooltip and open dialog
void ReapplyTheme(HWND top_level);

} // namespace win32ui
