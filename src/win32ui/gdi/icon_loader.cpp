// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/gdi/icon_loader.h"

#include "win32ui/gdi/icon_loader_internal.h"
#include "win32ui/handle_owner.h"
#include "win32ui/system/paths.h"
#include "win32ui/system_api.h"
#include "win32ui/window_metrics.h"

#include <algorithm>
#include <span>

namespace win32ui
{

namespace
{

HICON LoadScaledDown(HINSTANCE instance, PCWSTR name, int size)
{
    static const auto load = ImportProc<HRESULT(WINAPI*)(HINSTANCE, PCWSTR, int, int, HICON*)>(L"comctl32.dll", "LoadIconWithScaleDown");
    HICON icon = nullptr;
    return load && SUCCEEDED(load(instance, name, size, size, &icon)) ? icon : nullptr;
}

int IconSize(int dip, UINT dpi)
{
    return Scale(dip, dpi ? dpi : DpiForWindow(nullptr));
}

HICON LoadIconImage(HMODULE module, PCWSTR name, int pixels)
{
    return static_cast<HICON>(LoadImageW(module, name, IMAGE_ICON, pixels, pixels, module ? LR_DEFAULTCOLOR : LR_LOADFROMFILE));
}

// shell resource lookup can silently redirect to satellite files, ntdll resource walks trust every offset in the file
DWORD LoadModuleIcon(PCWSTR filename, int selector, int pixels, UniqueIcon* icon)
{
    static const auto nt_header = ImportProc<LONG(NTAPI*)(ULONG, void*, ULONGLONG, PIMAGE_NT_HEADERS*)>(L"ntdll.dll", "RtlImageNtHeaderEx");
    static const auto directory_data = ImportProc<void*(NTAPI*)(void*, BOOLEAN, USHORT, ULONG*)>(L"ntdll.dll", "RtlImageDirectoryEntryToData");
    static const auto rva_to_va = ImportProc<BYTE*(NTAPI*)(PIMAGE_NT_HEADERS, void*, ULONG, PIMAGE_SECTION_HEADER*)>(L"ntdll.dll", "RtlImageRvaToVa");
    IconFile file;
    if (const DWORD error = file.Open(filename))
    {
        return error;
    }
    auto* base = static_cast<BYTE*>(file.view.get());
    const auto length = static_cast<ULONGLONG>(file.size.QuadPart);
    const auto inside = [&](const void* data, ULONGLONG size) {
        const auto offset = reinterpret_cast<ULONG_PTR>(data) - reinterpret_cast<ULONG_PTR>(base);
        return data && offset <= length && size <= length - offset;
    };
    PIMAGE_NT_HEADERS headers = nullptr;
    if (!nt_header || !directory_data || !rva_to_va || nt_header(0, base, length, &headers) < 0)
    {
        return ERROR_INVALID_DATA;
    }
    // nt header check stops at the file header, directory lookup reads the optional header
    if (!inside(headers, sizeof(IMAGE_NT_HEADERS64)) || !inside(IMAGE_FIRST_SECTION(headers), headers->FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER)))
    {
        return ERROR_INVALID_DATA;
    }
    ULONG size = 0;
    const auto* root = static_cast<const BYTE*>(directory_data(base, FALSE, IMAGE_DIRECTORY_ENTRY_RESOURCE, &size));
    if (!root)
    {
        return ERROR_RESOURCE_NAME_NOT_FOUND;
    }
    if (!inside(root, size))
    {
        return ERROR_INVALID_DATA;
    }
    using Entries = std::span<const IMAGE_RESOURCE_DIRECTORY_ENTRY>;
    const auto entries = [&](ULONG offset) -> Entries {
        if (offset > size || size - offset < sizeof(IMAGE_RESOURCE_DIRECTORY))
        {
            return {};
        }
        const auto* directory = reinterpret_cast<const IMAGE_RESOURCE_DIRECTORY*>(root + offset);
        const ULONG count = directory->NumberOfNamedEntries + directory->NumberOfIdEntries;
        const bool fits = count <= (size - offset - sizeof(*directory)) / sizeof(IMAGE_RESOURCE_DIRECTORY_ENTRY);
        return {reinterpret_cast<const IMAGE_RESOURCE_DIRECTORY_ENTRY*>(directory + 1), fits ? count : 0};
    };
    const auto find = [](Entries list, ULONG_PTR id) -> const IMAGE_RESOURCE_DIRECTORY_ENTRY* {
        const auto found = std::ranges::find_if(list, [id](const IMAGE_RESOURCE_DIRECTORY_ENTRY& entry) { return !entry.NameIsString && entry.Id == id; });
        return found == list.end() ? nullptr : &*found;
    };
    const auto below = [&](const IMAGE_RESOURCE_DIRECTORY_ENTRY* entry) {
        return entry && entry->DataIsDirectory ? entries(entry->OffsetToDirectory) : Entries{};
    };
    const auto data = [&](const IMAGE_RESOURCE_DIRECTORY_ENTRY* entry, ULONG* bytes) -> BYTE* {
        if (!entry || entry->DataIsDirectory || entry->OffsetToData > size || size - entry->OffsetToData < sizeof(IMAGE_RESOURCE_DATA_ENTRY))
        {
            return nullptr;
        }
        const auto* item = reinterpret_cast<const IMAGE_RESOURCE_DATA_ENTRY*>(root + entry->OffsetToData);
        auto* result = rva_to_va(headers, base, item->OffsetToData, nullptr);
        *bytes = item->Size;
        return item->Size && inside(result, item->Size) ? result : nullptr;
    };
    const auto types = entries(0);
    const auto groups = below(find(types, reinterpret_cast<ULONG_PTR>(RT_GROUP_ICON)));
    const IMAGE_RESOURCE_DIRECTORY_ENTRY* group = nullptr;
    if (selector < 0)
    {
        group = find(groups, static_cast<ULONG_PTR>(-selector));
    }
    else if (static_cast<size_t>(selector) < groups.size())
    {
        group = &groups[selector];
    }
    const auto languages = below(group);
    if (languages.empty())
    {
        return ERROR_RESOURCE_NAME_NOT_FOUND;
    }
    const auto* preferred = find(languages, GetThreadUILanguage());
    const auto* language = preferred ? preferred : &languages.front();
    ULONG bytes = 0;
    // lookup takes no size, the directory has a six byte header and fourteen bytes per image
    auto* directory = data(language, &bytes);
    const auto* header = reinterpret_cast<const WORD*>(directory);
    if (!directory || bytes < 6 || header[0] || header[1] != 1 || !header[2] || header[2] > (bytes - 6) / 14)
    {
        return ERROR_INVALID_DATA;
    }
    const int id = LookupIconIdFromDirectoryEx(directory, TRUE, pixels, pixels, LR_DEFAULTCOLOR);
    const auto images = below(find(below(find(types, reinterpret_cast<ULONG_PTR>(RT_ICON))), id));
    const auto* image = find(images, language->Id);
    if (auto* bits = data(image ? image : find(images, LANG_NEUTRAL), &bytes))
    {
        icon->reset(CreateIconFromResourceEx(bits, bytes, TRUE, 0x30000, pixels, pixels, LR_DEFAULTCOLOR));
    }
    return *icon ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}

bool ImageListAddOrBlank(HIMAGELIST list, HICON icon, int size)
{
    if (icon)
    {
        return ImageList_AddIcon(list, icon) >= 0;
    }
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = size;
    info.bmiHeader.biHeight = -size;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    const UniqueGdiObject<HBITMAP> blank(CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0));
    return blank && ImageList_Add(list, blank.get(), nullptr) >= 0;
}

}

