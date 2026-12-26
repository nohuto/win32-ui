// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/theme/theme.h"

#include "win32ui/dialog/autocomplete_internal.h"
#include "win32ui/dialog/dialog_window_internal.h"
#include "win32ui/dialog/edit.h"
#include "win32ui/gdi/buffered_paint.h"
#include "win32ui/gdi/fonts_internal.h"
#include "win32ui/gdi/gdi_cache.h"
#include "win32ui/handle_owner.h"
#include "win32ui/list_view/list_view.h"
#include "win32ui/list_view/list_view_internal.h"
#include "win32ui/status_bar/status_bar.h"
#include "win32ui/tab_strip/tab_strip.h"
#include "win32ui/theme/palette.h"
#include "win32ui/theme/palette_internal.h"
#include "win32ui/theme/theme_internal.h"
#include "win32ui/toolbar/toolbar.h"
#include "win32ui/window.h"
#include "win32ui/window_metrics.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <vssym32.h>

#include <algorithm>
#include <iterator>
#include <span>
#include <string>

namespace win32ui
{

namespace
{

constexpr UINT_PTR kComboSubclassId = 1;
constexpr UINT_PTR kGroupBoxSubclassId = 2;
constexpr UINT_PTR kTreeSubclassId = 3;
constexpr UINT_PTR kLabelEditSubclassId = 4;
constexpr UINT_PTR kDateSubclassId = 5;
constexpr UINT_PTR kStaticSubclassId = 6;
constexpr int kCheckPaddingDip = 4;
constexpr int kGroupTextInsetDip = 7;

void AllowDarkForWindow(HWND window, bool dark)
{
    static const auto allow = reinterpret_cast<BOOL(WINAPI*)(HWND, BOOL)>(UxthemeOrdinal(133));
    if (allow)
    {
        allow(window, dark ? TRUE : FALSE);
    }
}

void SetCaptionDark(HWND window, bool dark)
{
    // earlier windows builds use attribute 19 for dark captions
    const BOOL value = dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(window, 20, &value, sizeof(value))))
    {
        DwmSetWindowAttribute(window, 19, &value, sizeof(value));
    }
}

