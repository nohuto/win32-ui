// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

namespace win32ui
{

constexpr bool IsDarkColor(COLORREF color)
{
    return GetRValue(color) * 299 + GetGValue(color) * 587 + GetBValue(color) * 114 < 128000;
}

// uxtheme dark mode exports use ordinals, available from Windows 10 1809, null before
FARPROC UxthemeOrdinal(WORD ordinal);
bool ThemeHighContrast();
// neither the built in light theme nor high contrast, controls without a class for it paint themselves
bool ThemeOwnColors();

} // namespace win32ui
