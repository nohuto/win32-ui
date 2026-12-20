// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <string>
#include <string_view>
#include <vector>

namespace win32ui
{

std::vector<std::wstring> CommandLineArgs(DWORD* error = nullptr);
void AppendArgument(std::wstring* arguments, std::wstring_view argument);

DWORD LaunchProcess(HWND owner, const wchar_t* exe, const wchar_t* arguments);
DWORD LaunchElevated(HWND owner, const wchar_t* exe, const wchar_t* arguments);
// system and trustedinstaller need an elevated caller, the caller ends when restore_error is set
DWORD LaunchAsSystem(const wchar_t* exe, const wchar_t* arguments, DWORD* restore_error);
DWORD LaunchAsTrustedInstaller(const wchar_t* exe, const wchar_t* arguments, DWORD* restore_error);
DWORD LaunchAsShellUser(const wchar_t* exe, const wchar_t* arguments, DWORD* restore_error);
DWORD ImpersonateSystem();
DWORD ImpersonateTrustedInstaller();

// with its id it names the process even after the id is reused
ULONGLONG ProcessCreationTime(DWORD process_id);
DWORD WaitForProcessExit(DWORD process_id, ULONGLONG creation_time, DWORD timeout_ms);

} // namespace win32ui
