// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#define _CRT_RAND_S

#include "win32ui/system/file_io.h"

#include "win32ui/handle_owner.h"
#include "win32ui/system/error_text.h"
#include "win32ui/system/file_io_internal.h"
#include "win32ui/system/paths.h"
#include "win32ui/system/strings.h"
#include "win32ui/system_api.h"
#include "win32ui/text/text.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <initializer_list>
#include <optional>
#include <utility>

namespace win32ui
{
namespace
{

constexpr DWORD kChunkBytes = 1u << 20;
constexpr int kTempAttempts = 16;
constexpr int kMoveRetries = 20;
constexpr DWORD kMoveRetryMs = 25;

std::atomic<unsigned> g_suffix_sequence;

// MoveFileExW reports a held target as access denied too, a read-only file or a directory never clears
bool Replaceable(const wchar_t* path)
{
    const DWORD attributes = GetFileAttributesW(path);
    return attributes == INVALID_FILE_ATTRIBUTES || (attributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY)) == 0;
}

// own short name, the target name can already fill the component length limit
std::wstring StagedPath(const std::wstring& target)
{
    return target.substr(0, target.find_last_of(L"\\/") + 1) + RandomFileSuffix(L".tmp");
}

DWORD WriteParts(const wchar_t* path, std::initializer_list<std::string_view> parts)
{
    const std::wstring target = ExtendedPath(path);
    for (int attempt = 0; attempt < kTempAttempts; ++attempt)
    {
        const std::wstring temp_path = StagedPath(target);
        // DELETE lets a failed save delete the file by handle and shuts out openers that dont share delete
        const UniqueFile file(CreateFileW(temp_path.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file)
        {
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_EXISTS)
            {
                continue;
            }
            return error;
        }
        DWORD error = ERROR_SUCCESS;
        for (const std::string_view part : parts)
        {
            error = error == ERROR_SUCCESS ? WriteAll(file.get(), part) : error;
        }
        if (error == ERROR_SUCCESS && !FlushFileBuffers(file.get()))
        {
            error = GetLastError();
        }
        if (error == ERROR_SUCCESS)
        {
            error = MoveFileTo(temp_path.c_str(), target.c_str(), true);
        }
        if (error != ERROR_SUCCESS)
        {
            FILE_DISPOSITION_INFO dispose = {TRUE};
            SetFileInformationByHandle(file.get(), FileDispositionInfo, &dispose, sizeof(dispose));
        }
        return error;
    }
    return ERROR_FILE_EXISTS;
}

} // namespace

DWORD ReadFileBytes(const wchar_t* path, std::vector<unsigned char>* bytes, uint64_t max_bytes, const std::atomic_bool* cancel)
{
    bytes->clear();
    if (cancel && cancel->load())
    {
        return ERROR_CANCELLED;
    }
    const std::wstring extended = ExtendedPath(path);
    const UniqueFile file(CreateFileW(extended.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    LARGE_INTEGER size = {};
    if (!file || !GetFileSizeEx(file.get(), &size))
    {
        return GetLastError();
    }
    if (static_cast<uint64_t>(size.QuadPart) > max_bytes || static_cast<uint64_t>(size.QuadPart) > bytes->max_size())
    {
        return ERROR_FILE_TOO_LARGE;
    }
    return ReadExactly(file.get(), static_cast<size_t>(size.QuadPart), bytes, cancel);
}

DWORD ReadExactly(HANDLE file, size_t size, std::vector<unsigned char>* bytes, const std::atomic_bool* cancel)
{
    bytes->resize(size);
    if (cancel && cancel->load())
    {
        bytes->clear();
        return ERROR_CANCELLED;
    }
    for (size_t offset = 0; offset < size;)
    {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size - offset, kChunkBytes));
        DWORD read = 0;
        const BOOL ok = ReadFile(file, bytes->data() + offset, chunk, &read, nullptr);
        if (cancel && cancel->load())
        {
            bytes->clear();
            return ERROR_CANCELLED;
        }
        if (!ok || read == 0)
        {
            const DWORD error = ok ? ERROR_HANDLE_EOF : GetLastError();
            bytes->clear();
            return error;
        }
        offset += read;
    }
    return ERROR_SUCCESS;
}

std::wstring FileReadErrorText(DWORD error)
{
    switch (error)
    {
    case ERROR_FILE_TOO_LARGE:
        return Text(L"The file is too large.");
    case ERROR_INVALID_DATA:
        return Text(L"The file isn't valid text.");
    default:
        return FormatWin32Error(error);
    }
}

DWORD ReadTextFile(const wchar_t* path, std::wstring* text, uint64_t max_bytes, bool ansi_fallback, TextEncoding* encoding, const std::atomic_bool* cancel)
{
    text->clear();
    std::vector<unsigned char> bytes;
    // decoding takes int lengths
    if (const DWORD error = ReadFileBytes(path, &bytes, std::min<uint64_t>(max_bytes, INT_MAX), cancel); error != ERROR_SUCCESS)
    {
        return error;
    }
    std::string_view view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    std::optional<TextEncoding> found;
    if (view.starts_with("\xFF\xFE"))
    {
        if (view.size() % sizeof(wchar_t) == 0)
        {
            text->resize((view.size() - 2) / sizeof(wchar_t));
            std::memcpy(text->data(), view.data() + 2, view.size() - 2);
            found = TextEncoding::kUtf16;
        }
    }
    else
    {
        const bool bom = view.starts_with("\xEF\xBB\xBF");
        view.remove_prefix(bom ? 3 : 0);
        if (std::optional<std::wstring> wide = Utf8ToWide(view))
        {
            *text = std::move(*wide);
            found = bom ? TextEncoding::kUtf8Bom : TextEncoding::kUtf8;
        }
        // a utf8 acp would retry with replacement characters
        else if (!bom && ansi_fallback && GetACP() != CP_UTF8)
        {
            *text = MultiByteToWide(view, CP_ACP);
            if (!text->empty())
            {
                found = TextEncoding::kAnsi;
            }
        }
    }
    if (cancel && cancel->load())
    {
        text->clear();
        return ERROR_CANCELLED;
    }
    if (!found)
    {
        return ERROR_INVALID_DATA;
    }
    if (encoding)
    {
        *encoding = *found;
    }
    return ERROR_SUCCESS;
}

