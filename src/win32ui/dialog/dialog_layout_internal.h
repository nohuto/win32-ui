// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

namespace win32ui
{

HWND CreateTooltip(HWND owner);
void SetClientSize(HWND dialog, int width, int height, UINT dpi);
void FitDialogHeight(HWND dialog, int client_height);
void KeepComboHeight(HWND combo, HWND edit);
void RaiseSelectAllShortcut(HWND edit);

void DrawSizeGrip(HWND window, HDC hdc);
void EraseDialogBackground(HWND dialog, HDC hdc, HBRUSH background);
bool IsOnSizeGrip(HWND dialog, LPARAM screen_point);

} // namespace win32ui
