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
// ERROR_SUCCESS for a match, ERROR_NOT_FOUND for another identity, else the query error
DWORD CheckSystemToken(HANDLE token);
DWORD CheckTrustedInstallerToken(HANDLE token, bool enabled_group);
std::wstring ProcessImagePath(DWORD process_id);

inline DWORD LastError()
{
    const DWORD error = GetLastError();
    return error != ERROR_SUCCESS ? error : ERROR_GEN_FAILURE;
}

}
