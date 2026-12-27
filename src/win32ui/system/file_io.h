// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace win32ui
{

enum class TextEncoding
{
    kUtf8,
    kUtf8Bom,
    kUtf16,
    kAnsi,
};

DWORD ReadFileBytes(const wchar_t* path, std::vector<unsigned char>* bytes, uint64_t max_bytes, const std::atomic_bool* cancel = nullptr);
DWORD ReadTextFile(const wchar_t* path, std::wstring* text, uint64_t max_bytes, bool ansi_fallback = true, TextEncoding* encoding = nullptr, const std::atomic_bool* cancel = nullptr);
std::wstring FileReadErrorText(DWORD error);

DWORD WriteAll(HANDLE file, std::string_view bytes);

std::wstring RandomFileSuffix(const wchar_t* extension);
// tries a file in it, a missing directory is created
bool IsWritableDirectory(const wchar_t* path);
// GetTempPath2W where it exists, SYSTEM then gets SystemTemp
DWORD TempDirectory(std::wstring* path);
DWORD CreateTempFolder(std::wstring_view prefix, std::wstring* path);
// both wait briefly while another process holds the file they replace
DWORD MoveFileTo(const wchar_t* from, const wchar_t* to, bool replace);
DWORD WriteFileAtomic(const wchar_t* path, std::string_view bytes);
// for writers that need a path, fill creates the file it is given (a \\?\ path), which then moves to path
DWORD WriteThroughFile(const wchar_t* path, bool replace, const std::function<DWORD(const std::wstring& staged)>& fill);
// unpaired surrogates give ERROR_NO_UNICODE_TRANSLATION in UTF-8, ansi isnt written
DWORD WriteTextFileAtomic(const wchar_t* path, std::wstring_view text, TextEncoding encoding = TextEncoding::kUtf8);

} // namespace win32ui
