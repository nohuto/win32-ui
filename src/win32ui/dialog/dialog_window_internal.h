// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

namespace win32ui
{

void ReapplyThemeToDialogs();
// the monitor under the owner center, CenteredRect keeps an owned dialog on it
HMONITOR OpeningMonitor(HWND dialog);
// a disabled owner hands over to the innermost modal dialog it owns
HWND ModalOwner(HWND owner);

}
