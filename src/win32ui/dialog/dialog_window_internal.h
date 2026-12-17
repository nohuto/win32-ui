// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

namespace win32ui
{

void ReapplyThemeToDialogs();
// the monitor CenterOnOwner moves a new dialog to, it opens at the client origin of its owner
HMONITOR OpeningMonitor(HWND dialog);

}
