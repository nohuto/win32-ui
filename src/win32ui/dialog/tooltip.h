// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

namespace win32ui
{

// text copied, use the parent rect for disabled controls
HWND AddTooltip(HWND owner, HWND control, const wchar_t* text, bool parent_rect = false);
bool PlaceTipNearCursor(HWND tip, UINT dpi);

} // namespace win32ui
