// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <cstddef>

namespace win32ui
{

HWND CreateTooltip(HWND owner);
void FitDialogHeight(HWND dialog, int client_height);

int TextHeight(HWND window, HFONT font, const wchar_t* text, size_t length, int width, UINT format);

void DrawSizeGrip(HWND window, HDC hdc);
void EraseDialogBackground(HWND dialog, HDC hdc, HBRUSH background);
bool IsOnSizeGrip(HWND dialog, LPARAM screen_point);

} // namespace win32ui
