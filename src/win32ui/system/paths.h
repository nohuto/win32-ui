// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <string>
#include <string_view>

namespace win32ui
{

std::wstring ModulePath(HMODULE module = nullptr);
std::wstring ModuleDirectory();
std::wstring FullPath(const wchar_t* path);
// most file apis stop unprefixed paths at MAX_PATH, CreateDirectoryW at 248, unless long paths are enabled for the process and the system
std::wstring ExtendedPath(const wchar_t* path);
std::wstring ParentDirectory(std::wstring_view path);
std::wstring JoinPath(std::wstring_view left, std::wstring_view right);
std::wstring FileName(std::wstring_view path);
std::wstring FileBaseName(std::wstring_view path);
std::wstring TrimTrailingSeparators(std::wstring path);
bool HasFileExtension(std::wstring_view path, std::wstring_view extension) noexcept;
std::wstring EnsureFileExtension(std::wstring path, std::wstring_view extension);
std::wstring ReplaceFileExtension(std::wstring path, std::wstring_view extension);
std::wstring SafeFileName(std::wstring_view name);

bool IsFile(const wchar_t* path);
bool IsDirectory(const wchar_t* path);
bool IsMissing(const wchar_t* path);
bool IsDriveAbsolute(std::wstring_view path) noexcept;
bool OnFixedDrive(std::wstring_view path) noexcept;
DWORD EnsureDirectory(const wchar_t* path);
std::wstring KnownFolderPath(const GUID& folder, DWORD flags = 0, HANDLE token = nullptr);

DWORD ForEachFile(const wchar_t* pattern, bool (*visit)(void* context, const WIN32_FIND_DATAW& data), void* context);

template <typename Visit>
DWORD ForEachFile(const wchar_t* pattern, Visit&& visit)
{
    auto call = [&visit](const WIN32_FIND_DATAW& data) -> bool { return visit(data); };
    return ForEachFile(pattern, [](void* context, const WIN32_FIND_DATAW& data) -> bool { return (*static_cast<decltype(call)*>(context))(data); }, &call);
}

} // namespace win32ui
