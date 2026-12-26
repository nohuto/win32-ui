// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/menu/menu_bar_internal.h"

#include "win32ui/gdi/fonts_internal.h"
#include "win32ui/gdi/gdi_cache.h"
#include "win32ui/theme/palette.h"
#include "win32ui/theme/palette_internal.h"
#include "win32ui/window_metrics.h"

#include <oleacc.h>

#include <algorithm>
#include <new>
#include <string>

namespace win32ui
{

namespace
{

// owner drawn menu flags can hide access keys despite the user preference
bool AccessKeysAlwaysShown()
{
    BOOL cues = FALSE;
    BOOL keyboard = FALSE;
    return (SystemParametersInfoW(SPI_GETKEYBOARDCUES, 0, &cues, 0) && cues) || (SystemParametersInfoW(SPI_GETKEYBOARDPREF, 0, &keyboard, 0) && keyboard);
}

} // namespace

struct MenuBar::Item
{
    MSAAMENUINFO msaa; // must be first for owner drawn menu accessibility
    std::wstring text;
    int width = 0;
    int height = 0;
    bool duplicate = false;
};

MenuBar::MenuBar() = default;

MenuBar::~MenuBar() = default;

const MenuBar::Item* MenuBar::Find(ULONG_PTR data) const
{
    const auto item = std::ranges::find_if(items_, [data](const auto& entry) { return reinterpret_cast<ULONG_PTR>(entry.get()) == data; });
    return item == items_.end() ? nullptr : item->get();
}

bool MenuBar::Attach(HWND window, HMENU bar)
{
    HMENU old = GetMenu(window);
    if (!SetMenu(window, bar))
    {
        if (bar != old)
        {
            DestroyMenu(bar);
        }
        return false;
    }
    if (old && old != bar)
    {
        DestroyMenu(old);
        items_.clear();
    }
    window_ = window;
    menu_ = bar;
    return true;
}

void MenuBar::ApplyTheme()
{
    if (!menu_)
    {
        return;
    }
    const bool contrast = ThemeHighContrast();
    // keep the borrowed brush alive until replacement or menu destruction
    UniqueBrush background(contrast ? nullptr : CreateSolidBrush(CurrentThemeColors().background));
    MENUINFO info = {sizeof(info)};
    info.fMask = MIM_BACKGROUND;
    info.hbrBack = background.get();
    if ((contrast || background) && SetMenuInfo(menu_, &info))
    {
        background_ = std::move(background);
    }
    const int count = GetMenuItemCount(menu_);
    if (count < 0)
    {
        return;
    }

    std::vector<ULONG_PTR> live;
    try
    {
        live.reserve(static_cast<size_t>(count) * 2);
        items_.reserve(items_.size() + static_cast<size_t>(count));
    }
    catch (const std::bad_alloc&)
    {
        return;
    }
    for (int index = 0; index < count; ++index)
    {
        const UINT position = static_cast<UINT>(live.size());
        MENUITEMINFOW item = {sizeof(item)};
        item.fMask = MIIM_DATA | MIIM_FTYPE;
        if (!GetMenuItemInfoW(menu_, position, TRUE, &item))
        {
            return;
        }
        const Item* data = Find(item.dwItemData);
        if (data && data->duplicate)
        {
            if (!RemoveMenu(menu_, position, MF_BYPOSITION))
            {
                return;
            }
            continue;
        }
        if (contrast && data)
        {
            item.fType &= ~MFT_OWNERDRAW;
            item.dwItemData = 0;
            if (!SetMenuItemInfoW(menu_, position, TRUE, &item))
            {
                return;
            }
        }
        live.push_back(item.dwItemData);
    }
    if (contrast)
    {
        items_.clear();
        font_.reset();
        DrawMenuBar(window_);
        return;
    }
    // native menu rows use window dpi even with a layout override
    const UINT dpi = DpiForWindow(window_);
    const LOGFONTW menu_font = MenuFontLogFont(dpi);
    font_.reset(CreateFontIndirectW(&menu_font));
    const HFONT font = font_.get();
    HDC dc = GetDC(window_);
    HGDIOBJ old_font = font ? SelectObject(dc, font) : nullptr;
    TEXTMETRICW metrics = {};
    GetTextMetricsW(dc, &metrics);
    const int line_height = metrics.tmHeight + metrics.tmExternalLeading;
    const size_t originals = live.size();
    UINT position = 0;
    for (size_t index = 0; index < originals; ++index, ++position)
    {
        MENUITEMINFOW item = {sizeof(item)};
        item.fMask = MIIM_FTYPE | MIIM_STRING | MIIM_SUBMENU | MIIM_ID | MIIM_STATE | MIIM_DATA;
        std::unique_ptr<Item> data;
        if (GetMenuItemInfoW(menu_, position, TRUE, &item))
        {
            try
            {
                data = std::make_unique<Item>();
                data->text.resize(static_cast<size_t>(item.cch) + 1);
                item.dwTypeData = data->text.data();
                item.cch = static_cast<UINT>(data->text.size());
            }
            catch (const std::bad_alloc&)
            {
                data.reset();
            }
        }
        if (!data || !GetMenuItemInfoW(menu_, position, TRUE, &item))
        {
            continue;
        }
        data->text.resize(item.cch);
        data->msaa.dwMSAASignature = MSAA_MENU_SIG;
        data->msaa.cchWText = static_cast<DWORD>(data->text.size());
        data->msaa.pszWText = data->text.data();
        RECT measure = {};
        DrawTextW(dc, data->text.c_str(), static_cast<int>(data->text.size()), &measure, DT_SINGLELINE | DT_CALCRECT);
        data->width = measure.right - measure.left + Scale(10, dpi);
        data->height = std::max(line_height + Scale(4, dpi), SystemMetricForDpi(SM_CYMENU, dpi) - 1);
        item.fType |= MFT_OWNERDRAW;
        item.dwItemData = reinterpret_cast<ULONG_PTR>(data.get());
        items_.push_back(std::move(data));
        if (InsertMenuItemW(menu_, position, TRUE, &item))
        {
            if (RemoveMenu(menu_, position + 1, MF_BYPOSITION))
            {
                live[index] = item.dwItemData;
                continue;
            }
            if (!RemoveMenu(menu_, position, MF_BYPOSITION))
            {
                items_.back()->duplicate = true;
                live.push_back(item.dwItemData);
                ++position;
                continue;
            }
        }
        items_.pop_back();
    }
    if (old_font)
    {
        SelectObject(dc, old_font);
    }
    ReleaseDC(window_, dc);
    std::erase_if(items_, [&](const auto& item) { return std::ranges::find(live, reinterpret_cast<ULONG_PTR>(item.get())) == live.end(); });
    DrawMenuBar(window_);
}

bool MenuBar::Measure(MEASUREITEMSTRUCT* info) const
{
    const Item* data = info && info->CtlType == ODT_MENU ? Find(info->itemData) : nullptr;
    if (!data)
    {
        return false;
    }
    info->itemWidth = static_cast<UINT>(data->width);
    info->itemHeight = static_cast<UINT>(data->height);
    return true;
}

bool MenuBar::Draw(const DRAWITEMSTRUCT* info) const
{
    const Item* data = info && info->CtlType == ODT_MENU ? Find(info->itemData) : nullptr;
    if (!data)
    {
        return false;
    }
    const ThemeColors& colors = CurrentThemeColors();
    const bool selected = (info->itemState & (ODS_SELECTED | ODS_HOTLIGHT)) != 0;
    const bool disabled = (info->itemState & (ODS_DISABLED | ODS_GRAYED)) != 0;
    const bool highlight = selected && ThemeHighContrast();
    const COLORREF hover = highlight ? colors.selection : colors.hover;
    const COLORREF text = disabled ? colors.muted_text : colors.text;
    RECT rect = info->rcItem;
    FillRect(info->hDC, &rect, selected ? CachedBrush(hover) : ThemeBrush(ThemeFill::kBackground));
    const int old_mode = SetBkMode(info->hDC, TRANSPARENT);
    const COLORREF old_color = SetTextColor(info->hDC, highlight ? colors.selection_text : text);
    HGDIOBJ old = font_ ? SelectObject(info->hDC, font_.get()) : nullptr;
    UINT format = DT_SINGLELINE | DT_VCENTER | DT_CENTER;
    if ((info->itemState & ODS_NOACCEL) && !AccessKeysAlwaysShown())
    {
        format |= DT_HIDEPREFIX;
    }
    DrawTextW(info->hDC, data->text.c_str(), -1, &rect, format);
    if (old)
    {
        SelectObject(info->hDC, old);
    }
    SetTextColor(info->hDC, old_color);
    SetBkMode(info->hDC, old_mode);
    return true;
}

void MenuBar::PaintSeparator() const
{
    if (!menu_ || ThemeHighContrast())
    {
        return;
    }
    MENUBARINFO bar = {sizeof(bar)};
    RECT window_rect = {};
    if (!GetMenuBarInfo(window_, OBJID_MENU, 0, &bar) || !GetWindowRect(window_, &window_rect))
    {
        return;
    }
    RECT line = bar.rcBar;
    OffsetRect(&line, -window_rect.left, -window_rect.top);
    line.top = line.bottom;
    line.bottom = line.top + 1;
    if (HDC dc = GetWindowDC(window_))
    {
        FillRect(dc, &line, ThemeBrush(ThemeFill::kBackground));
        ReleaseDC(window_, dc);
    }
}

} // namespace win32ui
