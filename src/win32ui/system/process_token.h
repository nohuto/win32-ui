// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/handle_owner.h"

#include <windows.h>

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace win32ui
{

bool IsProcessElevated();
bool IsProcessSystem();
bool IsProcessTrustedInstaller();
bool IsProcessPrivileged();
// TrustedInstaller, SYSTEM or Administrator, empty with normal rights
std::wstring ProcessRightsName();
bool IsUacEnabled();

// scopes on any thread share the token, the last one restores the state from before the first, a failed restore is retried by the next last one
class PrivilegeScope
{
  public:
    explicit PrivilegeScope(std::initializer_list<const wchar_t*> names);
    ~PrivilegeScope();
    PrivilegeScope(const PrivilegeScope&) = delete;
    PrivilegeScope& operator=(const PrivilegeScope&) = delete;

    bool held() const noexcept
    {
        return held_;
    }

  private:
    UniqueHandle token_;
    std::vector<LUID> enabled_;
    bool held_ = false;
};

std::wstring TokenUserSid(HANDLE token);
const std::wstring& ProcessUserSid();
std::wstring AccountName(std::wstring_view sid_text);
// netbios name read once, windows changes it only at restart, empty when unknown
const std::wstring& ComputerName();
// folder above it counts too
bool IsWritableByNonAdmins(std::wstring_view path);
UniqueHandle OpenShellToken(DWORD access);
bool ShellUserMatchesProcess();
std::wstring ShellUserDocuments();

} // namespace win32ui
