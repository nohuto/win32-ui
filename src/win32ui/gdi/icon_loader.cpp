// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/gdi/icon_loader.h"

#include "win32ui/gdi/icon_loader_internal.h"
#include "win32ui/handle_owner.h"
#include "win32ui/system_api.h"
#include "win32ui/window_metrics.h"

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
        icon = static_cast<HICON>(LoadImageW(nullptr, path, IMAGE_ICON, scaled, scaled, LR_LOADFROMFILE | LR_DEFAULTCOLOR));
    }
    return icon;
}

bool ImageListAddOrBlank(HIMAGELIST list, HICON icon, int size)
{
    if (!list)
    {
        return false;
    }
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
        HICON icon = load(index);
        const bool added = ImageListAddOrBlank(images.get(), icon, size);
        if (icon)
        {
            DestroyIcon(icon);
        }
        // a short list would shift the icons of later cells
        if (!added)
        {
            return {};
        }
    }
    return images;
}

}
