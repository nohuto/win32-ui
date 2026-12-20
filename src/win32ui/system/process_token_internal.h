// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace win32ui
{

std::vector<BYTE> TokenInformation(HANDLE token, TOKEN_INFORMATION_CLASS type);
bool EnablePrivilege(HANDLE token, const wchar_t* name, TOKEN_PRIVILEGES* previous = nullptr);
// match holds the identity only when the token query returns ERROR_SUCCESS
DWORD CheckSystemToken(HANDLE token, bool* match);
DWORD CheckTrustedInstallerToken(HANDLE token, bool enabled_group, bool* match);
std::wstring ProcessImagePath(DWORD process_id);

inline DWORD LastError()
{
    const DWORD error = GetLastError();
    return error != ERROR_SUCCESS ? error : ERROR_GEN_FAILURE;
}

} // namespace win32ui
