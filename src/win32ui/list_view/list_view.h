// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/list_view/sort.h"

#include <windows.h>
#include <commctrl.h>

#include <string>
#include <vector>

namespace win32ui
{

struct ListMatch
{
    int subitem = 0;
    int start = 0;
    int length = 0;
};

struct ListViewHooks
{
    void (*columns_changed)(void* context, HWND list) = nullptr;
    // nullptr leaves the cell to the parent, text outside of buffer has to stay for two more requests
    // draws up to 512 characters, 259 of text in buffer
    const std::wstring* (*cell_text)(void* context, HWND list, int row, int subitem, std::wstring* buffer) = nullptr;
    bool (*row_menu)(void* context, HWND list, int row, POINT screen) = nullptr;
    // posted once for several changes, removed rows dont call it
    void (*selection_changed)(void* context, HWND list) = nullptr;
    // parts to draw in the accent color, one per cell, not in centered columns
    void (*row_matches)(void* context, HWND list, int row, std::vector<ListMatch>* matches) = nullptr;
    void* context = nullptr;
};

struct ListColumn
{
    std::wstring title;
    int width_dip = 100;
    int default_width_dip = 100;
    int format = LVCFMT_LEFT;
    bool visible = true;
    bool available = true;
    bool operator==(const ListColumn&) const = default;
};

bool AttachListView(HWND list, const ListViewHooks* hooks, DWORD extra_styles = 0);
HWND CreateListView(HWND parent, int id, const wchar_t* name, DWORD style, const ListViewHooks* hooks, DWORD extra_styles = 0);
void RefreshListView(HWND list);

void ShowListGridButton(HWND list);
bool IsListGridCommand(HWND list, WPARAM wparam, LPARAM lparam);
void SetListGridChanged(void (*changed)(void* context, bool shown), void* context, bool (*allow)(void* context, HWND list) = nullptr);
void SetAllListGridLines(bool shown);
bool AllListGridLines();
// uses the time of the message being handled, call it only while routing a key
bool ListTypeSearchActive(HWND list);

bool SetListColumns(HWND list, std::vector<ListColumn> columns);
// default widths come back as set, also when the title needs more
std::vector<ListColumn> ListColumns(HWND list);
int FitListColumn(HWND list, int column);
bool ListColumnRect(HWND list, int subitem, RECT* rect);
// posted to the list, columns_changed comes from its handling
UINT ColumnsResizedMessage();

std::wstring SelectedRowsText(HWND list);
std::vector<int> SelectedListItems(HWND list);
void SetListRows(HWND list, const TextRows& rows);
// true after a refill, shown keeps the rows for the next call and for CompareTextRows
bool UpdateListRows(HWND list, TextRows* shown, TextRows rows);

struct ListSelection
{
    std::vector<int> rows;
    int focused = -1;
    int mark = -1;
    bool all = false;
};

ListSelection CaptureListSelection(HWND list);
void ApplyListSelection(HWND list, const ListSelection& selection);
void SelectAllListItems(HWND list);
void InvertListSelection(HWND list);
bool SelectOnlyListRow(HWND list, int row);
int ContextMenuRow(HWND list, LPARAM screen_point, POINT* screen);
void AppendListRowCommands(HMENU menu, HWND list);
bool RunListRowCommand(HWND list, UINT command);
// adds copy and select all, other choices go to the parent as WM_COMMAND
void TrackListMenu(HMENU menu, HWND list, POINT screen);
// F2, double click and enter run edit, delete runs remove, call again after a refill
void SetListCommands(HWND list, int edit, int remove);

bool ListViewItemData(HWND list, int row, LPARAM* data);
bool SelectedListViewData(HWND list, LPARAM* data);
int FindListViewItemByData(HWND list, LPARAM data);

} // namespace win32ui