LRESULT DrawCheckBox(const NMCUSTOMDRAW* draw)
{
    const LONG_PTR style = GetWindowLongPtrW(draw->hdr.hwndFrom, GWL_STYLE);
    const int type = static_cast<int>(style & BS_TYPEMASK);
    const bool is_checkbox = type == BS_AUTOCHECKBOX || type == BS_CHECKBOX || type == BS_AUTO3STATE || type == BS_3STATE;
    const bool is_radio = type == BS_AUTORADIOBUTTON || type == BS_RADIOBUTTON;
    if ((!is_checkbox && !is_radio) || draw->dwDrawStage != CDDS_PREPAINT)
    {
        return CDRF_DODEFAULT;
    }

    HDC hdc = draw->hdc;
    const RECT rect = draw->rc;
    const ThemeColors& colors = CurrentThemeColors();
    HBRUSH fill = ThemeBrush(ThemeFill::kBackground);
    if (HWND parent = GetParent(draw->hdr.hwndFrom))
    {
        if (const auto parent_fill = reinterpret_cast<HBRUSH>(SendMessageW(parent, WM_CTLCOLORBTN, reinterpret_cast<WPARAM>(hdc), reinterpret_cast<LPARAM>(draw->hdr.hwndFrom))))
        {
            fill = parent_fill;
        }
    }
    FillRect(hdc, &rect, fill);

    const int part = is_radio ? BP_RADIOBUTTON : BP_CHECKBOX;
    const bool disabled = (draw->uItemState & CDIS_DISABLED) != 0;
    const bool pressed = (draw->uItemState & CDIS_SELECTED) != 0;
    const bool hot = (draw->uItemState & CDIS_HOT) != 0;
    const bool focused = (draw->uItemState & CDIS_FOCUS) != 0;
    const bool show_cues = (draw->uItemState & CDIS_SHOWKEYBOARDCUES) != 0;
    const LRESULT check = SendMessageW(draw->hdr.hwndFrom, BM_GETCHECK, 0, 0);
    const bool checked = check == BST_CHECKED;
    const bool mixed = check == BST_INDETERMINATE;
    int normal = checked ? RBS_CHECKEDNORMAL : RBS_UNCHECKEDNORMAL;
    if (is_checkbox)
    {
        normal = checked ? CBS_CHECKEDNORMAL : mixed ? CBS_MIXEDNORMAL
                                                     : CBS_UNCHECKEDNORMAL;
    }
    const int interaction = disabled  ? CBS_UNCHECKEDDISABLED
                            : pressed ? CBS_UNCHECKEDPRESSED
                            : hot     ? CBS_UNCHECKEDHOT
                                      : CBS_UNCHECKEDNORMAL;
    const int state = normal + (interaction - CBS_UNCHECKEDNORMAL);

    const UniqueNative<HTHEME, CloseThemeData> button_theme(OpenThemeData(draw->hdr.hwndFrom, L"Button"));
    SIZE box_size = {};
    if (button_theme)
    {
        GetThemePartSize(button_theme.get(), hdc, part, state, nullptr, TS_TRUE, &box_size);
    }
    if (box_size.cx <= 0 || box_size.cy <= 0)
    {
        const UINT dpi = WindowDpi(draw->hdr.hwndFrom);
        box_size.cx = SystemMetricForDpi(SM_CXMENUCHECK, dpi);
        box_size.cy = SystemMetricForDpi(SM_CYMENUCHECK, dpi);
    }
    const int padding = Scale(kCheckPaddingDip, WindowDpi(draw->hdr.hwndFrom));
    const bool left_text = (style & BS_LEFTTEXT) != 0;
    RECT box = rect;
    box.left = left_text ? rect.right - padding - box_size.cx : rect.left + padding;
    box.right = box.left + box_size.cx;
    box.top = rect.top + (rect.bottom - rect.top - box_size.cy) / 2;
    box.bottom = box.top + box_size.cy;
    if (button_theme)
    {
        DrawThemeBackground(button_theme.get(), hdc, part, state, &box, nullptr);
    }
    else
    {
        const UINT kind = is_radio ? DFCS_BUTTONRADIO : mixed ? DFCS_BUTTON3STATE
                                                              : DFCS_BUTTONCHECK;
        DrawFrameControl(hdc, &box, DFC_BUTTON, kind | (checked || mixed ? DFCS_CHECKED : 0) | (disabled ? DFCS_INACTIVE : 0));
    }

    const std::wstring text = WindowText(draw->hdr.hwndFrom);
    RECT text_rect = {left_text ? rect.left : box.right, rect.top, left_text ? box.left : rect.right, rect.bottom};
    InflateRect(&text_rect, -padding, 0);
    const bool multiline = (style & BS_MULTILINE) != 0;
    const UINT format = (multiline ? DT_WORDBREAK : DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS) | (show_cues ? 0 : DT_HIDEPREFIX);
    if (multiline)
    {
        // native vertical centering requires a single line
        RECT measured = text_rect;
        DrawTextW(hdc, text.c_str(), -1, &measured, format | DT_CALCRECT);
        text_rect.top += std::max(0, static_cast<int>((text_rect.bottom - text_rect.top) - (measured.bottom - measured.top)) / 2);
    }
    SetBkMode(hdc, TRANSPARENT);
    const COLORREF old_color = SetTextColor(hdc, disabled ? colors.muted_text : colors.text);
    DrawTextW(hdc, text.c_str(), -1, &text_rect, format);
    // the dots of a focus rect depend on the text color
    SetTextColor(hdc, old_color);

    if (focused && show_cues)
    {
        RECT focus_rect = text_rect;
        RECT measured = text_rect;
        TEXTMETRICW metrics = {};
        if (DrawTextW(hdc, text.c_str(), -1, &measured, format | DT_CALCRECT) > 0 && GetTextMetricsW(hdc, &metrics))
        {
            focus_rect.right = std::min(focus_rect.right, measured.right);
            const LONG top = (rect.top + rect.bottom - (measured.bottom - measured.top)) / 2;
            focus_rect.top = top + metrics.tmInternalLeading;
            focus_rect.bottom = top + metrics.tmHeight;
        }
        InflateRect(&focus_rect, 1, 1);
        DrawFocusRect(hdc, &focus_rect);
    }
    return CDRF_SKIPDEFAULT;
}

