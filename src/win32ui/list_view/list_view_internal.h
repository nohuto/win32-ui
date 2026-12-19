// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/list_view/list_view.h"

#include <windows.h>

#include <commctrl.h>

#include <string>

namespace win32ui
{

bool AttachDialogListView(HWND list, const ListViewHooks* hooks, DWORD extra_styles = 0);
ULONGLONG ListAttachmentId(HWND list);
bool DrawDialogListView(NMHDR* header, LRESULT* result);
std::wstring ListCellText(HWND list, int row, int subitem);
int ColumnSubItem(HWND list, int position);
void RecordListSort(HWND list, int subitem, int bits);

}
