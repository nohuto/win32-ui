// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/list_view/list_view.h"

#include <windows.h>

#include <vector>

namespace win32ui
{

enum class TextRole
{
    kNormal,
    kError,
    kDisabled,
};

void ApplyThemeToWindow(HWND window);
void ReapplyTheme(HWND top_level);
void ReapplyFonts(HWND root, HFONT font);
HBRUSH ThemeControlColor(UINT message, HDC hdc, HWND control);
bool ThemeCustomDraw(NMHDR* header, LRESULT* result);
void SetTextRole(HWND label, TextRole role);

// hooks must outlive the list
bool SetupDialogList(HWND list, const ListViewHooks* hooks, DWORD extra_styles = 0, std::vector<ListColumn> columns = {});

} // namespace win32ui
