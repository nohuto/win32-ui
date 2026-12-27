// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <string>
#include <string_view>

namespace win32ui
{

// starting instance holds its lock before its window exists, wait_ms covers that
HWND FindInstanceWindow(const wchar_t* property, DWORD wait_ms, DWORD skip_id, ULONGLONG skip_created);

// needed for FindInstanceWindow, and for SendInstanceText to an elevated window
void AcceptInstanceText(HWND window, const wchar_t* property);

DWORD SendInstanceText(HWND window, ULONG_PTR id, std::wstring_view text, DWORD timeout_ms);

// filters stray messages, no authentication
bool ReadInstanceText(WPARAM wparam, LPARAM lparam, size_t max_chars, ULONG_PTR* id, std::wstring* text);

} // namespace win32ui