void PaintComboBox(HWND combo, HDC hdc, bool hover)
{
    RECT rect = {};
    GetClientRect(combo, &rect);
    if (rect.right <= rect.left || rect.bottom <= rect.top)
    {
        return;
    }
    const ThemeColors& colors = CurrentThemeColors();
    const bool enabled = IsWindowEnabled(combo) != FALSE;
    const bool hot = hover && enabled;
    const auto font = reinterpret_cast<HFONT>(SendMessageW(combo, WM_GETFONT, 0, 0));
    const HGDIOBJ old_font = font ? SelectObject(hdc, font) : nullptr;
    SetBkMode(hdc, TRANSPARENT);

    COMBOBOXINFO info = {sizeof(info)};
    RECT button = rect;
    if (GetComboBoxInfo(combo, &info))
    {
        button = info.rcButton;
    }
    else
    {
        button.left = rect.right - SystemMetricForDpi(SM_CXVSCROLL, WindowDpi(combo));
    }
    if (button.left > rect.left)
    {
        button.left -= 1;
    }

    const LONG_PTR kind = GetWindowLongPtrW(combo, GWL_STYLE) & CBS_DROPDOWNLIST;
    const bool focused = (kind == CBS_DROPDOWNLIST && GetFocus() == combo) || (kind == CBS_DROPDOWN && info.hwndItem && GetFocus() == info.hwndItem);
    const COLORREF border = !enabled ? colors.border : focused ? colors.focus
                                                   : hot       ? colors.hover
                                                               : colors.border;
    const COLORREF text = enabled ? colors.text : colors.muted_text;
    const COLORREF fill = hot ? colors.hover : colors.surface;

    const UniqueNative<HTHEME, CloseThemeData> combo_theme(OpenThemeData(combo, VSCLASS_COMBOBOX));
    FillRect(hdc, kind == CBS_DROPDOWNLIST ? &rect : &button, CachedBrush(fill));
    if (combo_theme)
    {
        RECT arrow = button;
        OffsetRect(&arrow, 0, -1);
        DrawThemeBackground(combo_theme.get(), hdc, CP_DROPDOWNBUTTONRIGHT, enabled ? CBXSR_NORMAL : CBXSR_DISABLED, &arrow, nullptr);
    }
    else
    {
        const HGDIOBJ old_pen = SelectObject(hdc, CachedPen(text));
        const HGDIOBJ old_brush = SelectObject(hdc, CachedBrush(text));
        const int mid_x = (button.left + button.right) / 2;
        const int mid_y = (button.top + button.bottom) / 2;
        const POINT arrow[3] = {{mid_x - 4, mid_y - 2}, {mid_x + 4, mid_y - 2}, {mid_x, mid_y + 3}};
        Polygon(hdc, arrow, 3);
        SelectObject(hdc, old_brush);
        SelectObject(hdc, old_pen);
    }

    if (kind == CBS_DROPDOWNLIST)
    {
        const std::wstring label = WindowText(combo);
        RECT text_rect = info.rcItem;
        InflateRect(&text_rect, -2, 0);
        const UINT format = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX;
        const COLORREF old_color = SetTextColor(hdc, text);
        DrawTextW(hdc, label.c_str(), -1, &text_rect, format);
        SetTextColor(hdc, old_color);
        if (enabled && focused && SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0) == FALSE)
        {
            DrawFocusRect(hdc, &info.rcItem);
        }
    }

    const HGDIOBJ old_pen = SelectObject(hdc, CachedPen(border));
    if (kind != CBS_DROPDOWNLIST)
    {
        const POINT edge[] = {{button.left - 1, button.top}, {button.left - 1, button.bottom}};
        Polyline(hdc, edge, static_cast<int>(std::size(edge)));
    }
    const HGDIOBJ old_brush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, rect.left, rect.top, rect.right, rect.bottom);
    SelectObject(hdc, old_brush);
    SelectObject(hdc, old_pen);
    if (old_font)
    {
        SelectObject(hdc, old_font);
    }
}

