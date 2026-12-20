// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/gdi/icon_loader.h"

#include "win32ui/gdi/icon_loader_internal.h"
#include "win32ui/handle_owner.h"
#include "win32ui/system/paths.h"
#include "win32ui/system_api.h"
#include "win32ui/window_metrics.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <span>
#include <vector>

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

// device errors behind a mapped view surface as in-page faults at the read
int ViewFault(const EXCEPTION_RECORD* record, const BYTE* view, ULONGLONG length)
{
    const ULONG_PTR offset = record->ExceptionInformation[1] - reinterpret_cast<ULONG_PTR>(view);
    const bool inside = record->ExceptionCode == EXCEPTION_IN_PAGE_ERROR && record->NumberParameters >= 2 && offset < length;
    return inside ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

// shell resource lookup can silently redirect to satellite files, ntdll resource walks trust every offset in the file
DWORD LoadModuleIcon(const IconFile& file, int selector, int pixels, std::vector<BYTE>* copy, UniqueIcon* icon)
{
    auto* base = static_cast<BYTE*>(file.view.get());
    const auto length = static_cast<ULONGLONG>(file.size.QuadPart);
    const auto read = [&](ULONGLONG offset, void* data, size_t bytes) {
        if (offset > length || bytes > length - offset)
        {
            return false;
        }
        std::memcpy(data, base + offset, bytes);
        return true;
    };
    __try
    {
        IMAGE_DOS_HEADER dos{};
        if (!read(0, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE)
        {
            return ERROR_INVALID_DATA;
        }
        const ULONGLONG start = static_cast<DWORD>(dos.e_lfanew);
        constexpr size_t kPrefix = offsetof(IMAGE_NT_HEADERS32, OptionalHeader);
        IMAGE_NT_HEADERS32 pe32{};
        IMAGE_NT_HEADERS64 pe64{};
        if (!read(start, &pe32, kPrefix) || pe32.Signature != IMAGE_NT_SIGNATURE)
        {
            return ERROR_INVALID_DATA;
        }
        const size_t optional = pe32.FileHeader.SizeOfOptionalHeader;
        if (!read(start, &pe32, std::min(kPrefix + optional, sizeof(pe32))) || !read(start, &pe64, std::min(kPrefix + optional, sizeof(pe64))))
        {
            return ERROR_INVALID_DATA;
        }
        const bool wide = pe64.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC;
        const size_t table = wide ? offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory) : offsetof(IMAGE_OPTIONAL_HEADER32, DataDirectory);
        const DWORD count = wide ? pe64.OptionalHeader.NumberOfRvaAndSizes : pe32.OptionalHeader.NumberOfRvaAndSizes;
        const auto resources = (wide ? pe64.OptionalHeader.DataDirectory : pe32.OptionalHeader.DataDirectory)[IMAGE_DIRECTORY_ENTRY_RESOURCE];
        if ((!wide && pe32.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) || optional < table || (count > IMAGE_DIRECTORY_ENTRY_RESOURCE && optional < table + (IMAGE_DIRECTORY_ENTRY_RESOURCE + 1) * sizeof(IMAGE_DATA_DIRECTORY)))
        {
            return ERROR_INVALID_DATA;
        }
        const ULONGLONG sections = start + kPrefix + optional;
        if (sections + pe32.FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER) > length)
        {
            return ERROR_INVALID_DATA;
        }
        if (count <= IMAGE_DIRECTORY_ENTRY_RESOURCE || (!resources.VirtualAddress && !resources.Size))
        {
            return ERROR_RESOURCE_NAME_NOT_FOUND;
        }
        const ULONGLONG headers = std::min<ULONGLONG>(wide ? pe64.OptionalHeader.SizeOfHeaders : pe32.OptionalHeader.SizeOfHeaders, length);
        // dword alignment for typed directory reads
        const auto span = [&](DWORD rva, DWORD bytes) -> BYTE* {
            if (ULONGLONG{rva} + bytes <= headers)
            {
                return rva % sizeof(DWORD) ? nullptr : base + rva;
            }
            for (WORD index = 0; index < pe32.FileHeader.NumberOfSections; ++index)
            {
                IMAGE_SECTION_HEADER section;
                std::memcpy(&section, base + sections + index * sizeof(section), sizeof(section));
                const DWORD offset = rva - section.VirtualAddress;
                if (rva >= section.VirtualAddress && offset < section.SizeOfRawData)
                {
                    const ULONGLONG position = ULONGLONG{section.PointerToRawData} + offset;
                    const bool fits = bytes <= section.SizeOfRawData - offset && position <= length && bytes <= length - position && position % sizeof(DWORD) == 0;
                    return fits ? base + position : nullptr;
                }
            }
            return nullptr;
        };
        const DWORD size = resources.Size;
        const BYTE* root = span(resources.VirtualAddress, size);
        if (!resources.VirtualAddress || !root || size < sizeof(IMAGE_RESOURCE_DIRECTORY))
        {
            return ERROR_INVALID_DATA;
        }
        bool malformed = false;
        using Entries = std::span<const IMAGE_RESOURCE_DIRECTORY_ENTRY>;
        const auto entries = [&](ULONG offset) -> Entries {
            if (offset % sizeof(DWORD) || offset > size || size - offset < sizeof(IMAGE_RESOURCE_DIRECTORY))
            {
                malformed = true;
                return {};
            }
            const auto* directory = reinterpret_cast<const IMAGE_RESOURCE_DIRECTORY*>(root + offset);
            const ULONG count = directory->NumberOfNamedEntries + directory->NumberOfIdEntries;
            const bool fits = count <= (size - offset - sizeof(*directory)) / sizeof(IMAGE_RESOURCE_DIRECTORY_ENTRY);
            malformed |= !fits;
            return {reinterpret_cast<const IMAGE_RESOURCE_DIRECTORY_ENTRY*>(directory + 1), fits ? count : 0};
        };
        const auto find = [](Entries list, ULONG_PTR id) -> const IMAGE_RESOURCE_DIRECTORY_ENTRY* {
            const auto found = std::ranges::find_if(list, [id](const IMAGE_RESOURCE_DIRECTORY_ENTRY& entry) { return !entry.NameIsString && entry.Id == id; });
            return found == list.end() ? nullptr : &*found;
        };
        const auto below = [&](const IMAGE_RESOURCE_DIRECTORY_ENTRY* entry) {
            malformed |= entry && !entry->DataIsDirectory;
            return entry && entry->DataIsDirectory ? entries(entry->OffsetToDirectory) : Entries{};
        };
        const auto data = [&](const IMAGE_RESOURCE_DIRECTORY_ENTRY* entry, ULONG* bytes) -> BYTE* {
            if (!entry || entry->DataIsDirectory || entry->OffsetToData % sizeof(DWORD) || entry->OffsetToData > size || size - entry->OffsetToData < sizeof(IMAGE_RESOURCE_DATA_ENTRY))
            {
                return nullptr;
            }
            const auto* item = reinterpret_cast<const IMAGE_RESOURCE_DATA_ENTRY*>(root + entry->OffsetToData);
            *bytes = item->Size;
            const BYTE* bits = item->Size ? span(item->OffsetToData, item->Size) : nullptr;
            if (!bits)
            {
                return nullptr;
            }
            // user32 swallows in-page faults in its input, copying here keeps device errors on the view fault filter
            copy->resize(item->Size);
            std::memcpy(copy->data(), bits, item->Size);
            return copy->data();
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
            // callers try a companion file on 1814, a damaged directory must not look like a missing group
            return group || malformed ? ERROR_INVALID_DATA : ERROR_RESOURCE_NAME_NOT_FOUND;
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
        if (!id)
        {
            return ERROR_INVALID_DATA;
        }
        const auto images = below(find(below(find(types, reinterpret_cast<ULONG_PTR>(RT_ICON))), id));
        const auto* image = find(images, language->Id);
        auto* bits = data(image ? image : find(images, LANG_NEUTRAL), &bytes);
        if (!bits)
        {
            return ERROR_INVALID_DATA;
        }
        SetLastError(ERROR_SUCCESS);
        icon->reset(CreateIconFromResourceEx(bits, bytes, TRUE, 0x30000, pixels, pixels, LR_DEFAULTCOLOR));
        const DWORD error = *icon ? ERROR_SUCCESS : GetLastError();
        return error == ERROR_RESOURCE_NAME_NOT_FOUND ? ERROR_INVALID_DATA : error;
    }
    __except (ViewFault(GetExceptionInformation()->ExceptionRecord, base, length))
    {
        return ERROR_SWAPERROR;
    }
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

} // namespace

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
        IconFile file;
        std::vector<BYTE> copy;
        error = file.Open(path);
        if (!error)
        {
            error = LoadModuleIcon(file, selector, pixels, &copy, &icon);
        }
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

} // namespace win32ui
