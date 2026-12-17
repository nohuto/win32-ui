// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/menu/menu_bar.h"

#include "win32ui/gdi/fonts_internal.h"
#include "win32ui/gdi/gdi_cache.h"
#include "win32ui/theme/palette.h"
#include "win32ui/window_metrics.h"

#include <oleacc.h>

#include <algorithm>
#include <new>
#include <string>

namespace win32ui
{

namespace
{

// owner drawn bar items get ODS_NOACCEL even when the user wants access keys always underlined
bool AccessKeysAlwaysShown()
{
    BOOL cues = FALSE;
    BOOL keyboard = FALSE;
    return (SystemParametersInfoW(SPI_GETKEYBOARDCUES, 0, &cues, 0) && cues) || (SystemParametersInfoW(SPI_GETKEYBOARDPREF, 0, &keyboard, 0) && keyboard);
}

}

struct MenuBar::Item
{
    MSAAMENUINFO msaa; // must be first for owner drawn menu accessibility
    std::wstring text;
    int width = 0;
    int height = 0;
};

MenuBar::MenuBar() = default;

MenuBar::~MenuBar() = default;

const MenuBar::Item* MenuBar::Find(ULONG_PTR data) const
{
    // other owner drawn menus have separate item data
    for (const auto& item : items_)
    {
        if (reinterpret_cast<ULONG_PTR>(item.get()) == data)
        {
            return item.get();
        }
    }
    return nullptr;
}

void MenuBar::Attach(HWND window, HMENU bar)
{
    HMENU old = GetMenu(window);
    if (!SetMenu(window, bar))
    {
        if (bar != old)
        {
            DestroyMenu(bar);
        }
        return;
    }
    if (old && old != bar)
    {
        DestroyMenu(old);
        items_.clear();
    }
    window_ = window;
    menu_ = bar;
}

void MenuBar::ApplyTheme()
{
    if (!menu_)
    {
        return;
    }
    // Windows sizes menu rows at window DPI even with a layout DPI override
    const UINT dpi = DpiForWindow(window_);
    const LOGFONTW menu_font = MenuFontLogFont(dpi);
    font_.reset(CreateFontIndirectW(&menu_font));
    const HFONT font = font_.get();
    MENUINFO info = {sizeof(info)};
    info.fMask = MIM_BACKGROUND;
    info.hbrBack = ThemeBrush(ThemeFill::kBackground);
    SetMenuInfo(menu_, &info);

    // reserved up front, no allocation follows a replaced item
    std::vector<std::unique_ptr<Item>> items;
    try
    {
        items.reserve(static_cast<size_t>(std::max(GetMenuItemCount(menu_), 0)) + items_.size());
    }
    catch (const std::bad_alloc&)
    {
        return;
    }
    HDC dc = GetDC(window_);
    HGDIOBJ old_font = font ? SelectObject(dc, font) : nullptr;
    TEXTMETRICW metrics = {};
    GetTextMetricsW(dc, &metrics);
    const int line_height = metrics.tmHeight + metrics.tmExternalLeading;
    bool old_data_kept = false;
    for (int index = 0; index < GetMenuItemCount(menu_); ++index)
    {
        MENUITEMINFOW item = {sizeof(item)};
        item.fMask = MIIM_FTYPE | MIIM_STRING | MIIM_SUBMENU | MIIM_ID | MIIM_STATE | MIIM_DATA;
        if (!GetMenuItemInfoW(menu_, static_cast<UINT>(index), TRUE, &item))
        {
            old_data_kept = true;
            continue;
        }
        std::unique_ptr<Item> data;
        try
        {
            data = std::make_unique<Item>();
            data->text.resize(static_cast<size_t>(item.cch) + 1);
        }
        catch (const std::bad_alloc&)
        {
            old_data_kept = true;
            continue;
        }
        item.dwTypeData = data->text.data();
        item.cch = static_cast<UINT>(data->text.size());
        if (!GetMenuItemInfoW(menu_, static_cast<UINT>(index), TRUE, &item))
        {
            old_data_kept = true;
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
        const MENUITEMINFOW original = item;
        item.fType |= MFT_OWNERDRAW;
        item.dwItemData = reinterpret_cast<ULONG_PTR>(data.get());
        // Windows caches bar item measurements for the item lifetime
        if (!RemoveMenu(menu_, static_cast<UINT>(index), MF_BYPOSITION))
        {
            old_data_kept = true;
            continue;
        }
        if (!InsertMenuItemW(menu_, static_cast<UINT>(index), TRUE, &item))
        {
            old_data_kept = true;
            // RemoveMenu leaves the submenu to the caller
            if (!InsertMenuItemW(menu_, static_cast<UINT>(index), TRUE, &original))
            {
                if (original.hSubMenu)
                {
                    DestroyMenu(original.hSubMenu);
                }
                --index;
            }
            continue;
        }
        items.push_back(std::move(data));
    }
    if (old_font)
    {
        SelectObject(dc, old_font);
    }
    ReleaseDC(window_, dc);
    for (std::unique_ptr<Item>& old : items_)
    {
        bool used = false;
        for (int index = 0; old_data_kept && !used && index < GetMenuItemCount(menu_); ++index)
        {
            MENUITEMINFOW item = {sizeof(item)};
            item.fMask = MIIM_DATA;
            used = !GetMenuItemInfoW(menu_, static_cast<UINT>(index), TRUE, &item) || item.dwItemData == reinterpret_cast<ULONG_PTR>(old.get());
        }
        if (used)
        {
            items.push_back(std::move(old));
        }
    }
    items_ = std::move(items);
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
    RECT rect = info->rcItem;
    FillRect(info->hDC, &rect, selected ? CachedBrush(colors.hover) : ThemeBrush(ThemeFill::kBackground));
    SetBkMode(info->hDC, TRANSPARENT);
    SetTextColor(info->hDC, disabled ? colors.muted_text : colors.text);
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
    return true;
}

void MenuBar::PaintSeparator() const
{
    if (!menu_)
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

}
