// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

namespace win32ui
{

// for an object passed as the last CreateWindowExW argument, its window member is null after WM_NCDESTROY
template <class Object, HWND Object::* Window, LRESULT (Object::*Handle)(UINT, WPARAM, LPARAM)>
LRESULT CALLBACK ObjectWindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_NCCREATE)
    {
        auto* created = static_cast<Object*>(reinterpret_cast<const CREATESTRUCTW*>(lparam)->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created));
        created->*Window = window;
    }
    auto* object = reinterpret_cast<Object*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!object)
    {
        return DefWindowProcW(window, message, wparam, lparam);
    }
    const LRESULT result = (object->*Handle)(message, wparam, lparam);
    if (message == WM_NCDESTROY)
    {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        object->*Window = nullptr;
    }
    return result;
}

// call it in place of DefWindowProcW
LRESULT DefMainWindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
// destroys the previous menu, takes over the new one, also when it fails
bool SetMainMenu(HWND window, HMENU menu);
// call it once the controls exist and again after SetThemeMode or SetCustomFont
void RefreshMainWindow(HWND window);
// for the first show, a start minimized or hidden opens the window too
void ShowMainWindow(HWND window, int show_command, bool maximized);

} // namespace win32ui
