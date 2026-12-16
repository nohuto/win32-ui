// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

namespace win32ui
{

DWORD ShellLaunch(HWND owner, const wchar_t* verb, const wchar_t* file, const wchar_t* parameters, const wchar_t* file_class);

}
