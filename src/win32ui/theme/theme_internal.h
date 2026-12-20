// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

namespace win32ui
{

enum class TextRole;

TextRole GetTextRole(HWND label);
void SetThemeClass(HWND window, const wchar_t* dark_class = L"DarkMode_Explorer", const wchar_t* light_class = L"Explorer");
BOOL CALLBACK RefreshLibraryControl(HWND window, LPARAM);

} // namespace win32ui