LRESULT CALLBACK ComboProc(HWND combo, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR hot)
{
    // owner drawn items can store data in place of text
    const LONG_PTR combo_style = GetWindowLongPtrW(combo, GWL_STYLE);
    const bool paint = !ThemeHighContrast() && (combo_style & CBS_DROPDOWNLIST) != CBS_SIMPLE && !(combo_style & (CBS_OWNERDRAWFIXED | CBS_OWNERDRAWVARIABLE));
    switch (message)
    {
    case WM_NCDESTROY:
        RemoveWindowSubclass(combo, ComboProc, kComboSubclassId);
        break;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        if (paint)
        {
            return reinterpret_cast<LRESULT>(ThemeControlColor(message, reinterpret_cast<HDC>(wparam), reinterpret_cast<HWND>(lparam)));
        }
        break;
    case WM_MOUSEMOVE:
        if (!hot)
        {
            SetWindowSubclass(combo, ComboProc, kComboSubclassId, TRUE);
            TRACKMOUSEEVENT track = {sizeof(track), TME_LEAVE, combo, 0};
            TrackMouseEvent(&track);
            InvalidateRect(combo, nullptr, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        if (hot)
        {
            SetWindowSubclass(combo, ComboProc, kComboSubclassId, FALSE);
            InvalidateRect(combo, nullptr, FALSE);
        }
        break;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_ENABLE:
        InvalidateRect(combo, nullptr, FALSE);
        break;
    case WM_ERASEBKGND:
        if (paint)
        {
            return 1;
        }
        break;
    case WM_PRINTCLIENT:
        if (paint)
        {
            PaintComboBox(combo, reinterpret_cast<HDC>(wparam), hot != 0);
            return 0;
        }
        break;
    case WM_PAINT:
        if (paint)
        {
            // editable combo text paints over the buffer
            if ((combo_style & CBS_DROPDOWNLIST) != CBS_DROPDOWN)
            {
                PaintBuffered(combo);
                return 0;
            }
            PAINTSTRUCT paint_struct = {};
            PaintComboBox(combo, BeginPaint(combo, &paint_struct), hot != 0);
            EndPaint(combo, &paint_struct);
            return 0;
        }
        break;
    default:
        break;
    }
    return DefSubclassProc(combo, message, wparam, lparam);
}

void PaintGroupBox(HWND group, HDC hdc)
{
    const ThemeColors& colors = CurrentThemeColors();
    RECT rect = {};
    GetClientRect(group, &rect);
    FillRect(hdc, &rect, ThemeBrush(ThemeFill::kBackground));
    const auto font = reinterpret_cast<HFONT>(SendMessageW(group, WM_GETFONT, 0, 0));
    const HGDIOBJ old_font = font ? SelectObject(hdc, font) : nullptr;
    const std::wstring text = WindowText(group);
    SIZE text_size = {};
    GetTextExtentPoint32W(hdc, text.empty() ? L"M" : text.c_str(), text.empty() ? 1 : static_cast<int>(text.size()), &text_size);
    RECT frame = rect;
    frame.top += text_size.cy / 2;
    RECT text_rect = rect;
    if (!text.empty())
    {
        const bool centered = (GetWindowLongPtrW(group, GWL_STYLE) & BS_CENTER) == BS_CENTER;
        text_rect.left += centered ? (rect.right - rect.left - text_size.cx) / 2 : Scale(kGroupTextInsetDip, WindowDpi(group));
        text_rect.right = text_rect.left + text_size.cx + 4;
        text_rect.bottom = text_rect.top + text_size.cy;
    }
    // callers printing the client can supply their own clip region
    const int saved = text.empty() ? 0 : SaveDC(hdc);
    if (saved)
    {
        ExcludeClipRect(hdc, text_rect.left, text_rect.top, text_rect.right, text_rect.bottom);
    }
    const HGDIOBJ old_pen = SelectObject(hdc, CachedPen(colors.border));
    const HGDIOBJ old_brush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, frame.left, frame.top, frame.right, frame.bottom);
    SelectObject(hdc, old_brush);
    SelectObject(hdc, old_pen);
    if (saved)
    {
        RestoreDC(hdc, saved);
    }
    if (!text.empty())
    {
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, IsWindowEnabled(group) ? colors.text : colors.muted_text);
        DrawTextW(hdc, text.c_str(), static_cast<int>(text.size()), &text_rect, DT_SINGLELINE | DT_LEFT | DT_NOPREFIX);
    }
    if (old_font)
    {
        SelectObject(hdc, old_font);
    }
}

LRESULT CALLBACK GroupBoxProc(HWND group, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR)
{
    if (message != WM_NCDESTROY && ThemeHighContrast())
    {
        return DefSubclassProc(group, message, wparam, lparam);
    }
    switch (message)
    {
    case WM_NCDESTROY:
        RemoveWindowSubclass(group, GroupBoxProc, kGroupBoxSubclassId);
        break;
    case WM_ENABLE:
        {
            // group frame shows through controls
            const LRESULT result = DefSubclassProc(group, message, wparam, lparam);
            RECT rect = {};
            if (HWND parent = GetParent(group); ChildRect(parent, group, &rect))
            {
                RedrawWindow(parent, &rect, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
            }
            return result;
        }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        PaintBuffered(group);
        return 0;
    case WM_PRINTCLIENT:
        PaintGroupBox(group, reinterpret_cast<HDC>(wparam));
        return 0;
    default:
        break;
    }
    return DefSubclassProc(group, message, wparam, lparam);
}

// dark trees skip native erase to avoid a window color flash
LRESULT CALLBACK TreeProc(HWND tree, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR)
{
    switch (message)
    {
    case WM_NCDESTROY:
        RemoveWindowSubclass(tree, TreeProc, kTreeSubclassId);
        break;
    case WM_ERASEBKGND:
        if (ThemeDark() && !ThemeHighContrast())
        {
            return 1;
        }
        break;
    case WM_PRINTCLIENT:
        if (ThemeDark() && !ThemeHighContrast())
        {
            RECT rect = {};
            GetClientRect(tree, &rect);
            FillRect(reinterpret_cast<HDC>(wparam), &rect, ThemeBrush(ThemeFill::kPanel));
        }
        break;
    default:
        break;
    }
    return DefSubclassProc(tree, message, wparam, lparam);
}

// lists and trees draw their check boxes light in every theme
void PaintCheckImages(HWND window)
{
    const bool tree = ClassIs(window, WC_TREEVIEWW);
    if (tree ? !(GetWindowLongPtrW(window, GWL_STYLE) & TVS_CHECKBOXES) : !(ListView_GetExtendedListViewStyle(window) & LVS_EX_CHECKBOXES))
    {
        return;
    }
    const HIMAGELIST images = tree ? TreeView_GetImageList(window, TVSIL_STATE) : ListView_GetImageList(window, LVSIL_STATE);
    int width = 0;
    int height = 0;
    const UniqueNative<HTHEME, CloseThemeData> theme(ThemeHighContrast() ? nullptr : OpenThemeData(window, L"Button"));
    if (!theme || !images || !ImageList_GetIconSize(images, &width, &height))
    {
        return;
    }
    const BITMAPINFO info = {{sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB}};
    const UniqueNative<HDC, DeleteDC> dc(CreateCompatibleDC(nullptr));
    // state image 0 of a tree is never drawn
    const int first = tree ? 1 : 0;
    for (int index = first; index < first + 2; ++index)
    {
        // a new section is transparent
        const UniqueNative<HBITMAP, DeleteObject> bitmap(CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, nullptr, nullptr, 0));
        const HGDIOBJ old = SelectObject(dc.get(), bitmap.get());
        const RECT box = {0, 0, width, height};
        DrawThemeBackground(theme.get(), dc.get(), BP_CHECKBOX, index == first ? CBS_UNCHECKEDNORMAL : CBS_CHECKEDNORMAL, &box, nullptr);
        SelectObject(dc.get(), old);
        ImageList_Replace(images, index, bitmap.get(), nullptr);
    }
}

