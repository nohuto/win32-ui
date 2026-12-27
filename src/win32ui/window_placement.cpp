// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/window_placement.h"

#include "win32ui/handle_owner.h"
#include "win32ui/system_api.h"
#include "win32ui/window_metrics.h"
#include "win32ui/window_metrics_internal.h"

#include <shellscalingapi.h>

#include <algorithm>
#include <climits>
#include <utility>

namespace win32ui
{

namespace
{

// GetWindowPlacement offsets by the monitor of the screen rect, near a seam that can differ from the monitor of the workspace rect
POINT WorkspaceOffset(const RECT& rect)
{
    POINT offset = {};
    RECT screen = rect;
    for (int pass = 0; pass < 2; ++pass)
    {
        MONITORINFO info = {sizeof(info)};
        if (!GetMonitorInfoW(MonitorFromRect(&screen, MONITOR_DEFAULTTOPRIMARY), &info))
        {
            break;
        }
        offset = {info.rcWork.left - info.rcMonitor.left, info.rcWork.top - info.rcMonitor.top};
        screen = rect;
        OffsetRect(&screen, offset.x, offset.y);
    }
    return offset;
}

UINT PlacementDpi(HWND window, HMONITOR target)
{
    if (target != MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST))
    {
        const UniqueNative<HMODULE, FreeLibrary> shcore(LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
        const auto get_dpi = ImportProc<HRESULT(WINAPI*)(HMONITOR, MONITOR_DPI_TYPE, UINT*, UINT*)>(shcore.get(), "GetDpiForMonitor");
        UINT x = 0;
        UINT y = 0;
        if (get_dpi && SUCCEEDED(get_dpi(target, MDT_EFFECTIVE_DPI, &x, &y)) && x)
        {
            return x;
        }
    }
    return DpiForWindow(window);
}

// saved rects come from files and can hold any value
bool ScaledRect(HWND window, const RECT& normal, POINT offset, UINT from_dpi, RECT* rect)
{
    LONGLONG width = LONGLONG{normal.right} - normal.left;
    LONGLONG height = LONGLONG{normal.bottom} - normal.top;
    *rect = normal;
    OffsetRect(rect, offset.x, offset.y);
    const HMONITOR target = MonitorFromRect(rect, MONITOR_DEFAULTTONEAREST);
    const UINT to_dpi = PlacementDpi(window, target);
    if (from_dpi && from_dpi != to_dpi)
    {
        width = (width * to_dpi + from_dpi / 2) / from_dpi;
        height = (height * to_dpi + from_dpi / 2) / from_dpi;
    }
    const LONGLONG left = LONGLONG{normal.left} + offset.x;
    const LONGLONG top = LONGLONG{normal.top} + offset.y;
    if (width <= 0 || height <= 0 || left < LONG_MIN || top < LONG_MIN || left + width > LONG_MAX || top + height > LONG_MAX)
    {
        return false;
    }
    *rect = {static_cast<LONG>(left), static_cast<LONG>(top), static_cast<LONG>(left + width), static_cast<LONG>(top + height)};
    ClampToWorkArea(rect, target);
    return true;
}

} // namespace

bool CaptureNormalRect(HWND window, RECT* normal, bool* maximized)
{
    WINDOWPLACEMENT placement = {sizeof(placement)};
    if (!window || !normal || !GetWindowPlacement(window, &placement) || IsRectEmpty(&placement.rcNormalPosition))
    {
        return false;
    }
    *normal = placement.rcNormalPosition;
    if (maximized)
    {
        // WPF_RESTORETOMAXIMIZED stays set on a normal window that was maximized before
        *maximized = IsZoomed(window) || (placement.showCmd == SW_SHOWMINIMIZED && (placement.flags & WPF_RESTORETOMAXIMIZED));
    }
    return true;
}

void RestoreNormalRect(HWND window, const RECT* normal, UINT saved_dpi, SIZE default_size_dip)
{
    if (!window)
    {
        return;
    }
    // tool windows have their placement in screen coordinates
    const bool tool = (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0;
    RECT rect = {};
    // saved rects follow the real DPI, an override scales only the default size
    if (!normal || !ScaledRect(window, *normal, tool ? POINT{} : WorkspaceOffset(*normal), saved_dpi, &rect))
    {
        MONITORINFO info = {sizeof(info)};
        if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), &info))
        {
            return;
        }
        const UINT dpi = WindowDpi(window);
        const RECT& work = info.rcWork;
        const LONG width = std::min<LONG>(Scale(default_size_dip.cx, dpi), work.right - work.left);
        const LONG height = std::min<LONG>(Scale(default_size_dip.cy, dpi), work.bottom - work.top);
        rect.left = work.left + (work.right - work.left - width) / 2;
        rect.top = work.top + (work.bottom - work.top - height) / 2;
        rect.right = rect.left + width;
        rect.bottom = rect.top + height;
    }
    // dpi change during the move would scale the rect again
    const HWND previous = std::exchange(t_restoring_window, window);
    SetWindowPos(window, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top, SWP_NOZORDER | SWP_NOACTIVATE);
    t_restoring_window = previous;
}

} // namespace win32ui
