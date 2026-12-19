// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/gdi/icon_loader.h"

#include "win32ui/gdi/icon_loader_internal.h"
#include "win32ui/handle_owner.h"
#include "win32ui/system/paths.h"
#include "win32ui/system_api.h"
#include "win32ui/window_metrics.h"

#include <utility>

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

struct IconGroup
{
    int index;
    int pixels;
    UniqueIcon icon;
    DWORD error = ERROR_RESOURCE_NAME_NOT_FOUND;

    void Load(HMODULE module, PCWSTR name)
    {
        SetLastError(ERROR_SUCCESS);
        icon.reset(LoadIconImage(module, name, pixels));
        error = GetLastError();
    }
};

BOOL CALLBACK LoadGroup(HMODULE module, PCWSTR, PWSTR name, LONG_PTR parameter)
{
    auto& group = *reinterpret_cast<IconGroup*>(parameter);
    if (group.index-- > 0)
    {
        return TRUE;
    }
    group.Load(module, name);
    return FALSE;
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

UniqueIcon LoadIconLocation(PCWSTR path, int selector, int pixels)
{
    if (!path || !*path || pixels <= 0 || selector < -65535)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return {};
    }
    IconGroup group{selector, pixels};
    if (HasFileExtension(path, L".ico"))
    {
        if (selector == 0)
        {
            group.Load(nullptr, path);
        }
    }
    else
    {
        const UniqueNative<HMODULE, FreeLibrary> module(LoadLibraryExW(path, nullptr, LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE));
        if (!module)
        {
            return {};
        }
        if (selector < 0)
        {
            group.Load(module.get(), MAKEINTRESOURCEW(-selector));
        }
        else if (!EnumResourceNamesExW(module.get(), RT_GROUP_ICON, LoadGroup, reinterpret_cast<LONG_PTR>(&group), RESOURCE_ENUM_LN, 0) && group.index >= 0)
        {
            group.error = GetLastError();
        }
        if (group.error == ERROR_RESOURCE_DATA_NOT_FOUND || group.error == ERROR_RESOURCE_TYPE_NOT_FOUND)
        {
            group.error = ERROR_RESOURCE_NAME_NOT_FOUND;
        }
    }
    if (!group.icon)
    {
        SetLastError(group.error ? group.error : ERROR_INVALID_DATA);
    }
    return std::move(group.icon);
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
