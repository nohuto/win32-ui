// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

namespace win32ui
{

inline thread_local HWND t_restoring_window = nullptr;

bool AdjustWindowRectForDpi(RECT* rect, DWORD style, DWORD ex_style, UINT dpi, bool menu = false);
void ClampToWorkArea(RECT* rect, HMONITOR monitor);

} // namespace win32ui
