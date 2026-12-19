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
    SetLastError(ERROR_SUCCESS);
    auto icon = static_cast<HICON>(LoadImageW(module, name, IMAGE_ICON, pixels, pixels, module ? LR_DEFAULTCOLOR : LR_LOADFROMFILE));
    if (!icon && !GetLastError())
    {
        SetLastError(ERROR_INVALID_DATA);
    }
    return icon;
}

struct IconGroup
{
    int index;
    int pixels;
    UniqueIcon icon;
    DWORD error = ERROR_RESOURCE_NAME_NOT_FOUND;
};

BOOL CALLBACK LoadGroup(HMODULE module, PCWSTR, PWSTR name, LONG_PTR parameter)
{
    auto& group = *reinterpret_cast<IconGroup*>(parameter);
    if (group.index-- > 0)
    {
        return TRUE;
    }
    group.icon.reset(LoadIconImage(module, name, group.pixels));
    group.error = GetLastError();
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
        icon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(resource_id), IMAGE_ICON, scaled, scaled, LR_DEFAULTCOLOR));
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
    if (HasFileExtension(path, L".ico"))
    {
        if (selector != 0)
        {
            SetLastError(ERROR_RESOURCE_NAME_NOT_FOUND);
            return {};
        }
        return UniqueIcon(LoadIconImage(nullptr, path, pixels));
    }

    UniqueNative<HMODULE, FreeLibrary> module(LoadLibraryExW(path, nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_AS_DATAFILE));
    if (!module)
    {
        return {};
    }
    IconGroup group{selector, pixels};
    const auto parameter = reinterpret_cast<LONG_PTR>(&group);
    if (selector < 0)
    {
        LoadGroup(module.get(), RT_GROUP_ICON, MAKEINTRESOURCEW(-selector), parameter);
    }
    else if (!EnumResourceNamesExW(module.get(), RT_GROUP_ICON, LoadGroup, parameter, RESOURCE_ENUM_LN, 0) && group.index >= 0)
    {
        group.error = GetLastError();
    }
    module.reset();
    if (!group.icon)
    {
        SetLastError(group.error ? group.error : ERROR_RESOURCE_NAME_NOT_FOUND);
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