// what lists and trees leave light, the rename box, the check boxes and a disabled list
LRESULT CALLBACK LabelEditProc(HWND owner, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR)
{
    if (message == WM_THEMECHANGED || message == WM_SYSCOLORCHANGE)
    {
        const LRESULT result = DefSubclassProc(owner, message, wparam, lparam);
        PaintCheckImages(owner);
        return result;
    }
    if (message == WM_CTLCOLOREDIT)
    {
        AddSelectAllShortcut(reinterpret_cast<HWND>(lparam));
        if (ThemeHighContrast())
        {
            return DefSubclassProc(owner, message, wparam, lparam);
        }
        const HDC hdc = reinterpret_cast<HDC>(wparam);
        SetTextColor(hdc, CurrentThemeColors().text);
        SetBkColor(hdc, CurrentThemeColors().panel);
        return reinterpret_cast<LRESULT>(ThemeBrush(ThemeFill::kPanel));
    }
    // a list that hears it is disabled paints a light background, windows blocks the input itself
    if (message == WM_ENABLE && ClassIs(owner, WC_LISTVIEWW))
    {
        const bool own = ThemeDark() && !ThemeHighContrast();
        ListView_SetTextColor(owner, wparam || !own ? CurrentThemeColors().text : CurrentThemeColors().muted_text);
        const LRESULT result = DefSubclassProc(owner, message, own ? TRUE : wparam, lparam);
        InvalidateRect(owner, nullptr, TRUE);
        return result;
    }
    if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(owner, LabelEditProc, kLabelEditSubclassId);
    }
    return DefSubclassProc(owner, message, wparam, lparam);
}

LPCWSTR RoleProperty();

// a disabled label gets a white edge from the control, drawn as an enabled one it takes the muted color
LRESULT CALLBACK StaticProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR)
{
    if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(window, StaticProc, kStaticSubclassId);
    }
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    const LONG_PTR type = style & SS_TYPEMASK;
    const bool label = type <= SS_RIGHT || type == SS_SIMPLE || type == SS_LEFTNOWORDWRAP;
    if ((message != WM_PAINT && message != WM_PRINTCLIENT) || !label || !(style & WS_DISABLED) || !ThemeDark() || ThemeHighContrast())
    {
        return DefSubclassProc(window, message, wparam, lparam);
    }
    const HANDLE role = GetPropW(window, RoleProperty());
    SetPropW(window, RoleProperty(), reinterpret_cast<HANDLE>(static_cast<uintptr_t>(TextRole::kDisabled) + 1));
    SetWindowLongPtrW(window, GWL_STYLE, style & ~WS_DISABLED);
    const LRESULT result = DefSubclassProc(window, message, wparam, lparam);
    SetWindowLongPtrW(window, GWL_STYLE, style);
    SetPropW(window, RoleProperty(), role);
    return result;
}

// the frame around the drop-down calendar
LRESULT CALLBACK DateFrameProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR)
{
    if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(window, DateFrameProc, kDateSubclassId);
    }
    const bool paint = message == WM_ERASEBKGND || message == WM_PAINT || message == WM_PRINTCLIENT;
    return paint && ThemeOwnColors() ? HandleFillPaint(window, message, wparam, ThemeBrush(ThemeFill::kField)) : DefSubclassProc(window, message, wparam, lparam);
}

