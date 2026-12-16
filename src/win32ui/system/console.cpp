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

HANDLE FallbackOutput()
{
    static const UniqueFile output = [] {
        if (Usable(GetStdHandle(STD_OUTPUT_HANDLE)))
        {
            return UniqueFile();
        }
        if (!AttachConsole(ATTACH_PARENT_PROCESS))
        {
            AllocConsole();
        }
        return UniqueFile(CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
    }();
    return output.get();
}

// read on every write, attaching and SetStdHandle change them
HANDLE StreamHandle(ConsoleStream stream)
{
    const HANDLE fallback = FallbackOutput();
    const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    const HANDLE error = GetStdHandle(STD_ERROR_HANDLE);
    if (stream == ConsoleStream::kError && Usable(error))
    {
        return error;
    }
    return Usable(output) ? output : fallback;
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

}

DWORD WriteConsoleText(ConsoleStream stream, std::wstring_view text)
{
    const HANDLE handle = StreamHandle(stream);
    if (!Usable(handle))
    {
        return ERROR_INVALID_HANDLE;
    }
    // character devices such as NUL are no console
    DWORD mode = 0;
    if (GetConsoleMode(handle, &mode))
    {
        return WriteAll(text.size(), [&](size_t offset, DWORD count, DWORD* written) {
            // surrogate pair split over two writes shows as two replacement characters
            if (offset + count < text.size() && count > 1 && IS_HIGH_SURROGATE(text[offset + count - 1]))
            {
                --count;
            }
            return WriteConsoleW(handle, text.data() + offset, count, written, nullptr);
        });
    }
    const UINT code_page = GetConsoleOutputCP();
    const std::string narrow = WideToMultiByte(text, code_page ? code_page : CP_OEMCP);
    // empty output for non-empty text means the conversion failed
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

}
