// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/gdi/buffered_paint.h"

#include "win32ui/gdi/gdi_cache.h"
#include "win32ui/handle_owner.h"
#include "win32ui/theme/palette_internal.h"

#include <uxtheme.h>

#include <algorithm>

namespace win32ui
{

void PaintBuffered(HWND window)
{
    PAINTSTRUCT paint = {};
    if (const HDC target = BeginPaint(window, &paint))
    {
        HDC hdc = nullptr;
        const HPAINTBUFFER buffer = BeginBufferedPaint(target, &paint.rcPaint, BPBF_COMPATIBLEBITMAP, nullptr, &hdc);
        SendMessageW(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(buffer ? hdc : target), PRF_CLIENT);
        if (buffer)
        {
            EndBufferedPaint(buffer, TRUE);
        }
    }
    EndPaint(window, &paint);
}

LRESULT HandleFillPaint(HWND window, UINT message, WPARAM wparam, HBRUSH brush)
{
    switch (message)
    {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        {
            PAINTSTRUCT paint = {};
            if (const HDC hdc = BeginPaint(window, &paint))
            {
                SendMessageW(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(hdc), PRF_CLIENT);
            }
            EndPaint(window, &paint);
            return 0;
        }
    case WM_PRINTCLIENT:
        {
            RECT client = {};
            GetClientRect(window, &client);
            FillRect(reinterpret_cast<HDC>(wparam), &client, brush);
            return 0;
        }
    default:
        return 0;
    }
}

void PaintIconPreview(HDC hdc, const RECT& rect, HICON icon, HBRUSH background)
{
    FillRect(hdc, &rect, background);
    ICONINFO info = {};
    if (!icon || IsRectEmpty(&rect) || !GetIconInfo(icon, &info))
    {
        return;
    }
    const UniqueGdiObject<HBITMAP> color(info.hbmColor);
    const UniqueGdiObject<HBITMAP> mask(info.hbmMask);
    BITMAP bitmap = {};
    if (!GetObjectW(mask.get(), sizeof(bitmap), &bitmap))
    {
        return;
    }
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    const int icon_height = color ? bitmap.bmHeight : bitmap.bmHeight / 2;
    const double scale = std::min({1.0, static_cast<double>(width) / bitmap.bmWidth, static_cast<double>(height) / icon_height});
    const int cx = std::max(1, static_cast<int>(bitmap.bmWidth * scale + 0.5));
    const int cy = std::max(1, static_cast<int>(icon_height * scale + 0.5));
    DrawIconEx(hdc, rect.left + (width - cx) / 2, rect.top + (height - cy) / 2, icon, cx, cy, 0, nullptr, DI_NORMAL);
}

void PaintColorSwatch(HDC hdc, const RECT& rect, COLORREF color)
{
    FillRect(hdc, &rect, CachedBrush(color));
    FrameRect(hdc, &rect, static_cast<HBRUSH>(GetStockObject(IsDarkColor(color) ? WHITE_BRUSH : BLACK_BRUSH)));
}

} // namespace win32ui
