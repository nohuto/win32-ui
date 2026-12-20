// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/system/paths.h"

#include "win32ui/handle_owner.h"
#include "win32ui/system/strings.h"
#include "win32ui/system_api.h"

#include <shlobj.h>

#include <algorithm>
#include <cwctype>
#include <vector>

namespace win32ui
{
namespace
{

constexpr DWORD kMaxLongPath = 32768;

std::wstring_view NameOf(std::wstring_view path) noexcept
{
    const size_t separator = path.find_last_of(L"\\/");
    return separator == std::wstring_view::npos ? path : path.substr(separator + 1);
}

bool IsSeparator(std::wstring_view path, size_t index) noexcept
{
    return index < path.size() && (path[index] == L'\\' || path[index] == L'/');
}

bool IsDevicePath(std::wstring_view path) noexcept
{
    return path.size() >= 4 && IsSeparator(path, 0) && IsSeparator(path, 1) && (path[2] == L'?' || path[2] == L'.') && IsSeparator(path, 3);
}

// before Windows 11 NUL.txt and NUL .txt still name the NUL device
bool IsDeviceName(std::wstring_view name) noexcept
{
    std::wstring_view stem = name.substr(0, name.find(L'.'));
    stem = stem.substr(0, stem.find_last_not_of(L' ') + 1);
    if (stem.size() == 3)
    {
        return EqualsInsensitive(stem, L"CON") || EqualsInsensitive(stem, L"PRN") || EqualsInsensitive(stem, L"AUX") || EqualsInsensitive(stem, L"NUL");
    }
    const wchar_t digit = stem.size() == 4 ? stem[3] : 0;
    return (EqualsInsensitive(stem.substr(0, 3), L"COM") || EqualsInsensitive(stem.substr(0, 3), L"LPT")) && ((digit >= L'0' && digit <= L'9') || digit == L'\x00B9' || digit == L'\x00B2' || digit == L'\x00B3');
}

// roots like PathCchRemoveFileSpec, \\.\C: is the volume
size_t RootLength(std::wstring_view path) noexcept
{
    const auto is_separator = [&](size_t index) { return IsSeparator(path, index); };
    const auto share_end = [&](size_t start) {
        const size_t server_end = path.find_first_of(L"\\/", start);
        const size_t end = server_end == std::wstring_view::npos ? server_end : path.find_first_of(L"\\/", server_end + 1);
        return end == std::wstring_view::npos ? path.size() : end;
    };
    if (IsDevicePath(path))
    {
        if (path.size() >= 8 && EqualsInsensitive(path.substr(4, 3), L"UNC") && is_separator(7))
        {
            return share_end(8);
        }
        // \\?\GLOBALROOT\Device\HarddiskVolume1 is the volume, other GLOBALROOT paths have the plain device root
        if (path.size() > 22 && EqualsInsensitive(path.substr(4, 10), L"GLOBALROOT") && is_separator(14) && EqualsInsensitive(path.substr(15, 6), L"Device") &&
            is_separator(21) && !is_separator(22))
        {
            const size_t end = share_end(15);
            // \\?\GLOBALROOT\Device\Mup\server\share is \\server\share
            if (end == 25 && EqualsInsensitive(path.substr(22, 3), L"Mup") && is_separator(end))
            {
                return share_end(26);
            }
            return end < path.size() ? end + 1 : end;
        }
        const size_t end = path.find_first_of(L"\\/", 4);
        return end == std::wstring_view::npos ? path.size() : end + 1;
    }
    if (is_separator(0) && is_separator(1))
    {
        return share_end(2);
    }
    if (path.size() >= 2 && path[1] == L':')
    {
        return is_separator(2) ? 3 : 2;
    }
    return is_separator(0) ? 1 : 0;
}

// attributes describe a link itself and can fail on a share root, only those need the handle that follows the link
bool IsUsableDirectory(const wchar_t* path) noexcept
{
    const DWORD attributes = GetFileAttributesW(path);
    if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT))
    {
        return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    const UniqueFile file(CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    BY_HANDLE_FILE_INFORMATION info;
    return file && GetFileInformationByHandle(file.get(), &info) && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

} // namespace

std::wstring ModulePath(HMODULE module)
{
    std::wstring path;
    for (DWORD capacity = MAX_PATH;; capacity = std::min(capacity * 2, kMaxLongPath))
    {
        path.resize(capacity);
        const DWORD length = GetModuleFileNameW(module, path.data(), capacity);
        if (length == 0)
        {
            return {};
        }
        if (length < capacity)
        {
            path.resize(length);
            return path;
        }
        if (capacity == kMaxLongPath)
        {
            return {};
        }
    }
}

std::wstring ModuleDirectory()
{
    return ParentDirectory(ModulePath());
}

std::wstring FullPath(const wchar_t* path)
{
    std::wstring full(MAX_PATH, L'\0');
    for (;;)
    {
        const DWORD length = *path ? GetFullPathNameW(path, static_cast<DWORD>(full.size()), full.data(), nullptr) : 0;
        if (length == 0)
        {
            return path;
        }
        // needed size includes the null, the written length doesnt
        if (length < full.size())
        {
            full.resize(length);
            return full;
        }
        full.resize(length);
    }
}

std::wstring ExtendedPath(const wchar_t* path)
{
    const std::wstring full = FullPath(path);
    if (IsDevicePath(full))
    {
        return full;
    }
    if (IsSeparator(full, 0) && IsSeparator(full, 1))
    {
        return L"\\\\?\\UNC" + full.substr(1);
    }
    return IsDriveAbsolute(full) ? L"\\\\?\\" + full : full;
}

std::wstring ParentDirectory(std::wstring_view path)
{
    const size_t root = RootLength(path);
    const size_t separator = path.find_last_of(L"\\/");
    return std::wstring(path.substr(0, separator == std::wstring_view::npos || separator < root ? root : separator));
}

std::wstring JoinPath(std::wstring_view left, std::wstring_view right)
{
    if (left.empty() || IsDevicePath(right))
    {
        return std::wstring(right);
    }
    std::wstring path(left);
    // PathCchCombine only takes backslash separators
    if (path.back() == L'/')
    {
        path.back() = L'\\';
    }
    // PathCchCombine caps at MAX_PATH, drops \\?\ and reads the dot of \\.\ as a folder, those paths join below
    static const auto combine = ImportProc<HRESULT(WINAPI*)(PWSTR, size_t, PCWSTR, PCWSTR)>(L"kernelbase.dll", "PathCchCombine");
    wchar_t combined[MAX_PATH];
    if (combine && !IsDevicePath(left) && SUCCEEDED(combine(combined, MAX_PATH, path.c_str(), std::wstring(right).c_str())))
    {
        return combined;
    }
    if (right.empty())
    {
        return path;
    }
    const size_t right_root = RootLength(right);
    if (right_root > 1 || (right_root == 1 && RootLength(path) == 0))
    {
        return std::wstring(right);
    }
    if (right_root == 1)
    {
        path.resize(RootLength(path));
        right.remove_prefix(1);
    }
    if (path.back() != L'\\')
    {
        path.push_back(L'\\');
    }
    path.append(right);
    return path;
}

std::wstring FileName(std::wstring_view path)
{
    return std::wstring(NameOf(path));
}

std::wstring FileBaseName(std::wstring_view path)
{
    const std::wstring_view name = NameOf(path);
    const size_t dot = name.find_last_of(L'.');
    return std::wstring(dot == std::wstring_view::npos || dot == 0 ? name : name.substr(0, dot));
}

std::wstring TrimTrailingSeparators(std::wstring path)
{
    path.resize(path.find_last_not_of(L"\\/") + 1);
    return path;
}

bool HasFileExtension(std::wstring_view path, std::wstring_view extension) noexcept
{
    const std::wstring_view name = NameOf(path);
    const size_t dot = name.find_last_of(L'.');
    return dot != std::wstring_view::npos && EqualsInsensitive(name.substr(dot), extension);
}

std::wstring EnsureFileExtension(std::wstring path, std::wstring_view extension)
{
    if (!path.empty() && !HasFileExtension(path, extension))
    {
        path.append(extension);
    }
    return path;
}

std::wstring ReplaceFileExtension(std::wstring path, std::wstring_view extension)
{
    const std::wstring_view name = NameOf(path);
    if (const size_t dot = name.rfind(L'.'); dot != std::wstring_view::npos)
    {
        path.erase(path.size() - name.size() + dot);
    }
    return path.append(extension);
}

std::wstring SafeFileName(std::wstring_view name)
{
    std::wstring result(name);
    const auto forbidden = [](wchar_t character) {
        return character < 32 || std::wstring_view(L"<>:\"/\\|?*").find(character) != std::wstring_view::npos;
    };
    std::ranges::replace_if(result, forbidden, L'_');
    result.resize(result.find_last_not_of(L" .") + 1);
    result.erase(0, result.find_first_not_of(L' '));
    if (IsDeviceName(result))
    {
        result.insert(0, 1, L'_');
    }
    return result;
}

bool IsFile(const wchar_t* path)
{
    const DWORD attributes = GetFileAttributesW(ExtendedPath(path).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool IsDirectory(const wchar_t* path)
{
    const DWORD attributes = GetFileAttributesW(ExtendedPath(path).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool IsDriveAbsolute(std::wstring_view path) noexcept
{
    return path.size() >= 3 && iswalpha(path[0]) && path[1] == L':' && IsSeparator(path, 2);
}

bool OnFixedDrive(std::wstring_view path) noexcept
{
    if (!IsDriveAbsolute(path))
    {
        return false;
    }
    const wchar_t root[] = {path[0], L':', L'\\', L'\0'};
    const UINT type = GetDriveTypeW(root);
    return type == DRIVE_FIXED || type == DRIVE_RAMDISK;
}

bool IsMissing(const wchar_t* path)
{
    const std::wstring extended = ExtendedPath(path);
    if (GetFileAttributesW(extended.c_str()) != INVALID_FILE_ATTRIBUTES)
    {
        return false;
    }
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

// SHCreateDirectoryExW rejects relative paths and stops at 248 characters, prefixed or not
DWORD EnsureDirectory(const wchar_t* path)
{
    const std::wstring full = ExtendedPath(path);
    const size_t root = RootLength(full);
    std::vector<size_t> ends = {full.size()};
    // below a dangling link every create fails with path not found, climbing again would never end
    bool descending = false;
    while (!ends.empty())
    {
        const std::wstring directory = full.substr(0, ends.back());
        const DWORD error = CreateDirectoryW(directory.c_str(), nullptr) ? ERROR_SUCCESS : GetLastError();
        if (error == ERROR_PATH_NOT_FOUND && !descending && directory.size() > root)
        {
            const size_t separator = directory.find_last_of(L"\\/");
            ends.push_back(separator == std::wstring::npos || separator < root ? root : separator);
        }
        else if (error != ERROR_SUCCESS && !IsUsableDirectory(directory.c_str()))
        {
            // an ancestor in the way keeps the error of the requested path
            return error == ERROR_ALREADY_EXISTS && ends.size() > 1 ? ERROR_PATH_NOT_FOUND : error;
        }
        else
        {
            descending = true;
            ends.pop_back();
        }
    }
    return ERROR_SUCCESS;
}

std::wstring KnownFolderPath(const GUID& folder, DWORD flags, HANDLE token)
{
    UniqueCoTask<PWSTR> path;
    if (FAILED(SHGetKnownFolderPath(folder, flags, token, path.put())) || !path)
    {
        return {};
    }
    return path.get();
}

DWORD ForEachFile(const wchar_t* pattern, bool (*visit)(void* context, const WIN32_FIND_DATAW& data), void* context)
{
    const std::wstring_view search(pattern);
    std::wstring extended;
    if (!IsDevicePath(search) && (search.size() >= MAX_PATH || GetFullPathNameW(pattern, 0, nullptr, nullptr) > MAX_PATH))
    {
        const auto mask = NameOf(search);
        const std::wstring directory(search.substr(0, search.size() - mask.size()));
        extended = ExtendedPath(directory.empty() ? L".\\" : directory.c_str());
        extended.append(mask);
        pattern = extended.c_str();
    }
    WIN32_FIND_DATAW data;
    // Vista rejects FindExInfoBasic and FIND_FIRST_EX_LARGE_FETCH
    UniqueFind find(FindFirstFileExW(pattern, FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH));
    if (!find && GetLastError() == ERROR_INVALID_PARAMETER)
    {
        find.reset(FindFirstFileW(pattern, &data));
    }
    if (!find)
    {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : error;
    }
    do
    {
        const wchar_t* name = data.cFileName;
        if (name[0] == L'.' && (name[1] == 0 || (name[1] == L'.' && name[2] == 0)))
        {
            continue;
        }
        if (!visit(context, data))
        {
            return ERROR_SUCCESS;
        }
    } while (FindNextFileW(find.get(), &data));
    const DWORD error = GetLastError();
    return error == ERROR_NO_MORE_FILES ? ERROR_SUCCESS : error;
}

} // namespace win32ui