HICON LoadIconResource(int resource_id, UINT dpi)
{
    if (resource_id == 0)
    {
        return nullptr;
    }
    HINSTANCE instance = GetModuleHandleW(nullptr);
    const int scaled = IconSize(kIconDip, dpi);
    HICON icon = LoadScaledDown(instance, MAKEINTRESOURCEW(resource_id), scaled);
    if (!icon)
    {
        icon = LoadIconImage(instance, MAKEINTRESOURCEW(resource_id), scaled);
    }
    return icon;
}

HICON LoadSystemIcon(PCWSTR id, int size, UINT dpi)
{
    if (!id || size <= 0)
    {
        return nullptr;
    }
    HICON icon = LoadScaledDown(nullptr, id, IconSize(size, dpi));
    if (!icon)
    {
        // copy shared icons so callers always own the result
        if (HICON shared = LoadIconW(nullptr, id))
        {
            icon = CopyIcon(shared);
        }
    }
    return icon;
}

HICON LoadIconFromFile(PCWSTR path, UINT dpi)
{
    if (!path || !*path)
    {
        return nullptr;
    }
    const int scaled = IconSize(kIconDip, dpi);
    HICON icon = LoadScaledDown(nullptr, path, scaled);
    if (!icon)
    {
        icon = LoadIconImage(nullptr, path, scaled);
    }
    return icon;
}

DWORD IconFile::Open(PCWSTR path)
{
    file.reset(CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    if (!file || !GetFileSizeEx(file.get(), &size))
    {
        return GetLastError();
    }
    const UniqueHandle mapping(CreateFileMappingW(file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
    view.reset(mapping ? MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0) : nullptr);
    return view ? ERROR_SUCCESS : GetLastError();
}

UniqueIcon LoadIconLocation(PCWSTR path, int selector, int pixels)
{
    if (!path || !*path || pixels <= 0 || selector < -65535)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return {};
    }
    UniqueIcon icon;
    DWORD error = ERROR_RESOURCE_NAME_NOT_FOUND;
    if (!HasFileExtension(path, L".ico"))
    {
        error = LoadModuleIcon(path, selector, pixels, &icon);
    }
    else if (selector == 0)
    {
        SetLastError(ERROR_SUCCESS);
        icon.reset(LoadIconImage(nullptr, path, pixels));
        error = GetLastError();
    }
    if (!icon)
    {
        SetLastError(error ? error : ERROR_INVALID_DATA);
    }
    return icon;
}

UniqueImageList CreateIconStrip(int size, int count, const std::function<HICON(int index)>& load)
{
    UniqueImageList images(ImageList_Create(size, size, ILC_COLOR32, count, 0));
    if (!images)
    {
        return images;
    }
    ImageList_SetBkColor(images.get(), CLR_NONE);
    for (int index = 0; index < count; ++index)
    {
        const UniqueIcon icon(load(index));
        if (!ImageListAddOrBlank(images.get(), icon.get(), size))
        {
            return {};
        }
    }
    return images;
}

}
