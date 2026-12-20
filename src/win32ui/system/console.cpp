// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/system/console.h"

#include "win32ui/handle_owner.h"
#include "win32ui/system/strings.h"

#include <algorithm>
#include <string>

namespace win32ui
{

namespace
{

// windows 7 passes the pseudo handles of the parent console to gui children, invalid until attached
bool Usable(HANDLE handle)
{
    return handle && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN;
}

// opened per write, a console can appear later and a detach invalidates a kept handle
UniqueFile FallbackOutput()
{
    const auto open = [] { return UniqueFile(CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr)); };
    if (UniqueFile output = open())
    {
        return output;
    }
    // both calls fail once a concurrent write attached, its console serves this write too
    if (!AttachConsole(ATTACH_PARENT_PROCESS))
    {
        AllocConsole();
    }
    return open();
}

HANDLE StreamHandle(ConsoleStream stream)
{
    const HANDLE error = GetStdHandle(STD_ERROR_HANDLE);
    return stream == ConsoleStream::kError && Usable(error) ? error : GetStdHandle(STD_OUTPUT_HANDLE);
}

// both write calls may take less than asked
template <typename Write>
DWORD WriteAll(size_t count, Write write)
{
    for (size_t done = 0; done < count;)
    {
        DWORD written = 0;
        if (!write(done, static_cast<DWORD>((std::min<size_t>)(count - done, 16384)), &written))
        {
            const DWORD error = GetLastError();
            return error != ERROR_SUCCESS ? error : ERROR_WRITE_FAULT;
        }
        if (written == 0)
        {
            return ERROR_WRITE_FAULT;
        }
        done += written;
    }
    return ERROR_SUCCESS;
}

} // namespace

DWORD WriteConsoleText(HANDLE console, std::wstring_view text)
{
    return WriteAll(text.size(), [&](size_t offset, DWORD count, DWORD* written) {
        // surrogate pair split over two writes shows as two replacement characters
        if (offset + count < text.size() && count > 1 && IS_HIGH_SURROGATE(text[offset + count - 1]))
        {
            --count;
        }
        return WriteConsoleW(console, text.data() + offset, count, written, nullptr);
    });
}

DWORD WriteConsoleText(ConsoleStream stream, std::wstring_view text)
{
    HANDLE handle = StreamHandle(stream);
    UniqueFile fallback;
    if (!Usable(handle))
    {
        fallback = FallbackOutput();
        if (!fallback)
        {
            return ERROR_INVALID_HANDLE;
        }
        handle = fallback.get();
    }
    // character devices such as NUL are no console
    DWORD mode = 0;
    if (GetConsoleMode(handle, &mode))
    {
        return WriteConsoleText(handle, text);
    }
    const UINT code_page = GetConsoleOutputCP();
    const std::string narrow = WideToMultiByte(text, code_page ? code_page : CP_OEMCP);
    if (narrow.empty() && !text.empty())
    {
        return ERROR_NO_UNICODE_TRANSLATION;
    }
    return WriteAll(narrow.size(), [&](size_t offset, DWORD count, DWORD* written) { return WriteFile(handle, narrow.data() + offset, count, written, nullptr); });
}

bool AttachTerminal()
{
    return Usable(GetStdHandle(STD_ERROR_HANDLE)) || AttachConsole(ATTACH_PARENT_PROCESS);
}

} // namespace win32ui
