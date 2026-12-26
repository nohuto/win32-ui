// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/system/shell_open.h"

#include "win32ui/dialog/message_dialog.h"
#include "win32ui/handle_owner.h"
#include "win32ui/system/error_text.h"
#include "win32ui/system/process_launch_internal.h"
#include "win32ui/system/process_token.h"
#include "win32ui/text/text.h"

#include <shlobj.h>

namespace win32ui
{

void ShellOpen(HWND owner, const wchar_t* target, const wchar_t* file_class)
{
    if (const DWORD error = ShellLaunch(owner, L"open", target, nullptr, file_class); error != ERROR_SUCCESS && error != ERROR_CANCELLED)
    {
        ShowMessage(owner, {.title = Text(L"Error"), .message = FormatWin32Error(error)});
    }
}

void RevealInExplorer(HWND owner, const std::wstring& path)
{
    UniqueCoTask<PIDLIST_ABSOLUTE> item;
    // shell under another account fails only after a long wait, an empty path would open the desktop
    if (path.empty() || !ShellUserMatchesProcess() || FAILED(SHParseDisplayName(path.c_str(), nullptr, item.put(), 0, nullptr)) || FAILED(SHOpenFolderAndSelectItems(item.get(), 0, nullptr, 0)))
    {
        ShowMessage(owner, {.title = Text(L"Error"), .message = Text(L"The file couldn't be shown in Explorer."), .details = path});
    }
}

} // namespace win32ui
