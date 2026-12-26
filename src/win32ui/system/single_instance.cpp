// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/system/single_instance.h"

#include "win32ui/handle_owner.h"
#include "win32ui/system/process_launch.h"
#include "win32ui/system/process_token.h"
#include "win32ui/system/process_token_internal.h"
#include "win32ui/system/strings.h"
#include "win32ui/system_api.h"

#include <cwchar>

namespace win32ui
{

namespace
{

// both sides read the image path the same way, subst drives and short names dont matter
bool RunsThisExe(DWORD process_id)
{
    static const std::wstring own_image = ProcessImagePath(GetCurrentProcessId());
    DWORD own_session = 0;
    DWORD session = 0;
    if (process_id == GetCurrentProcessId() || own_image.empty() ||
        !ProcessIdToSessionId(GetCurrentProcessId(), &own_session) || !ProcessIdToSessionId(process_id, &session) || session != own_session)
    {
        return false;
    }
    return EqualsInsensitive(ProcessImagePath(process_id), own_image);
}

struct InstanceSearch
{
    const wchar_t* property;
    DWORD skip_id;
    ULONGLONG skip_created;
    HWND found;
};

BOOL CALLBACK FindInstanceProc(HWND window, LPARAM lparam)
{
    auto* search = reinterpret_cast<InstanceSearch*>(lparam);
    DWORD process_id = 0;
    if (!GetPropW(window, search->property) || !GetWindowThreadProcessId(window, &process_id) ||
        (process_id == search->skip_id && (search->skip_created == 0 || ProcessCreationTime(process_id) == search->skip_created)) ||
        !RunsThisExe(process_id))
    {
        return TRUE;
    }
    search->found = window;
    return FALSE;
}

} // namespace

HWND FindInstanceWindow(const wchar_t* property, DWORD wait_ms, DWORD skip_id, ULONGLONG skip_created)
{
    const ULONGLONG end = GetTickCount64() + wait_ms;
    for (;;)
    {
        InstanceSearch search{property, skip_id, skip_created, nullptr};
        EnumWindows(FindInstanceProc, reinterpret_cast<LPARAM>(&search));
        if (search.found || GetTickCount64() >= end)
        {
            return search.found;
        }
        Sleep(50);
    }
}

void AcceptInstanceText(HWND window, const wchar_t* property)
{
    if (IsProcessPrivileged() && IsUacEnabled())
    {
        // vista only has the process wide filter
        static const auto filter_window = ImportProc<BOOL(WINAPI*)(HWND, UINT, DWORD, void*)>(L"user32.dll", "ChangeWindowMessageFilterEx");
        if (filter_window)
        {
            constexpr DWORD kAllow = 1;
            filter_window(window, WM_COPYDATA, kAllow, nullptr);
        }
        else
        {
            ChangeWindowMessageFilter(WM_COPYDATA, MSGFLT_ADD);
        }
    }
    SetPropW(window, property, reinterpret_cast<HANDLE>(static_cast<INT_PTR>(1)));
}

DWORD SendInstanceText(HWND window, ULONG_PTR id, std::wstring_view text, DWORD timeout_ms)
{
    DWORD process_id = 0;
    if (text.empty() || text.size() >= MAXDWORD / sizeof(wchar_t) || !GetWindowThreadProcessId(window, &process_id))
    {
        return ERROR_INVALID_PARAMETER;
    }
    const std::wstring data(text);
    const UniqueNative<HWND, DestroyWindow> sender(CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr));
    if (!sender)
    {
        return GetLastError();
    }
    AllowSetForegroundWindow(process_id);
    COPYDATASTRUCT copy = {};
    copy.dwData = id;
    copy.cbData = static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t));
    copy.lpData = const_cast<wchar_t*>(data.c_str());
    DWORD_PTR accepted = 0;
    // send can fail without an error
    SetLastError(ERROR_SUCCESS);
    if (!SendMessageTimeoutW(window, WM_COPYDATA, reinterpret_cast<WPARAM>(sender.get()), reinterpret_cast<LPARAM>(&copy), SMTO_ABORTIFHUNG, timeout_ms, &accepted))
    {
        return LastError();
    }
    return accepted ? ERROR_SUCCESS : ERROR_NOT_SUPPORTED;
}

bool ReadInstanceText(WPARAM wparam, LPARAM lparam, size_t max_chars, ULONG_PTR* id, std::wstring* text)
{
    const auto* copy = reinterpret_cast<const COPYDATASTRUCT*>(lparam);
    DWORD sender_id = 0;
    if (!copy || !copy->lpData || copy->cbData < 2 * sizeof(wchar_t) || copy->cbData % sizeof(wchar_t) != 0 ||
        copy->cbData / sizeof(wchar_t) - 1 > max_chars)
    {
        return false;
    }
    const auto* chars = static_cast<const wchar_t*>(copy->lpData);
    const size_t length = copy->cbData / sizeof(wchar_t) - 1;
    if (chars[length] != L'\0' || std::wmemchr(chars, L'\0', length) ||
        !GetWindowThreadProcessId(reinterpret_cast<HWND>(wparam), &sender_id) || !RunsThisExe(sender_id))
    {
        return false;
    }
    *id = copy->dwData;
    text->assign(chars, length);
    return true;
}

} // namespace win32ui
