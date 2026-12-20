// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/system/error_text.h"

#include "win32ui/handle_owner.h"
#include "win32ui/system/strings.h"
#include "win32ui/text/text.h"

#include <winhttp.h>
#include <winternl.h>

#include <cwctype>
#include <string_view>

namespace win32ui
{
namespace
{

// system allocates the buffer, so long messages arent cut off
std::wstring Format(DWORD flags, HMODULE module, DWORD code)
{
    UniqueLocal<wchar_t*> buffer;
    const DWORD length = FormatMessageW(flags | FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS, module, code, 0, reinterpret_cast<wchar_t*>(buffer.put()), 0, nullptr);
    std::wstring_view text(buffer.get(), buffer ? length : 0);
    while (!text.empty() && iswspace(text.back()))
    {
        text.remove_suffix(1);
    }
    return std::wstring(text);
}

} // namespace

std::wstring FormatWin32Error(DWORD code)
{
    if (code == ERROR_SUCCESS)
    {
        return {};
    }
    std::wstring text = code >= WINHTTP_ERROR_BASE && code <= WINHTTP_ERROR_LAST ? FormatModuleError(code, L"winhttp.dll") : Format(FORMAT_MESSAGE_FROM_SYSTEM, nullptr, code);
    if (text.empty())
    {
        text = Text(L"Unknown error.");
        text += L'\n';
        text += FormatHex(code, 8);
    }
    return text;
}

std::wstring FormatModuleError(DWORD code, const wchar_t* module)
{
    HMODULE handle = module ? GetModuleHandleW(module) : nullptr;
    return Format(handle ? FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_FROM_SYSTEM : FORMAT_MESSAGE_FROM_SYSTEM, handle, code);
}

DWORD Win32FromNtStatus(LONG status) noexcept
{
    return status >= 0 ? ERROR_SUCCESS : RtlNtStatusToDosError(status);
}

DWORD Win32FromHResult(HRESULT hr) noexcept
{
    if (SUCCEEDED(hr))
    {
        return ERROR_SUCCESS;
    }
    return HRESULT_FACILITY(hr) == FACILITY_WIN32 ? HRESULT_CODE(hr) : static_cast<DWORD>(hr);
}

} // namespace win32ui
