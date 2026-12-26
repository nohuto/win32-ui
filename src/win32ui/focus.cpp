// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/focus.h"

#include "win32ui/window.h"

#include <commctrl.h>

#include <algorithm>
#include <cwchar>
#include <iterator>

namespace win32ui
{

namespace
{

bool IsComboClass(const wchar_t* name)
{
    return _wcsicmp(name, WC_COMBOBOXW) == 0 || _wcsicmp(name, WC_COMBOBOXEXW) == 0;
}

bool Usable(HWND window, HWND pane)
{
    RECT area = {};
    return pane && IsWindowVisible(pane) && EnabledUpTo(pane, window) && GetClientRect(pane, &area) && !IsRectEmpty(&area);
}

} // namespace

// disabled parent disables its children without changing their own state, top is checked too
bool EnabledUpTo(HWND window, HWND top)
{
    for (HWND current = window; current; current = GetAncestor(current, GA_PARENT))
    {
        if (!IsWindowEnabled(current))
        {
            return false;
        }
        if (current == top)
        {
            break;
        }
    }
    return true;
}

bool IsTextInput(HWND window) noexcept
{
    // truncation preserves the richedit prefix and cannot match the shorter exact names
    wchar_t name[32] = {};
    if (!window || !GetClassNameW(window, name, static_cast<int>(std::size(name))))
    {
        return false;
    }
    if (_wcsicmp(name, WC_EDITW) == 0 || _wcsnicmp(name, L"RichEdit", 8) == 0 || IsComboClass(name))
    {
        return true;
    }
    const HWND parent = GetParent(window);
    if (parent && GetClassNameW(parent, name, static_cast<int>(std::size(name))) && IsComboClass(name))
    {
        return true;
    }
    // superclassed edits select text like an edit, asked only on this thread, a cross-thread send would wait
    return GetWindowThreadProcessId(window, nullptr) == GetCurrentThreadId() && (SendMessageW(window, WM_GETDLGCODE, 0, 0) & DLGC_HASSETSEL) != 0;
}

bool TextInputOwnsKey(const MSG& message) noexcept
{
    if ((message.message != WM_KEYDOWN && message.message != WM_SYSKEYDOWN) || !IsTextInput(GetFocus()))
    {
        return false;
    }
    switch (message.wParam)
    {
    case VK_DELETE:
    case VK_BACK:
    case VK_INSERT:
    case VK_F2:
        return true;
    case VK_UP:
    case VK_DOWN:
        return (GetKeyState(VK_MENU) & 0x8000) == 0;
    case 'A':
    case 'C':
    case 'V':
    case 'X':
    case 'Y':
    case 'Z':
        return (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    default:
        return false;
    }
}

HWND CyclePane(HWND window, std::span<const HWND> panes, bool forward) noexcept
{
    const HWND focus = GetFocus();
    const size_t count = panes.size();
    const auto found = std::ranges::find_if(panes, [window, focus](HWND pane) {
        return Usable(window, pane) && (pane == focus || IsChild(pane, focus));
    });
    // without a focused pane the first step reaches the first or the last one
    const size_t current = found != panes.end() ? static_cast<size_t>(found - panes.begin()) : (forward ? count - 1 : 0);
    // focused pane that is the only usable one comes back to itself
    for (size_t step = 1; step <= count; ++step)
    {
        const size_t index = (forward ? current + step : current + count - step) % count;
        if (Usable(window, panes[index]))
        {
            SendMessageW(window, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS), 0);
            return panes[index];
        }
    }
    return nullptr;
}

HWND ActivationFocus(HWND window, WPARAM wparam, HWND* last) noexcept
{
    if (!window || !last)
    {
        return nullptr;
    }
    if (LOWORD(wparam) == WA_INACTIVE)
    {
        const HWND focus = GetFocus();
        if (IsChild(window, focus))
        {
            // a rename box ends with the focus
            const HWND parent = GetParent(focus);
            *last = ClassIs(parent, WC_LISTVIEWW) || ClassIs(parent, WC_TREEVIEWW) ? parent : focus;
        }
        return nullptr;
    }
    // like DefWindowProc, a minimized window gets no focus
    const HWND remembered = *last;
    return !HIWORD(wparam) && IsChild(window, remembered) && IsWindowVisible(remembered) && EnabledUpTo(remembered, window) ? remembered : nullptr;
}

} // namespace win32ui
