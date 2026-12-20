// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/system/shell_open.h"

#include "win32ui/handle_owner.h"
#include "win32ui/system/error_text.h"
#include "win32ui/system/process_launch_internal.h"

#include <shlobj.h>

namespace win32ui
{

DWORD ShellOpen(HWND owner, const wchar_t* target, const wchar_t* file_class)
{
    return ShellLaunch(owner, L"open", target, nullptr, file_class);
}

DWORD RevealInExplorer(const wchar_t* path)
{
    if (!path || !*path)
    {
        return ERROR_INVALID_PARAMETER;
    }
    UniqueCoTask<PIDLIST_ABSOLUTE> item;
    HRESULT hr = SHParseDisplayName(path, nullptr, item.put(), 0, nullptr);
    if (SUCCEEDED(hr))
    {
        hr = SHOpenFolderAndSelectItems(item.get(), 0, nullptr, 0);
    }
    return Win32FromHResult(hr);
}

} // namespace win32ui
