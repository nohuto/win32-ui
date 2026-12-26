// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/dialog/edit.h"

#include "win32ui/dialog/dialog_layout_internal.h"
#include "win32ui/gdi/fonts.h"
#include "win32ui/menu/popup_menu.h"
#include "win32ui/text/text.h"
#include "win32ui/theme/theme_internal.h"
#include "win32ui/window.h"
#include "win32ui/window_metrics.h"

#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>
#include <iterator>
#include <new>
#include <string>

namespace win32ui
{

namespace
{

constexpr UINT_PTR kSingleLineSubclassId = 1;
constexpr UINT_PTR kSelectAllSubclassId = 2;
constexpr UINT_PTR kSelectOnFocusSubclassId = 3;
constexpr UINT_PTR kPaddingSubclassId = 4;
constexpr int kMenuOffsetDip = 8;

LRESULT CALLBACK SelectAllProc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR)
{
    if (message == WM_KEYDOWN && wparam == 'A' && (GetKeyState(VK_CONTROL) & 0x8000) && !(GetKeyState(VK_MENU) & 0x8000))
    {
        SendMessageW(edit, EM_SETSEL, 0, -1);
        return 0;
    }
    if (message == WM_CHAR && wparam == 1)
    {
        return 0;
    }
    // the balloon of a number field is a light tooltip
    if (message == EM_SHOWBALLOONTIP)
    {
        const LRESULT result = DefSubclassProc(edit, message, wparam, lparam);
        ThemeTooltips();
        return result;
    }
    if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(edit, SelectAllProc, kSelectAllSubclassId);
    }
    return DefSubclassProc(edit, message, wparam, lparam);
}

bool IsEditControl(HWND window)
{
    wchar_t name[32] = {};
    GetClassNameW(window, name, static_cast<int>(std::size(name)));
    return _wcsicmp(name, L"Edit") == 0 || _wcsnicmp(name, L"RichEdit", 8) == 0;
}

void AddSelectAll(HWND edit)
{
    if (IsEditControl(edit))
    {
        EnsureSubclass(edit, SelectAllProc, kSelectAllSubclassId);
    }
}

LRESULT CALLBACK SingleLineProc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR)
{
    // a multiline edit types the tab of ctrl+tab at key down
    if ((message == WM_CHAR && (wparam == L'\r' || wparam == L'\n' || wparam == L'\t')) || (message == WM_KEYDOWN && wparam == VK_TAB))
    {
        return 0;
    }
    // replacing the selection can bypass the read only style
    if (message == WM_PASTE && !(GetWindowLongPtrW(edit, GWL_STYLE) & ES_READONLY))
    {
        std::wstring text;
        bool copied = true;
        if (OpenClipboard(edit))
        {
            HANDLE handle = GetClipboardData(CF_UNICODETEXT);
            if (const auto* data = handle ? static_cast<const wchar_t*>(GlobalLock(handle)) : nullptr)
            {
                // clipboard data may lack a terminator
                try
                {
                    text.assign(data, wcsnlen(data, GlobalSize(handle) / sizeof(wchar_t)));
                }
                catch (const std::bad_alloc&)
                {
                    copied = false;
                }
                GlobalUnlock(handle);
            }
            CloseClipboard();
        }
        if (!copied)
        {
            return 0;
        }
        if (text.find_first_of(L"\r\n") == std::wstring::npos)
        {
            return DefSubclassProc(edit, message, wparam, lparam);
        }
        std::ranges::replace_if(text, [](wchar_t character) { return character == L'\r' || character == L'\n'; }, L' ');
        SendMessageW(edit, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(text.c_str()));
        return 0;
    }
    if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(edit, SingleLineProc, kSingleLineSubclassId);
    }
    return DefSubclassProc(edit, message, wparam, lparam);
}

LRESULT CALLBACK SelectOnFocusProc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR)
{
    // a click places the caret after the edit gains focus
    if (message == WM_SETFOCUS || (message == WM_LBUTTONDOWN && GetFocus() != edit))
    {
        const LRESULT result = DefSubclassProc(edit, message, wparam, lparam);
        SendMessageW(edit, EM_SETSEL, 0, -1);
        SendMessageW(edit, EM_SCROLLCARET, 0, 0);
        return result;
    }
    if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(edit, SelectOnFocusProc, kSelectOnFocusSubclassId);
    }
    return DefSubclassProc(edit, message, wparam, lparam);
}

