// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/gdi/fonts.h"

#include "win32ui/gdi/fonts_internal.h"
#include "win32ui/system_api.h"
#include "win32ui/window_metrics.h"

#include <commctrl.h>

#include <algorithm>
#include <climits>
#include <cstring>
#include <cwchar>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace win32ui
{

namespace
{

std::optional<LOGFONTW> g_custom_font;

LOGFONTW NonClientFont(UINT dpi, LOGFONTW NONCLIENTMETRICSW::* member)
{
    dpi = dpi ? dpi : DpiForWindow(nullptr);
    static const auto metrics_for_dpi = ImportProc<BOOL(WINAPI*)(UINT, UINT, PVOID, UINT, UINT)>(L"user32.dll", "SystemParametersInfoForDpi");
    NONCLIENTMETRICSW metrics = {};
    metrics.cbSize = sizeof(metrics);
    LOGFONTW font = {};
    if (metrics_for_dpi && metrics_for_dpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi))
    {
        font = metrics.*member;
    }
    else if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0))
    {
        font = metrics.*member;
        font.lfHeight = MulDiv(font.lfHeight, static_cast<int>(dpi), static_cast<int>(DpiForWindow(nullptr)));
    }
    else
    {
        font.lfHeight = FontHeight(9, dpi);
        font.lfWeight = FW_NORMAL;
        font.lfCharSet = DEFAULT_CHARSET;
        wcscpy_s(font.lfFaceName, L"Segoe UI");
    }
    return font;
}

UniqueFont CreateMonoFont(HFONT size_from, UINT dpi)
{
    LOGFONTW size = {};
    const int height = size_from && GetObjectW(size_from, sizeof(size), &size) ? size.lfHeight : FontHeight(9, dpi);
    return UniqueFont(CreateFontW(height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, FF_MODERN, L"Consolas"));
}

} // namespace

void SetCustomFont(const LOGFONTW* font)
{
    g_custom_font = font ? std::optional<LOGFONTW>(*font) : std::nullopt;
}

LOGFONTW MessageFontLogFont(UINT dpi)
{
    return NonClientFont(dpi, &NONCLIENTMETRICSW::lfMessageFont);
}

LOGFONTW MenuFontLogFont(UINT dpi)
{
    return NonClientFont(dpi, &NONCLIENTMETRICSW::lfMenuFont);
}

LOGFONTW UIFontLogFont(UINT dpi)
{
    if (!g_custom_font)
    {
        return MessageFontLogFont(dpi);
    }
    LOGFONTW font = *g_custom_font;
    font.lfHeight = FontHeight(FontPointSize(font, 9), dpi);
    return font;
}

int FontPointSize(const LOGFONTW& font, int zero_height_fallback)
{
    if (font.lfHeight == 0)
    {
        return zero_height_fallback;
    }
    return MulDiv(-font.lfHeight, 72, static_cast<int>(DpiForWindow(nullptr)));
}

int FontHeight(int point_size, UINT dpi)
{
    return -MulDiv(point_size, static_cast<int>(dpi ? dpi : DpiForWindow(nullptr)), 72);
}

void FontSet::Create(UINT dpi)
{
    dpi_ = dpi ? dpi : 96;
    // preserve font quality, message font follows Windows smoothing, custom fonts follow app settings
    const LOGFONTW base = UIFontLogFont(dpi_);
    ui_.reset(CreateFontIndirectW(&base));
    grow_percent_ = 100;

    const TEXTMETRICW tm = FontMetrics(ui_ ? ui_.get() : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT)));
    if (tm.tmHeight > 0)
    {
        line_height_ = tm.tmHeight + tm.tmExternalLeading;
        average_char_width_ = std::max<int>(1, tm.tmAveCharWidth);
        // Segoe UI 9 pt has 16 pixel lines at 96 DPI, dialog units also follow text height
        grow_percent_ = std::max(100, MulDiv(line_height_, 100 * 96, 16 * static_cast<int>(dpi_)));
    }
}

int FontSet::TextWidth(const wchar_t* text) const
{
    const std::wstring_view view(text ? text : L"");
    if (view.empty() || view.size() > static_cast<size_t>(INT_MAX))
    {
        return 0;
    }
    HDC dc = GetDC(nullptr);
    if (!dc)
    {
        return static_cast<int>(view.size()) * average_char_width_;
    }
    HGDIOBJ old = SelectObject(dc, ui_.get());
    SIZE size = {};
    GetTextExtentPoint32W(dc, view.data(), static_cast<int>(view.size()), &size);
    SelectObject(dc, old);
    ReleaseDC(nullptr, dc);
    return size.cx;
}

namespace
{

struct MonoFont
{
    std::vector<int> controls;
    UniqueFont font;
};

void ApplyMonoFont(HWND dialog, HFONT size_from, MonoFont* mono)
{
    UniqueFont font = CreateMonoFont(size_from, DpiForWindow(dialog));
    if (!font)
    {
        return;
    }
    for (const int id : mono->controls)
    {
        SendDlgItemMessageW(dialog, id, WM_SETFONT, reinterpret_cast<WPARAM>(font.get()), TRUE);
    }
    mono->font = std::move(font);
}

LRESULT CALLBACK MonoFontProc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data)
{
    auto* mono = reinterpret_cast<MonoFont*>(data);
    if (message == WM_SETFONT)
    {
        ApplyMonoFont(dialog, reinterpret_cast<HFONT>(wparam), mono);
    }
    else if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(dialog, MonoFontProc, id);
        delete mono;
    }
    return DefSubclassProc(dialog, message, wparam, lparam);
}

} // namespace

void SetMonoFont(HWND dialog, std::initializer_list<int> controls)
{
    auto mono = std::make_unique<MonoFont>(MonoFont{controls, {}});
    if (SetWindowSubclass(dialog, MonoFontProc, 0, reinterpret_cast<DWORD_PTR>(mono.get())))
    {
        ApplyMonoFont(dialog, reinterpret_cast<HFONT>(SendMessageW(dialog, WM_GETFONT, 0, 0)), mono.release());
    }
}

TEXTMETRICW FontMetrics(HFONT font, HWND window)
{
    TEXTMETRICW metrics = {};
    if (!font && window)
    {
        font = reinterpret_cast<HFONT>(SendMessageW(window, WM_GETFONT, 0, 0));
    }
    if (const HDC dc = GetDC(window))
    {
        const HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
        GetTextMetricsW(dc, &metrics);
        if (old)
        {
            SelectObject(dc, old);
        }
        ReleaseDC(window, dc);
    }
    return metrics;
}

bool IsUIFont(HFONT font, UINT dpi)
{
    LOGFONTW current = {};
    GetObjectW(font, sizeof(current), &current);
    const LOGFONTW wanted = UIFontLogFont(dpi);
    return memcmp(&current, &wanted, sizeof(wanted)) == 0;
}

void SetFontTree(HWND root, HFONT font)
{
    SendMessageW(root, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    EnumChildWindows(
        root,
        [](HWND child, LPARAM parameter) -> BOOL {
            if (SendMessageW(child, WM_GETFONT, 0, 0) != parameter)
            {
                SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(parameter), FALSE);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(font)
    );
}

} // namespace win32ui
