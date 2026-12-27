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

// start and length count characters
struct ListMatch
{
    int subitem = 0;
    int start = 0;
    int length = 0;
};

struct ListViewHooks
{
    void (*columns_changed)(void* context, HWND list) = nullptr;
    // also answers LVN_GETDISPINFO before the parent sees it, nullptr leaves the cell to the parent
    // buffer takes text that has to be built, any other text has to stay for two more requests
    // drawn in full up to 512 characters, longer text and text in buffer up to 259
    const std::wstring* (*cell_text)(void* context, HWND list, int row, int subitem, std::wstring* buffer) = nullptr;
    bool (*row_menu)(void* context, HWND list, int row, POINT screen) = nullptr;
    // posted once for all changes of selected and focused rows until then, not when rows are removed
    void (*selection_changed)(void* context, HWND list) = nullptr;
    // adds the parts of the row to draw in the accent color, one per cell, not in centered columns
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
// on the clock of the message being handled, call it while routing a retrieved key
bool ListTypeSearchActive(HWND list);

bool SetListColumns(HWND list, std::vector<ListColumn> columns);
// a default width comes back as the app set it, also when the title needs more
std::vector<ListColumn> ListColumns(HWND list);
int FitListColumn(HWND list, int column);
bool ListColumnRect(HWND list, int subitem, RECT* rect);
// posted to the list before columns_changed, for apps that hold messages back
UINT ColumnsResizedMessage();

std::wstring SelectedRowsText(HWND list);
std::vector<int> SelectedListItems(HWND list);
void SetListRows(HWND list, const TextRows& rows);
// writes only changed cells, false, or refills the list for another number of rows, true
// shown keeps the rows for the next call and for CompareTextRows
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
// adds copy and select all, any other choice goes to the parent as a command
void TrackListMenu(HMENU menu, HWND list, POINT screen);
// F2, double click and enter in a dialog run edit, delete runs remove, their buttons follow the selection, call again after a refill
void SetListCommands(HWND list, int edit, int remove);

bool ListViewItemData(HWND list, int row, LPARAM* data);
bool SelectedListViewData(HWND list, LPARAM* data);
int FindListViewItemByData(HWND list, LPARAM data);

} // namespace win32ui