void PadEdit(HWND edit)
{
    const UINT dpi = WindowDpi(edit);
    const int horizontal = Scale(6, dpi);
    SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELONG(horizontal, horizontal));
    RECT rect = {};
    GetClientRect(edit, &rect);
    InflateRect(&rect, -horizontal, 0);
    int pad = Scale(2, dpi);
    const TEXTMETRICW metrics = FontMetrics(nullptr, edit);
    if (metrics.tmHeight > 0)
    {
        const int available = rect.bottom - rect.top;
        pad = std::max(pad, (available - static_cast<int>(metrics.tmHeight + metrics.tmExternalLeading)) / 2);
        const int line = std::min(static_cast<int>(metrics.tmHeight + metrics.tmExternalLeading), std::max(1, available - pad * 2));
        rect.top += pad;
        rect.bottom = rect.top + line;
    }
    else
    {
        InflateRect(&rect, 0, -pad);
    }
    SendMessageW(edit, EM_SETRECT, 0, reinterpret_cast<LPARAM>(&rect));
}

// the edit resets its text rectangle itself
LRESULT CALLBACK PaddingProc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR)
{
    if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(edit, PaddingProc, id);
    }
    const LRESULT result = DefSubclassProc(edit, message, wparam, lparam);
    if (message == WM_SIZE || message == WM_SETFONT || message == WM_THEMECHANGED)
    {
        PadEdit(edit);
    }
    return result;
}

} // namespace

void KeepSingleLine(HWND edit)
{
    EnsureSubclass(edit, SingleLineProc, kSingleLineSubclassId);
}

void AllowLineBreaks(HWND edit)
{
    if (edit)
    {
        RemoveWindowSubclass(edit, SingleLineProc, kSingleLineSubclassId);
    }
}

void AddSelectAllShortcut(HWND window)
{
    if (!window)
    {
        return;
    }
    AddSelectAll(window);
    EnumChildWindows(
        window,
        [](HWND child, LPARAM) -> BOOL {
            AddSelectAll(child);
            return TRUE;
        },
        0
    );
}

void RaiseSelectAllShortcut(HWND edit)
{
    RemoveWindowSubclass(edit, SelectAllProc, kSelectAllSubclassId);
    AddSelectAll(edit);
}

void SelectAllOnFocus(HWND edit)
{
    EnsureSubclass(edit, SelectOnFocusProc, kSelectOnFocusSubclassId);
}

void SetEditPadding(HWND edit)
{
    if (EnsureSubclass(edit, PaddingProc, kPaddingSubclassId))
    {
        PadEdit(edit);
    }
}

UINT ShowEditContextMenu(HWND edit, LPARAM screen_point, const EditMenuCommand* extra)
{
    HMENU menu = edit ? CreatePopupMenu() : nullptr;
    if (!menu)
    {
        return 0;
    }
    POINT point = {GET_X_LPARAM(screen_point), GET_Y_LPARAM(screen_point)};
    if (point.x == -1 && point.y == -1)
    {
        RECT rect = {};
        GetWindowRect(edit, &rect);
        point = {rect.left + Scale(kMenuOffsetDip, WindowDpi(edit)), rect.top + (rect.bottom - rect.top) / 2};
    }
    DWORD start = 0;
    DWORD end = 0;
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    const bool selection = end > start;
    const bool writable = !(GetWindowLongPtrW(edit, GWL_STYLE) & ES_READONLY);
    const bool clipboard_text = IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE;
    const auto append = [menu](bool enabled, UINT id, const wchar_t* text, const wchar_t* shortcut) {
        AppendMenuItem(menu, MF_STRING | (enabled ? MF_ENABLED : MF_GRAYED), id, text, shortcut);
    };
    append(writable && SendMessageW(edit, EM_CANUNDO, 0, 0), WM_UNDO, Text(L"&Undo"), L"Ctrl+Z");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    append(selection && writable, WM_CUT, Text(L"Cu&t"), L"Ctrl+X");
    append(selection, WM_COPY, Text(L"&Copy"), L"Ctrl+C");
    append(clipboard_text && writable, WM_PASTE, Text(L"&Paste"), L"Ctrl+V");
    if (extra)
    {
        append(extra->enabled, extra->id, extra->text, extra->shortcut);
    }
    append(selection && writable, WM_CLEAR, Text(L"&Delete"), L"Del");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    append(GetWindowTextLengthW(edit) > 0, EM_SETSEL, Text(L"Select &All"), L"Ctrl+A");
    const UINT command = static_cast<UINT>(TrackContextMenu(menu, point, GetAncestor(edit, GA_ROOT)));
    if (extra && command == extra->id)
    {
        return command;
    }
    if (command == EM_SETSEL)
    {
        SendMessageW(edit, EM_SETSEL, 0, -1);
    }
    else if (command)
    {
        SendMessageW(edit, command, 0, 0);
    }
    return 0;
}

} // namespace win32ui