// date fields and calendars have no dark visual style and take no colors
LRESULT CALLBACK DateProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR)
{
    const bool paint = ThemeOwnColors();
    switch (message)
    {
    case WM_NCDESTROY:
        RemoveWindowSubclass(window, DateProc, kDateSubclassId);
        break;
    case WM_ERASEBKGND:
        if (paint)
        {
            return 1;
        }
        break;
    case WM_PAINT:
        if (paint)
        {
            PaintBuffered(window);
            return 0;
        }
        break;
    case WM_PRINTCLIENT:
        if (paint)
        {
            RECT rect = {};
            GetClientRect(window, &rect);
            PaintTurned(reinterpret_cast<HDC>(wparam), rect, [&](HDC hdc) { DefSubclassProc(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(hdc), PRF_CLIENT); });
            return 0;
        }
        break;
    case WM_NOTIFY:
        // the drop-down calendar is there before its first notification
        if (HWND calendar = ClassIs(window, DATETIMEPICK_CLASSW) ? DateTime_GetMonthCal(window) : nullptr)
        {
            EnsureSubclass(calendar, DateProc, kDateSubclassId);
            EnsureSubclass(GetParent(calendar), DateFrameProc, kDateSubclassId);
        }
        break;
    default:
        break;
    }
    return DefSubclassProc(window, message, wparam, lparam);
}

void ApplyControl(HWND window)
{
    wchar_t name[64] = {};
    GetClassNameW(window, name, static_cast<int>(std::size(name)));
    const ThemeColors& colors = CurrentThemeColors();
    // keep the header sort arrow visible outside contrast mode
    if (ClassIs(name, WC_HEADERW))
    {
        SetThemeClass(window, L"DarkMode_ItemsView", L"ItemsView");
    }
    // the class of the other controls takes the visual style from a progress bar
    else if (!ClassIs(name, PROGRESS_CLASSW))
    {
        SetThemeClass(window);
    }
    if (ClassIs(name, WC_COMBOBOXW))
    {
        EnsureSubclass(window, ComboProc, kComboSubclassId);
        COMBOBOXINFO info = {sizeof(info)};
        if (GetComboBoxInfo(window, &info))
        {
            SetThemeClass(info.hwndList);
        }
        SetThemeClass(window, L"CFD");
    }
    else if (ClassIs(name, WC_EDITW))
    {
        RedrawWindow(window, nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE);
    }
    else if (ClassIs(name, WC_LISTVIEWW))
    {
        const COLORREF background = ThemeHighContrast() ? colors.background : colors.panel;
        ListView_SetBkColor(window, background);
        ListView_SetTextBkColor(window, background);
        SetThemeClass(ListView_GetToolTips(window));
        EnsureSubclass(window, LabelEditProc, kLabelEditSubclassId);
        // a disabled list with rows keeps its old background without the first one
        SendMessageW(window, WM_ENABLE, TRUE, 0);
        SendMessageW(window, WM_ENABLE, IsWindowEnabled(window), 0);
        PaintCheckImages(window);
    }
    else if (ClassIs(name, WC_TREEVIEWW))
    {
        const bool contrast = ThemeHighContrast();
        TreeView_SetBkColor(window, contrast ? CLR_NONE : colors.panel);
        TreeView_SetTextColor(window, contrast ? CLR_NONE : colors.text);
        TreeView_SetLineColor(window, contrast ? CLR_DEFAULT : colors.border);
        SetThemeClass(TreeView_GetToolTips(window));
        EnsureSubclass(window, TreeProc, kTreeSubclassId);
        EnsureSubclass(window, LabelEditProc, kLabelEditSubclassId);
        PaintCheckImages(window);
    }
    else if (ClassIs(name, WC_STATICW))
    {
        EnsureSubclass(window, StaticProc, kStaticSubclassId);
    }
    else if (ClassIs(name, DATETIMEPICK_CLASSW) || ClassIs(name, MONTHCAL_CLASSW))
    {
        AllowDarkForWindow(window, false);
        SetWindowTheme(window, nullptr, nullptr);
        EnsureSubclass(window, DateProc, kDateSubclassId);
    }
    else if (ClassIs(name, WC_BUTTONW) && (GetWindowLongPtrW(window, GWL_STYLE) & BS_TYPEMASK) == BS_GROUPBOX)
    {
        EnsureSubclass(window, GroupBoxProc, kGroupBoxSubclassId);
    }
    else if (ClassIs(name, TOOLBARCLASSNAMEW))
    {
        SetThemeClass(reinterpret_cast<HWND>(SendMessageW(window, TB_GETTOOLTIPS, 0, 0)));
    }
    InvalidateRect(window, nullptr, TRUE);
}

LPCWSTR RoleProperty()
{
    // a global atom reference outlives the process unless it is deleted
    static const UniqueNative<ATOM, GlobalDeleteAtom> atom(GlobalAddAtomW(L"win32ui.TextRole"));
    return MAKEINTATOM(atom.get());
}

} // namespace

