// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/dialog/dialog_window.h"

namespace win32ui
{

void ReapplyThemeToDialogs();
// a new font can keep the size, then no WM_SIZE comes
void LayOutAgain(HWND window);
bool TranslateModelessDialog(MSG* message);
INT_PTR RunUnreportedDialog(HWND owner, const wchar_t* template_name, DLGPROC proc, LPARAM param, ProcDialogLayout layout);
void ReapplyFontsToDialogs();
// the monitor under the center of the owner, else of the window the dialog opens over, else of the primary work area
HMONITOR OpeningMonitor(HWND dialog, RECT* target = nullptr);
// a disabled owner hands over to the innermost modal dialog it owns
HWND ModalOwner(HWND owner);

} // namespace win32ui
