// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <string_view>

namespace win32ui
{

enum class ConsoleStream
{
    kOutput,
    kError
};

DWORD WriteConsoleText(ConsoleStream stream, std::wstring_view text);
DWORD WriteConsoleText(HANDLE console, std::wstring_view text);
bool AttachTerminal();

} // namespace win32ui
