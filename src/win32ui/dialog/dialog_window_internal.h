// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/dialog/dialog_window.h"

namespace win32ui
{

void ReapplyThemeToDialogs();
// new font that keeps the size gives no WM_SIZE
void LayOutAgain(HWND window);
bool TranslateModelessDialog(MSG* message);
void ReapplyFontsToDialogs();
HMONITOR OpeningMonitor(HWND dialog, RECT* target = nullptr);
HWND ModalOwner(HWND owner);

} // namespace win32ui
