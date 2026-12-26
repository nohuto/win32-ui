// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

namespace win32ui
{

LOGFONTW MenuFontLogFont(UINT dpi);
bool IsUIFont(HFONT font, UINT dpi);
void SetFontTree(HWND root, HFONT font);

} // namespace win32ui
