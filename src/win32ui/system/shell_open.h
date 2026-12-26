// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <string>

namespace win32ui
{

// both show an error, a cancel shows none
void ShellOpen(HWND owner, const wchar_t* target, const wchar_t* file_class = nullptr);
void RevealInExplorer(HWND owner, const std::wstring& path);

} // namespace win32ui