BOOL CALLBACK RefreshLibraryControl(HWND window, LPARAM)
{
    wchar_t name[64] = {};
    GetClassNameW(window, name, static_cast<int>(std::size(name)));
    if (ClassIs(name, WC_LISTVIEWW))
    {
        RefreshListView(window);
    }
    else if (ClassIs(name, TOOLBARCLASSNAMEW))
    {
        RefreshToolbar(window);
    }
    else if (ClassIs(name, STATUSCLASSNAMEW))
    {
        RefreshStatusBar(window);
    }
    else if (ClassIs(name, WC_TABCONTROLW))
    {
        RefreshTabStrip(window);
    }
    else if (ClassIs(name, L"win32ui.Splitter"))
    {
        InvalidateRect(window, nullptr, FALSE);
    }
    return TRUE;
}

void ApplyThemeToWindow(HWND window)
{
    if (!window || !IsWindow(window))
    {
        return;
    }
    if ((GetWindowLongPtrW(window, GWL_STYLE) & WS_CAPTION) == WS_CAPTION)
    {
        const bool dark = !ThemeHighContrast() && ThemeDark();
        AllowDarkForWindow(window, dark);
        SetCaptionDark(window, dark);
        SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    ApplyControl(window);
    EnumChildWindows(
        window,
        [](HWND child, LPARAM) -> BOOL {
            ApplyControl(child);
            return TRUE;
        },
        0
    );
}

void PaintTurned(HDC hdc, const RECT& rect, const std::function<void(HDC)>& paint)
{
    const LONG width = rect.right - rect.left;
    const LONG height = rect.bottom - rect.top;
    const BITMAPINFO info = {{sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB}};
    void* bits = nullptr;
    const UniqueNative<HDC, DeleteDC> dc(CreateCompatibleDC(hdc));
    const UniqueNative<HBITMAP, DeleteObject> bitmap(CreateDIBSection(hdc, &info, DIB_RGB_COLORS, &bits, nullptr, 0));
    if (!dc || !bitmap)
    {
        paint(hdc);
        return;
    }
    const HGDIOBJ old = SelectObject(dc.get(), bitmap.get());
    SetWindowOrgEx(dc.get(), rect.left, rect.top, nullptr);
    PatBlt(dc.get(), rect.left, rect.top, width, height, WHITENESS);
    paint(dc.get());
    GdiFlush();
    const bool dark = ThemeDark();
    const COLORREF low = dark ? CurrentThemeColors().field : CurrentThemeColors().text;
    const COLORREF high = dark ? CurrentThemeColors().text : CurrentThemeColors().field;
    for (RGBQUAD& pixel : std::span(static_cast<RGBQUAD*>(bits), static_cast<size_t>(width) * height))
    {
        const int turn = dark ? 255 - std::max({pixel.rgbRed, pixel.rgbGreen, pixel.rgbBlue}) - std::min({pixel.rgbRed, pixel.rgbGreen, pixel.rgbBlue}) : 0;
        const auto mix = [turn](BYTE value, int from, int to) { return static_cast<BYTE>(from + (to - from) * (value + turn) / 255); };
        pixel = {mix(pixel.rgbBlue, GetBValue(low), GetBValue(high)), mix(pixel.rgbGreen, GetGValue(low), GetGValue(high)), mix(pixel.rgbRed, GetRValue(low), GetRValue(high)), 0};
    }
    BitBlt(hdc, rect.left, rect.top, width, height, dc.get(), rect.left, rect.top, SRCCOPY);
    SelectObject(dc.get(), old);
}

void SetThemeClass(HWND window, const wchar_t* dark_class, const wchar_t* light_class)
{
    if (!window)
    {
        return;
    }
    const bool contrast = ThemeHighContrast();
    const bool dark = !contrast && ThemeDark();
    const wchar_t* name = dark ? dark_class : light_class;
    AllowDarkForWindow(window, dark);
    SetWindowTheme(window, contrast ? nullptr : name, nullptr);
}

void ThemeTooltips()
{
    EnumThreadWindows(
        GetCurrentThreadId(),
        [](HWND window, LPARAM) -> BOOL {
            if (ClassIs(window, TOOLTIPS_CLASSW))
            {
                SetThemeClass(window);
            }
            return TRUE;
        },
        0
    );
}

void ReapplyTheme(HWND top_level)
{
    // setting a theme sends a synchronous theme change notification
    static bool reapplying = false;
    if (!top_level || !IsWindow(top_level) || reapplying)
    {
        return;
    }
    reapplying = true;
    ApplyThemeToWindow(top_level);
    EnumChildWindows(top_level, RefreshLibraryControl, 0);

    ThemeTooltips();
    ReapplyThemeToDialogs();
    ApplyAutoCompleteTheme();
    RedrawWindow(top_level, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
    reapplying = false;
}

HBRUSH ThemeControlColor(UINT message, HDC hdc, HWND control)
{
    if (ThemeHighContrast())
    {
        HWND window = message == WM_CTLCOLORDLG ? control : GetParent(control);
        return reinterpret_cast<HBRUSH>(DefWindowProcW(window, message, reinterpret_cast<WPARAM>(hdc), reinterpret_cast<LPARAM>(control)));
    }
    const ThemeColors& colors = CurrentThemeColors();
    switch (message)
    {
    case WM_CTLCOLOREDIT:
        SetTextColor(hdc, colors.text);
        SetBkColor(hdc, colors.field);
        return ThemeBrush(ThemeFill::kField);
    case WM_CTLCOLORLISTBOX:
        SetTextColor(hdc, colors.text);
        SetBkColor(hdc, colors.surface);
        return ThemeBrush(ThemeFill::kSurface);
    case WM_CTLCOLORSTATIC:
        {
            if (ClassIs(control, WC_EDITW))
            {
                const bool enabled = IsWindowEnabled(control) != FALSE;
                SetTextColor(hdc, enabled ? colors.text : colors.muted_text);
                SetBkColor(hdc, enabled ? colors.field : colors.background);
                return ThemeBrush(enabled ? ThemeFill::kField : ThemeFill::kBackground);
            }
            const TextRole role = GetTextRole(control);
            const COLORREF color = control && !IsWindowEnabled(control) ? colors.muted_text
                                   : role == TextRole::kError           ? colors.error
                                   : role == TextRole::kDisabled        ? colors.muted_text
                                                                        : colors.text;
            SetTextColor(hdc, color);
            SetBkColor(hdc, colors.background);
            SetBkMode(hdc, TRANSPARENT);
            return ThemeBrush(ThemeFill::kBackground);
        }
    case WM_CTLCOLORBTN:
    default:
        const bool button = message == WM_CTLCOLORBTN;
        SetTextColor(hdc, button && control && !IsWindowEnabled(control) ? colors.muted_text : colors.text);
        SetBkColor(hdc, button ? colors.surface : colors.background);
        SetBkMode(hdc, TRANSPARENT);
        return ThemeBrush(ThemeFill::kBackground);
    }
}

bool ThemeCustomDraw(NMHDR* header, LRESULT* result)
{
    if (!header || !result || header->code != NM_CUSTOMDRAW || ThemeHighContrast())
    {
        return false;
    }
    if (ClassIs(header->hwndFrom, WC_BUTTONW))
    {
        const LRESULT drawn = DrawCheckBox(reinterpret_cast<const NMCUSTOMDRAW*>(header));
        if (drawn == CDRF_DODEFAULT)
        {
            return false;
        }
        *result = drawn;
        return true;
    }
    if (ClassIs(header->hwndFrom, WC_TREEVIEWW) && ThemeDark())
    {
        // dark visual style gives hovered items no background
        auto* draw = reinterpret_cast<NMTVCUSTOMDRAW*>(header);
        const ThemeColors& colors = CurrentThemeColors();
        *result = CDRF_DODEFAULT;
        if (draw->nmcd.dwDrawStage == CDDS_PREPAINT)
        {
            *result = CDRF_NOTIFYITEMDRAW;
        }
        else if (draw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT && !(draw->nmcd.uItemState & CDIS_SELECTED))
        {
            draw->clrText = colors.text;
            draw->clrTextBk = (draw->nmcd.uItemState & CDIS_HOT) ? colors.hover : colors.panel;
            *result = CDRF_NEWFONT;
        }
        return true;
    }
    return false;
}

void SetTextRole(HWND label, TextRole role)
{
    if (!label || !IsWindow(label) || GetTextRole(label) == role)
    {
        return;
    }
    SetPropW(label, RoleProperty(), reinterpret_cast<HANDLE>(static_cast<uintptr_t>(role) + 1));
    InvalidateRect(label, nullptr, TRUE);
}

TextRole GetTextRole(HWND label)
{
    const uintptr_t value = label ? reinterpret_cast<uintptr_t>(GetPropW(label, RoleProperty())) : 0;
    return value ? static_cast<TextRole>(value - 1) : TextRole::kNormal;
}

bool SetupDialogList(HWND list, const ListViewHooks* hooks, DWORD extra_styles, std::vector<ListColumn> columns)
{
    // state images follow the theme of the list when check boxes are enabled
    ApplyThemeToWindow(list);
    if (!AttachDialogListView(list, hooks, extra_styles))
    {
        return false;
    }
    if (!columns.empty())
    {
        for (ListColumn& column : columns)
        {
            column.default_width_dip = column.width_dip;
        }
        if (!SetListColumns(list, std::move(columns)))
        {
            return false;
        }
    }
    ShowListGridButton(list);
    return true;
}

} // namespace win32ui