DWORD WriteAll(HANDLE file, std::string_view bytes)
{
    while (!bytes.empty())
    {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size(), kChunkBytes));
        DWORD written = 0;
        if (!WriteFile(file, bytes.data(), chunk, &written, nullptr))
        {
            return GetLastError();
        }
        if (written != chunk)
        {
            return ERROR_WRITE_FAULT;
        }
        bytes.remove_prefix(chunk);
    }
    return ERROR_SUCCESS;
}

std::wstring RandomFileSuffix(const wchar_t* extension)
{
    unsigned high = 0;
    unsigned low = 0;
    if (rand_s(&high) != 0 || rand_s(&low) != 0)
    {
        // the sequence keeps retries within one tick apart
        high = GetTickCount() + g_suffix_sequence.fetch_add(1, std::memory_order_relaxed);
        low = GetCurrentProcessId();
    }
    wchar_t suffix[20] = {};
    swprintf_s(suffix, L".%08x%08x", high, low);
    return std::wstring(suffix) + (extension ? extension : L"");
}

bool IsWritableDirectory(const wchar_t* path)
{
    if (EnsureDirectory(path) != ERROR_SUCCESS)
    {
        return false;
    }
    const std::wstring probe = JoinPath(path, RandomFileSuffix(L".probe"));
    const UniqueFile file(CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    return static_cast<bool>(file);
}

DWORD TempDirectory(std::wstring* path)
{
    static const auto temp_path2 = ImportProc<DWORD(WINAPI*)(DWORD, LPWSTR)>(L"kernel32.dll", "GetTempPath2W");
    std::wstring buffer(MAX_PATH + 1, L'\0');
    for (;;)
    {
        const DWORD size = static_cast<DWORD>(buffer.size());
        const DWORD length = temp_path2 ? temp_path2(size, buffer.data()) : GetTempPathW(size, buffer.data());
        if (length == 0)
        {
            return GetLastError();
        }
        if (length < size)
        {
            buffer.resize(length);
            *path = std::move(buffer);
            return ERROR_SUCCESS;
        }
        buffer.resize(length);
    }
}

DWORD CreateTempFolder(std::wstring_view prefix, std::wstring* path)
{
    std::wstring temp;
    if (const DWORD error = TempDirectory(&temp))
    {
        return error;
    }
    for (int attempt = 0; attempt < kTempAttempts; ++attempt)
    {
        std::wstring candidate = JoinPath(temp, std::wstring(prefix) + RandomFileSuffix(L"").substr(1));
        if (candidate.size() >= MAX_PATH - 12)
        {
            candidate = ExtendedPath(candidate.c_str());
        }
        if (CreateDirectoryW(candidate.c_str(), nullptr))
        {
            *path = std::move(candidate);
            return ERROR_SUCCESS;
        }
        if (GetLastError() != ERROR_ALREADY_EXISTS)
        {
            return GetLastError();
        }
    }
    return ERROR_ALREADY_EXISTS;
}

DWORD MoveFileTo(const wchar_t* from, const wchar_t* to, bool replace)
{
    const std::wstring source = ExtendedPath(from);
    const std::wstring target = ExtendedPath(to);
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    for (int retry = 0;; ++retry)
    {
        if (MoveFileExW(source.c_str(), target.c_str(), flags))
        {
            return ERROR_SUCCESS;
        }
        const DWORD error = GetLastError();
        const bool transient = error == ERROR_SHARING_VIOLATION || (error == ERROR_ACCESS_DENIED && Replaceable(target.c_str()));
        if (!replace || !transient || retry == kMoveRetries)
        {
            return error;
        }
        Sleep(kMoveRetryMs);
    }
}

DWORD WriteFileAtomic(const wchar_t* path, std::string_view bytes)
{
    return WriteParts(path, {bytes});
}

DWORD WriteThroughFile(const wchar_t* path, bool replace, const std::function<DWORD(const std::wstring& staged)>& fill)
{
    const std::wstring target = ExtendedPath(path);
    const std::wstring staged = StagedPath(target);
    DWORD error = fill(staged);
    if (error == ERROR_SUCCESS)
    {
        error = MoveFileTo(staged.c_str(), target.c_str(), replace);
    }
    if (error != ERROR_SUCCESS)
    {
        DeleteFileW(staged.c_str());
    }
    return error;
}

DWORD WriteTextFileAtomic(const wchar_t* path, std::wstring_view text, TextEncoding encoding)
{
    if (encoding == TextEncoding::kUtf16)
    {
        return WriteParts(path, {std::string_view("\xFF\xFE", 2), std::string_view(reinterpret_cast<const char*>(text.data()), text.size() * sizeof(wchar_t))});
    }
    if (encoding == TextEncoding::kAnsi)
    {
        return ERROR_INVALID_PARAMETER;
    }
    const std::optional<std::string> bytes = WideToUtf8(text);
    if (!bytes)
    {
        return ERROR_NO_UNICODE_TRANSLATION;
    }
    return WriteParts(path, {encoding == TextEncoding::kUtf8Bom ? std::string_view("\xEF\xBB\xBF", 3) : std::string_view(), *bytes});
}

} // namespace win32ui
