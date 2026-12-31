// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/main_window.h"

#include "win32ui/dialog/dialog_window_internal.h"
#include "win32ui/dialog/edit.h"
#include "win32ui/focus.h"
#include "win32ui/gdi/buffered_paint.h"
#include "win32ui/gdi/fonts.h"
#include "win32ui/gdi/fonts_internal.h"
#include "win32ui/menu/menu_bar_internal.h"
#include "win32ui/theme/palette.h"
#include "win32ui/theme/theme.h"
#include "win32ui/theme/theme_internal.h"
#include "win32ui/toolbar/toolbar.h"
#include "win32ui/window_metrics.h"

#include <dwmapi.h>

#include <map>
#include <utility>

namespace win32ui
{

namespace
{

constexpr UINT kDpiChangedMessage = 0x02E0;

struct MainState
{
    MenuBar menu;
    FontSet fonts;
    HWND last_focus = nullptr;
};

std::map<HWND, MainState> g_states;

HWND FocusTarget(HWND window)
{
    const HWND last = g_states[window].last_focus;
    if (IsChild(window, last) && IsWindowVisible(last) && EnabledUpTo(last, window))
    {
        return last;
    }
    // returns any child when none has a tab stop
    const HWND next = GetNextDlgTabItem(window, nullptr, FALSE);
    return next && (GetWindowLongPtrW(next, GWL_STYLE) & WS_TABSTOP) ? next : nullptr;
}

} // namespace

bool SetMainMenu(HWND window, HMENU menu)
{
    MainState& state = g_states[window];
    if (!state.menu.Attach(window, menu))
    {
        return false;
    }
    // first RefreshMainWindow themes the first menu
    if (state.fonts.ui())
    {
        state.menu.ApplyTheme();
    }
    return true;
}

void RefreshMainWindow(HWND window)
{
    // null would set the fonts of every top level window
    if (!IsWindow(window))
    {
        return;
    }
    MainState& state = g_states[window];
    // controls use the old font until they get the new one
    FontSet fonts;
    if (const UINT dpi = WindowDpi(window); !IsUIFont(state.fonts.ui(), dpi))
    {
        fonts.Create(dpi);
        std::swap(state.fonts, fonts);
    }
    SetFontTree(window, state.fonts.ui());
    AddSelectAllShortcut(window);
    ReapplyFontsToDialogs();
    const auto current = g_states.find(window);
    if (current == g_states.end())
    {
        return;
    }
    current->second.menu.ApplyTheme();
    ReapplyTheme(window);
    LayOutAgain(window);
    RedrawWindow(window, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
}

void ShowMainWindow(HWND window, int show_command, bool maximized)
{
    if (maximized)
    {
        show_command = SW_SHOWMAXIMIZED;
    }
    else if (show_command != SW_SHOWMAXIMIZED && show_command != SW_SHOWNOACTIVATE && show_command != SW_SHOWNA)
    {
        // windows replaces the first SW_SHOWNORMAL with the state the process was started with
        show_command = SW_RESTORE;
    }
    BOOL cloak = TRUE;
    DwmSetWindowAttribute(window, DWMWA_CLOAK, &cloak, sizeof(cloak));
    ShowWindow(window, show_command);
    RedrawWindow(window, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
    cloak = FALSE;
    DwmSetWindowAttribute(window, DWMWA_CLOAK, &cloak, sizeof(cloak));
}

LRESULT DefMainWindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message)
    {
    case WM_GETFONT:
        return reinterpret_cast<LRESULT>(g_states[window].fonts.ui());
    case WM_NCPAINT:
    case WM_NCACTIVATE:
        {
            const LRESULT result = DefWindowProcW(window, message, wparam, lparam);
            g_states[window].menu.PaintSeparator();
            return result;
        }
    case WM_MEASUREITEM:
        if (g_states[window].menu.Measure(reinterpret_cast<MEASUREITEMSTRUCT*>(lparam)))
        {
            return TRUE;
        }
        break;
    case WM_DRAWITEM:
        if (g_states[window].menu.Draw(reinterpret_cast<const DRAWITEMSTRUCT*>(lparam)))
        {
            return TRUE;
        }
        break;
    case WM_ERASEBKGND:
    case WM_PAINT:
    case WM_PRINTCLIENT:
        return HandleFillPaint(window, message, wparam, ThemeBrush(ThemeFill::kBackground));
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORLISTBOX:
        return reinterpret_cast<LRESULT>(ThemeControlColor(message, reinterpret_cast<HDC>(wparam), reinterpret_cast<HWND>(lparam)));
    case WM_NOTIFY:
        {
            auto* header = reinterpret_cast<NMHDR*>(lparam);
            if (LRESULT result = 0; ToolbarNotify(header, &result) || ThemeCustomDraw(header, &result))
            {
                return result;
            }
            break;
        }
    case WM_ACTIVATE:
        if (const HWND last = ActivationFocus(window, wparam, &g_states[window].last_focus))
        {
            SetFocus(last);
            return 0;
        }
        break;
    case WM_SYSCOMMAND:
        // minimizing takes the focus away before WM_ACTIVATE
        if ((wparam & 0xFFF0) == SC_MINIMIZE)
        {
            ActivationFocus(window, WA_INACTIVE, &g_states[window].last_focus);
        }
        break;
    case WM_SETFOCUS:
        // restoring gives the focus to the frame before WM_ACTIVATE
        if (const HWND target = FocusTarget(window))
        {
            SetFocus(target);
            return 0;
        }
        break;
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        if (ThemeMessage(message, lparam) || (message == WM_SETTINGCHANGE && wparam == SPI_SETNONCLIENTMETRICS))
        {
            RefreshMainWindow(window);
        }
        break;
    case kDpiChangedMessage:
        if (!DpiOverride())
        {
            ApplySuggestedRect(window, reinterpret_cast<const RECT*>(lparam));
            RefreshMainWindow(window);
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case WM_NCDESTROY:
        g_states.erase(window);
        break;
    default:
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

} // namespace win32ui
