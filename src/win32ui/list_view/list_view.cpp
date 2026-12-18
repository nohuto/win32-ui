// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/list_view/list_view.h"

#include "win32ui/dialog/dialog_layout_internal.h"
#include "win32ui/dialog/message_dialog_internal.h"
#include "win32ui/dialog/tooltip.h"
#include "win32ui/gdi/buffered_paint.h"
#include "win32ui/gdi/gdi_cache.h"
#include "win32ui/gdi/icon_loader.h"
#include "win32ui/list_view/column_model_internal.h"
#include "win32ui/list_view/list_view_internal.h"
#include "win32ui/menu/popup_menu.h"
#include "win32ui/system/strings.h"
#include "win32ui/text/text.h"
#include "win32ui/theme/palette.h"
#include "win32ui/theme/palette_internal.h"
#include "win32ui/typed_text_internal.h"
#include "win32ui/window.h"
#include "win32ui/window_metrics.h"

#include <uxtheme.h>
#include <vsstyle.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

namespace win32ui
{

namespace
{

constexpr UINT_PTR kListSubclassId = 1;
constexpr UINT_PTR kParentSubclassId = 0x4C56;
constexpr int kHeaderTextPadding = 8;
constexpr int kDefaultWidthDip = 100;
// the native column width travels in a signed 16 bit field
constexpr int kMaxColumnWidth = SHRT_MAX;
constexpr int kMenuFitColumn = 1;
constexpr int kMenuFitAll = 2;
constexpr int kMenuReset = 3;
constexpr int kMenuColumnBase = 16;
// above the ids of app row menus
constexpr UINT kMenuCopy = 0x7F00;
constexpr UINT kMenuSelectAll = 0x7F01;
constexpr size_t kMaxCellText = size_t{1} << 20;
constexpr int kGridButtonWidth = 22;
constexpr int kGridGlyphSize = 16;
constexpr int kGridCommand = 1;
constexpr int kTipMaxWidth = 900;
// treat longer text as truncated without measuring it
constexpr size_t kTipMeasureLimit = 512;
constexpr size_t kTipTextLimit = 2000;
constexpr size_t kTipLineLimit = 60;
constexpr int kTipLabelInset = 8;
constexpr int kTipCellInset = 16;

struct ListState
{
    const ListViewHooks* hooks = nullptr;
    bool dialog_keys = false;
    std::vector<ListColumn> columns;
    std::vector<int> shown_dip;
    UINT dpi = 0;
    // scale from the original width to avoid rounding drift on dpi round trips
    struct DpiWidth
    {
        int origin = 0;
        UINT origin_dpi = 0;
        int set = 0;
    };
    std::vector<DpiWidth> dpi_widths;
    ColumnModel model;
    int pins = 0;
    HTHEME header_theme = nullptr;
    TypedText typed;
    HWND grid_button = nullptr;
    UniqueImageList grid_images;
    bool grid_loading = false;
    bool grid_reload = false;
    std::vector<int> grid_edges;
    bool grid_rows = false;
    HWND tip = nullptr;
    std::wstring tip_text;
    int tip_row = -1;
    int tip_column = -1;
    bool resize_posted = false;
    int paint_batches = 0;
    bool paint_skipped = false;
    LONG paint_left = 0;
    int paint_scroll = 0;
};

// lists on all ui threads share this registry
std::atomic_bool g_grid_lines{false};
std::mutex g_lists_lock;
std::vector<HWND> g_lists;
const UINT g_grid_message = RegisterWindowMessageW(L"win32ui.ListGridLines");
const UINT g_copy_message = RegisterWindowMessageW(L"win32ui.ListCopyRows");
int g_grid_icons[2] = {};

struct CopyRequest
{
    HWND list;
    std::optional<std::wstring> text;
};

// the sender owns each request, only the addressed list writes into it, once and while it is registered
std::mutex g_copy_lock;
std::vector<CopyRequest*> g_copy_requests;
void (*g_grid_changed)(void* context, bool shown) = nullptr;
void* g_grid_changed_context = nullptr;

struct AttachedList
{
    HWND list;
    ListState* state;
};

// avoid a window property lookup on every custom draw
thread_local std::vector<AttachedList> t_attached;

struct SubclassedHeader
{
    HWND header;
    WNDPROC next;
    ListState* state;
};

// a direct window procedure avoids a property lookup per column on every paint
thread_local std::vector<SubclassedHeader> t_headers;

LRESULT CALLBACK ListProc(HWND list, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR data);
LRESULT CALLBACK HeaderProc(HWND header, UINT message, WPARAM wparam, LPARAM lparam);
void HookParent(HWND list, const ListState* state);

SubclassedHeader* HeaderEntry(HWND header)
{
    const auto entry = std::ranges::find(t_headers, header, &SubclassedHeader::header);
    return entry == t_headers.end() ? nullptr : &*entry;
}

ListState* StateOf(HWND list)
{
    const auto entry = std::ranges::find(t_attached, list, &AttachedList::list);
    if (entry != t_attached.end())
    {
        return entry->state;
    }
    DWORD_PTR data = 0;
    return list && GetWindowThreadProcessId(list, nullptr) != GetCurrentThreadId() && GetWindowSubclass(list, ListProc, kListSubclassId, &data) ? reinterpret_cast<ListState*>(data) : nullptr;
}

bool Alive(HWND list, const ListState* state)
{
    return state ? StateOf(list) == state : IsWindow(list) != FALSE;
}

// a native call inside a column model operation can destroy the list, the last operation still running deletes the state
bool Unpin(HWND list, ListState* state)
{
    --state->pins;
    if (Alive(list, state))
    {
        return true;
    }
    if (state->pins == 0)
    {
        delete state;
    }
    return false;
}

class PaintBatch
{
  public:
    // negative one covers changes to any column
    PaintBatch(HWND list, int subitem)
        : list_(list)
    {
        RECT column = {};
        const LONG left = subitem >= 0 && ListColumnRect(list, subitem, &column) ? column.left : LONG_MIN;
        // the header read can close the list
        state_ = StateOf(list);
        if (!state_)
        {
            return;
        }
        if (state_->paint_batches++ == 0)
        {
            state_->paint_skipped = false;
            state_->paint_left = left;
            state_->paint_scroll = GetScrollPos(list, SB_HORZ);
        }
        state_->paint_left = std::min(state_->paint_left, left);
    }
    ~PaintBatch()
    {
        if (!state_ || !Alive(list_, state_) || --state_->paint_batches > 0 || !state_->paint_skipped)
        {
            return;
        }
        RECT area = {};
        GetClientRect(list_, &area);
        if (GetScrollPos(list_, SB_HORZ) == state_->paint_scroll)
        {
            area.left = std::max(area.left, state_->paint_left);
        }
        InvalidateRect(list_, &area, TRUE);
    }
    PaintBatch(const PaintBatch&) = delete;
    PaintBatch& operator=(const PaintBatch&) = delete;
    PaintBatch(PaintBatch&&) = delete;
    PaintBatch& operator=(PaintBatch&&) = delete;

  private:
    HWND list_;
    ListState* state_ = nullptr;
};

void HideFocusRectangle(HWND list)
{
    if (!(SendMessageW(list, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS))
    {
        SendMessageW(list, WM_UPDATEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);
    }
}

void ColumnsChanged(HWND list, const ListState* state)
{
    if (state && state->hooks && state->hooks->columns_changed)
    {
        state->hooks->columns_changed(state->hooks->context, list);
    }
}

UINT ColumnsResizedMessage()
{
    static const UINT message = RegisterWindowMessageW(L"win32ui.list_view.columns_resized");
    return message;
}

int ColumnCount(HWND list)
{
    if (const ListState* state = StateOf(list))
    {
        return state->model.Count();
    }
    HWND header = ListView_GetHeader(list);
    return header ? Header_GetItemCount(header) : 0;
}

std::wstring ColumnTitle(HWND list, int subitem)
{
    const ListState* state = StateOf(list);
    const int position = state ? state->model.Position(subitem) : subitem;
    // direct header edits can bypass the model
    return state && position < 0 ? state->model.Title(subitem) : HeaderText(ListView_GetHeader(list), position);
}

// a subclass can close the list during a width query
bool FollowDpi(HWND list, ListState* state)
{
    const UINT dpi = WindowDpi(list);
    if (dpi == state->dpi)
    {
        return true;
    }
    const UINT old_dpi = std::exchange(state->dpi, dpi);
    const int count = old_dpi ? ColumnCount(list) : 0;
    state->dpi_widths.resize(static_cast<size_t>(std::max(count, 0)));
    PaintBatch batch(list, -1);
    for (int column = 0; column < count; ++column)
    {
        const int width = ListView_GetColumnWidth(list, column);
        if (!Alive(list, state))
        {
            return false;
        }
        if (width <= 0)
        {
            continue;
        }
        ListState::DpiWidth& tracked = state->dpi_widths[static_cast<size_t>(column)];
        if (tracked.set != width)
        {
            tracked = {width, old_dpi, 0};
        }
        ListView_SetColumnWidth(list, column, std::clamp(MulDiv(tracked.origin, static_cast<int>(dpi), static_cast<int>(tracked.origin_dpi)), 1, kMaxColumnWidth));
        const int set = ListView_GetColumnWidth(list, column);
        if (!Alive(list, state))
        {
            return false;
        }
        tracked.set = set;
    }
    return true;
}

bool RememberWidths(HWND list, ListState* state)
{
    if (!FollowDpi(list, state))
    {
        return false;
    }
    const int count = ColumnCount(list);
    state->shown_dip.resize(static_cast<size_t>(std::max(count, 0)), kDefaultWidthDip);
    const UINT dpi = WindowDpi(list);
    for (int column = 0; column < count; ++column)
    {
        const int width = ListView_GetColumnWidth(list, column);
        if (!Alive(list, state))
        {
            return false;
        }
        if (width > 0)
        {
            state->shown_dip[static_cast<size_t>(column)] = Unscale(width, dpi);
        }
    }
    return true;
}

void ReleaseHeaderTheme(ListState* state)
{
    if (state && state->header_theme)
    {
        CloseThemeData(state->header_theme);
        state->header_theme = nullptr;
    }
}

COLORREF SurfaceColor(HWND list, COLORREF fallback)
{
    const COLORREF background = ListView_GetBkColor(list);
    return background == CLR_NONE || background == CLR_DEFAULT ? fallback : background;
}

void PaintHeader(HWND header, HDC hdc, ListState* state)
{
    const ThemeColors colors = CurrentThemeColors();
    HBRUSH surface = CachedBrush(SurfaceColor(GetParent(header), colors.panel));
    const UINT dpi = WindowDpi(header);
    RECT client = {};
    GetClientRect(header, &client);
    FillRect(hdc, &client, surface);

    const HFONT font = reinterpret_cast<HFONT>(SendMessageW(header, WM_GETFONT, 0, 0));
    HGDIOBJ old_font = font ? SelectObject(hdc, font) : nullptr;

    if (!state->header_theme)
    {
        state->header_theme = OpenThemeData(header, VSCLASS_HEADER);
    }
    SIZE arrow_size = {0, 0};
    const bool themed_arrow = state->header_theme && IsThemePartDefined(state->header_theme, HP_HEADERSORTARROW, 0);
    if (themed_arrow)
    {
        GetThemePartSize(state->header_theme, hdc, HP_HEADERSORTARROW, HSAS_SORTEDUP, nullptr, TS_TRUE, &arrow_size);
    }
    if (arrow_size.cx <= 0 || arrow_size.cy <= 0)
    {
        arrow_size = {Scale(8, dpi), Scale(8, dpi)};
    }

    POINT cursor = {};
    int hot_item = -1;
    if (GetCursorPos(&cursor) && WindowFromPoint(cursor) == header)
    {
        ScreenToClient(header, &cursor);
        HDHITTESTINFO hit = {};
        hit.pt = cursor;
        hot_item = static_cast<int>(SendMessageW(header, HDM_HITTEST, 0, reinterpret_cast<LPARAM>(&hit)));
    }
    const bool pressed = GetCapture() == header && GetKeyState(VK_LBUTTON) < 0;

    RECT clip = {};
    GetClipBox(hdc, &clip);
    const int count = Header_GetItemCount(header);
    for (int index = 0; index < count; ++index)
    {
        RECT rect = {};
        RECT visible = {};
        if (!Header_GetItemRect(header, index, &rect) || !IntersectRect(&visible, &rect, &clip))
        {
            continue;
        }
        HDITEMW item = {};
        item.mask = HDI_FORMAT;
        Header_GetItem(header, index, &item);
        const std::wstring title = HeaderText(header, index);
        const bool sorted_up = (item.fmt & HDF_SORTUP) != 0;
        const bool sorted_down = (item.fmt & HDF_SORTDOWN) != 0;

        FillRect(hdc, &rect, index == hot_item ? CachedBrush(pressed ? colors.selection : colors.hover) : surface);
        RECT divider = {rect.right - 1, rect.top, rect.right, rect.bottom};
        FillRect(hdc, &divider, CachedBrush(colors.border));

        RECT text_rect = rect;
        InflateRect(&text_rect, -Scale(kHeaderTextPadding, dpi), 0);
        const UINT alignment = (item.fmt & HDF_RIGHT) ? DT_RIGHT : (item.fmt & HDF_CENTER) ? DT_CENTER
                                                                                           : DT_LEFT;
        const UINT format = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX | alignment;
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, colors.text);
        DrawTextW(hdc, title.c_str(), static_cast<int>(title.size()), &text_rect, format);

        if (themed_arrow && (sorted_up || sorted_down))
        {
            RECT arrow_rect = rect;
            arrow_rect.right -= 1;
            arrow_rect.bottom = rect.top + arrow_size.cy;
            DrawThemeBackground(state->header_theme, hdc, HP_HEADERSORTARROW, sorted_up ? HSAS_SORTEDUP : HSAS_SORTEDDOWN, &arrow_rect, nullptr);
        }
        else if (sorted_up || sorted_down)
        {
            const int mid = (rect.left + rect.right - 1) / 2;
            const int near_edge = rect.top + Scale(1, dpi);
            const int far_edge = rect.top + Scale(4, dpi);
            const int base = sorted_up ? far_edge : near_edge;
            const int tip = sorted_up ? near_edge : far_edge;
            const POINT arrow[3] = {{mid - Scale(3, dpi), base}, {mid + Scale(3, dpi), base}, {mid, tip}};
            HGDIOBJ old_pen = SelectObject(hdc, CachedPen(colors.muted_text));
            HGDIOBJ old_brush = SelectObject(hdc, CachedBrush(colors.muted_text));
            Polygon(hdc, arrow, 3);
            SelectObject(hdc, old_brush);
            SelectObject(hdc, old_pen);
        }
    }
    if (old_font)
    {
        SelectObject(hdc, old_font);
    }
}

void ResetListColumns(HWND list)
{
    ListState* state = StateOf(list);
    if (!state || state->columns.empty())
    {
        return;
    }
    std::vector<ListColumn> columns = state->columns;
    for (ListColumn& column : columns)
    {
        column.width_dip = column.default_width_dip;
        column.visible = true;
    }
    SetListColumns(list, columns);
}

void ShowColumnMenu(HWND list, ListState* state, POINT screen)
{
    HWND header = ListView_GetHeader(list);
    const int count = ColumnCount(list);
    if (count <= 0 || !RememberWidths(list, state))
    {
        return;
    }
    // the reads below can close the list and free its state, a closed owner ends the menu at once
    const std::vector<ListColumn> columns = state->columns;
    POINT client = screen;
    ScreenToClient(header, &client);
    HDHITTESTINFO hit = {};
    hit.pt = client;
    int column = ColumnSubItem(list, static_cast<int>(SendMessageW(header, HDM_HITTEST, 0, reinterpret_cast<LPARAM>(&hit))));
    if (column >= 0 && static_cast<size_t>(column) < columns.size() && !columns[static_cast<size_t>(column)].available)
    {
        column = -1;
    }
    HMENU menu = CreatePopupMenu();
    if (!menu)
    {
        return;
    }
    AppendMenuW(menu, MF_STRING | (column >= 0 ? 0 : MF_GRAYED), kMenuFitColumn, Text(L"Size column to fit"));
    AppendMenuW(menu, MF_STRING, kMenuFitAll, Text(L"Size all columns to fit"));
    if (!columns.empty())
    {
        AppendMenuW(menu, MF_STRING, kMenuReset, Text(L"Reset columns"));
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    for (int index = 0; index < count; ++index)
    {
        if (static_cast<size_t>(index) < columns.size() && !columns[static_cast<size_t>(index)].available)
        {
            continue;
        }
        const UINT checked = ListView_GetColumnWidth(list, index) > 0 ? MF_CHECKED : 0;
        const UINT fixed = index == 0 ? MF_GRAYED : 0;
        AppendMenuW(menu, MF_STRING | checked | fixed, static_cast<UINT_PTR>(kMenuColumnBase + index), MenuName(ColumnTitle(list, index)).c_str());
    }
    const int chosen = TrackContextMenu(menu, screen, list);
    // menu loop dispatched messages, list may be gone or columns changed
    if (StateOf(list) != state || ColumnCount(list) != count)
    {
        return;
    }
    if (chosen == kMenuFitColumn && column >= 0)
    {
        FitListColumn(list, column);
    }
    else if (chosen == kMenuFitAll)
    {
        for (int index = 0; index < count; ++index)
        {
            if (ListView_GetColumnWidth(list, index) > 0)
            {
                FitListColumn(list, index);
            }
        }
    }
    else if (chosen == kMenuReset)
    {
        ResetListColumns(list);
    }
    else if (chosen > kMenuColumnBase && chosen < kMenuColumnBase + count)
    {
        const int index = chosen - kMenuColumnBase;
        const int shown_dip = state->shown_dip[static_cast<size_t>(index)];
        const bool shown = ListView_GetColumnWidth(list, index) > 0;
        ListView_SetColumnWidth(list, index, shown ? 0 : std::clamp(Scale(shown_dip, WindowDpi(list)), 1, kMaxColumnWidth));
    }
    else
    {
        return;
    }
    if (StateOf(list) == state && RememberWidths(list, state))
    {
        ColumnsChanged(list, state);
    }
}

void ReadCell(HWND list, const ListState* state, int row, int subitem, std::vector<wchar_t>* buffer, std::wstring* text)
{
    if (state && state->hooks && state->hooks->cell_text)
    {
        if (state->hooks->cell_text(state->hooks->context, list, row, subitem, text))
        {
            return;
        }
        if (!Alive(list, state))
        {
            text->clear();
            return;
        }
    }
    const int position = state && state->model.Local() ? state->model.Position(subitem) : -1;
    // copy on the owner thread before the provider can reuse its buffer
    const bool local_owner_data = (GetWindowLongPtrW(list, GWL_STYLE) & LVS_OWNERDATA) != 0 && GetWindowThreadProcessId(list, nullptr) == GetCurrentThreadId();
    const UINT message = local_owner_data ? LVM_GETITEMW : LVM_GETITEMTEXTW;
    const WPARAM wparam = local_owner_data ? 0 : static_cast<WPARAM>(row);
    buffer->resize(std::max<size_t>(buffer->size(), 256));
    LVITEMW item = {};
    item.mask = LVIF_TEXT;
    item.iItem = row;
    item.iSubItem = position >= 0 ? position : subitem;
    for (;;)
    {
        item.pszText = buffer->data();
        item.cchTextMax = static_cast<int>(buffer->size());
        const LPARAM pointer = reinterpret_cast<LPARAM>(&item);
        const LRESULT sent = position >= 0 ? state->model.Direct(list, message, wparam, pointer) : SendMessageW(list, message, wparam, pointer);
        if (!Alive(list, state))
        {
            text->clear();
            return;
        }
        size_t length = static_cast<size_t>(std::max<LRESULT>(0, sent));
        if (local_owner_data && sent)
        {
            if (item.pszText != buffer->data())
            {
                const wchar_t* own = item.pszText && item.pszText != LPSTR_TEXTCALLBACKW ? item.pszText : L"";
                text->assign(own, wcsnlen(own, kMaxCellText - 1));
                return;
            }
            length = wcsnlen(buffer->data(), buffer->size());
        }
        if (length + 1 < buffer->size() || buffer->size() >= kMaxCellText)
        {
            text->assign(buffer->data(), std::min(length, buffer->size()));
            return;
        }
        buffer->resize(buffer->size() * 2);
    }
}

std::pair<int, int> CellTextWidths(HWND list, int column)
{
    const ListState* state = StateOf(list);
    const int count = ListView_GetItemCount(list);
    const int top = ListView_GetTopIndex(list);
    const int last = top + ListView_GetCountPerPage(list);
    const HFONT font = reinterpret_cast<HFONT>(SendMessageW(list, WM_GETFONT, 0, 0));
    if (!Alive(list, state))
    {
        return {};
    }
    if (state)
    {
        HookParent(list, state);
    }
    HDC dc = GetDC(list);
    const HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
    std::vector<wchar_t> buffer;
    std::wstring text;
    int all = 0;
    int shown = 0;
    for (int row = 0; row < count; ++row)
    {
        ReadCell(list, state, row, column, &buffer, &text);
        if (!Alive(list, state))
        {
            break;
        }
        SIZE size = {};
        GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
        all = std::max(all, static_cast<int>(size.cx));
        if (row >= top && row <= last)
        {
            shown = std::max(shown, static_cast<int>(size.cx));
        }
    }
    if (old)
    {
        SelectObject(dc, old);
    }
    ReleaseDC(list, dc);
    return {all, shown};
}

void SelectOnly(HWND list, int row, bool ensure_visible)
{
    ListView_SetItemState(list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemState(list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    // otherwise shift and arrow keys extend selection from the last clicked row
    ListView_SetSelectionMark(list, row);
    if (ensure_visible)
    {
        ListView_EnsureVisible(list, row, FALSE);
    }
}

bool TypeToSelect(HWND list, ListState* state, wchar_t character)
{
    if (!state->typed.Feed(character))
    {
        return false;
    }
    const int count = ListView_GetItemCount(list);
    if (!Alive(list, state))
    {
        return true;
    }
    if (state->typed.text.empty() || count <= 0)
    {
        return true;
    }
    int match = -1;
    int nearest = -1;
    std::vector<wchar_t> buffer;
    std::wstring text;
    std::wstring nearest_text;
    HookParent(list, state);
    for (int row = 0; row < count && match < 0; ++row)
    {
        ReadCell(list, state, row, 0, &buffer, &text);
        if (!Alive(list, state))
        {
            return true;
        }
        const int order = CompareInsensitive(std::wstring_view(text).substr(0, state->typed.text.size()), state->typed.text);
        if (order == 0)
        {
            match = row;
        }
        else if (order > 0 && (nearest < 0 || CompareInsensitive(text, nearest_text) < 0))
        {
            nearest = row;
            nearest_text = text;
        }
    }
    const int row = match >= 0 ? match : nearest >= 0 ? nearest
                                                      : count - 1;
    SelectOnly(list, row, true);
    return true;
}

void CopySelection(HWND list)
{
    const std::wstring text = SelectedRowsText(list);
    if (text.empty())
    {
        return;
    }
    CopyTextOrShowError(GetAncestor(list, GA_ROOT), text);
}

void ShowRowMenu(HWND list, ListState* state, LPARAM lparam)
{
    POINT screen = {};
    const int row = ContextMenuRow(list, lparam, &screen);
    // selection notification may close the list
    if (StateOf(list) != state)
    {
        return;
    }
    if (state->hooks && state->hooks->row_menu && state->hooks->row_menu(state->hooks->context, list, row, screen))
    {
        return;
    }
    HMENU menu = CreatePopupMenu();
    if (!menu)
    {
        return;
    }
    AppendListRowCommands(menu, list);
    const int chosen = TrackContextMenu(menu, screen, list);
    if (StateOf(list) == state)
    {
        RunListRowCommand(list, static_cast<UINT>(chosen));
    }
}

bool LoadGridIcon(HWND list, ListState* state)
{
    // a nested load during the readback would install a list this call then adopts and frees, so it reruns after the install
    if (state->grid_loading)
    {
        state->grid_reload = true;
        return true;
    }
    const UINT dpi = WindowDpi(list);
    const int id = g_grid_icons[ThemeLightGlyphs() ? 1 : 0];
    UniqueImageList images = CreateIconStrip(Scale(kGridGlyphSize, dpi), 1, [&](int) { return id ? LoadIconResource(id, dpi) : nullptr; });
    if (!images)
    {
        return true;
    }
    HWND button = state->grid_button;
    state->grid_loading = true;
    SendMessageW(button, TB_SETIMAGELIST, 0, reinterpret_cast<LPARAM>(images.get()));
    const bool installed = SendMessageW(button, TB_GETIMAGELIST, 0, 0) == reinterpret_cast<LRESULT>(images.get());
    if (!Alive(list, state))
    {
        return false;
    }
    state->grid_loading = false;
    if (installed)
    {
        state->grid_images = std::move(images);
    }
    if (std::exchange(state->grid_reload, false))
    {
        return LoadGridIcon(list, state);
    }
    return true;
}

void LayoutGridButton(HWND list, const ListState* state)
{
    HWND button = state->grid_button;
    HWND header = ListView_GetHeader(list);
    RECT client = {};
    RECT header_client = {};
    const bool shown = (GetWindowLongPtrW(list, GWL_STYLE) & (WS_VISIBLE | LVS_NOCOLUMNHEADER)) == WS_VISIBLE;
    if (!button || !header || !shown || !GetClientRect(list, &client) || !GetClientRect(header, &header_client))
    {
        if (button)
        {
            ShowWindow(button, SW_HIDE);
        }
        return;
    }
    MapWindowPoints(list, GetParent(button), reinterpret_cast<POINT*>(&client), 2);
    const int width = std::min<int>(client.right - client.left, Scale(kGridButtonWidth, WindowDpi(list)));
    const int height = header_client.bottom;
    if (width <= 0 || height <= 0)
    {
        ShowWindow(button, SW_HIDE);
        return;
    }
    SendMessageW(button, TB_SETBUTTONSIZE, 0, MAKELPARAM(width, height));
    // place just above the list so siblings above it also cover the button
    HWND above = GetWindow(list, GW_HWNDPREV);
    const UINT order = above == button ? SWP_NOZORDER : 0;
    SetWindowPos(button, above && above != button ? above : HWND_TOP, client.right - width, client.top, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW | order);
}

void RefreshGridLines(HWND list, const ListState* state)
{
    if (state && state->grid_button)
    {
        SendMessageW(state->grid_button, TB_CHECKBUTTON, kGridCommand, MAKELPARAM(g_grid_lines ? TRUE : FALSE, 0));
    }
    InvalidateRect(list, nullptr, TRUE);
}

void ApplyGridLines(bool shown)
{
    g_grid_lines = shown;
    std::vector<HWND> lists;
    {
        const std::lock_guard<std::mutex> lock(g_lists_lock);
        lists = g_lists;
    }
    for (HWND list : lists)
    {
        // subclass data of a list on another thread isnt readable here
        if (GetWindowThreadProcessId(list, nullptr) == GetCurrentThreadId())
        {
            RefreshGridLines(list, StateOf(list));
        }
        else
        {
            PostMessageW(list, g_grid_message, 0, 0);
        }
    }
}

LRESULT PaintGridButton(HWND list, const ListState* state, NMTBCUSTOMDRAW* draw)
{
    const ThemeColors colors = CurrentThemeColors();
    switch (draw->nmcd.dwDrawStage)
    {
    case CDDS_PREPAINT:
        FillRect(draw->nmcd.hdc, &draw->nmcd.rc, CachedBrush(SurfaceColor(list, colors.panel)));
        return CDRF_NOTIFYITEMDRAW;
    case CDDS_ITEMPREPAINT:
        {
            int width = 0;
            int height = 0;
            if (state->grid_images && ImageList_GetIconSize(state->grid_images.get(), &width, &height))
            {
                const RECT& rect = draw->nmcd.rc;
                ImageList_Draw(state->grid_images.get(), 0, draw->nmcd.hdc, rect.left + (rect.right - rect.left - width) / 2, rect.top + (rect.bottom - rect.top - height) / 2, ILD_TRANSPARENT);
            }
            return CDRF_SKIPDEFAULT;
        }
    default:
        return CDRF_DODEFAULT;
    }
}

void ReadGridEdges(HWND list, ListState* state)
{
    state->grid_edges.clear();
    HWND header = ListView_GetHeader(list);
    RECT header_rect = {};
    if (!ChildRect(list, header, &header_rect))
    {
        return;
    }
    const int count = Header_GetItemCount(header);
    for (int index = 0; index < count; ++index)
    {
        RECT item = {};
        if (Header_GetItemRect(header, index, &item) && item.right > item.left)
        {
            state->grid_edges.push_back(header_rect.left + item.right - 1);
        }
    }
}

void PaintGrid(HWND list, const ListState* state, HDC hdc, const RECT& area, int first_line_y, int row_height)
{
    if (area.top >= area.bottom)
    {
        return;
    }
    HBRUSH brush = CachedBrush(CurrentThemeColors().border);
    RECT client = {};
    GetClientRect(list, &client);
    for (const int x : state->grid_edges)
    {
        if (x >= client.left && x < client.right)
        {
            const RECT line = {x, area.top, x + 1, area.bottom};
            FillRect(hdc, &line, brush);
        }
    }
    for (int y = first_line_y; row_height > 0 && y < area.bottom; y += row_height)
    {
        if (y >= area.top)
        {
            const RECT line = {client.left, y, client.right, y + 1};
            FillRect(hdc, &line, brush);
        }
    }
}

bool BelowHeader(HWND list, RECT* area)
{
    HWND header = ListView_GetHeader(list);
    RECT header_rect = {};
    if (!header || !GetClientRect(list, area) || !ChildRect(list, header, &header_rect))
    {
        return false;
    }
    area->top = std::max<LONG>(area->top, header_rect.bottom);
    return true;
}

bool ItemBounds(HWND list, const ListState* state, int row, RECT* rect)
{
    *rect = {LVIR_BOUNDS};
    return state->model.Direct(list, LVM_GETITEMRECT, static_cast<WPARAM>(row), reinterpret_cast<LPARAM>(rect)) != FALSE;
}

void PaintGridOnce(HWND list, const ListState* state, HDC hdc)
{
    RECT area = {};
    RECT row = {};
    if (!BelowHeader(list, &area))
    {
        return;
    }
    if (state->model.Direct(list, LVM_GETITEMCOUNT, 0, 0) > 0 && ItemBounds(list, state, static_cast<int>(state->model.Direct(list, LVM_GETTOPINDEX, 0, 0)), &row))
    {
        area.top = row.top;
        PaintGrid(list, state, hdc, area, row.bottom - 1, row.bottom - row.top);
        return;
    }
    PaintGrid(list, state, hdc, area, area.top, 0);
}

void PaintGridTail(HWND list, const ListState* state, HDC hdc)
{
    RECT area = {};
    RECT last = {};
    if (!BelowHeader(list, &area))
    {
        return;
    }
    const int count = static_cast<int>(state->model.Direct(list, LVM_GETITEMCOUNT, 0, 0));
    int row_height = 0;
    if (count > 0 && ItemBounds(list, state, count - 1, &last))
    {
        row_height = last.bottom - last.top;
        area.top = std::max(area.top, last.bottom);
    }
    PaintGrid(list, state, hdc, area, area.top + row_height - 1, row_height);
}

void AddCellTip(HWND list, ListState* state)
{
    state->tip = CreateTooltip(list);
    if (!state->tip)
    {
        return;
    }
    // relaying mouse input avoids another subclass on every list message
    TOOLINFOW info = {};
    info.cbSize = sizeof(info);
    info.uFlags = TTF_IDISHWND;
    info.hwnd = list;
    info.uId = reinterpret_cast<UINT_PTR>(list);
    info.lpszText = LPSTR_TEXTCALLBACKW;
    SendMessageW(state->tip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
    SendMessageW(state->tip, TTM_SETMAXTIPWIDTH, 0, Scale(kTipMaxWidth, WindowDpi(list)));
    ApplyFrame(state->hooks, state->tip);
}

void RelayToTip(HWND list, HWND tip, UINT message, WPARAM wparam, LPARAM lparam)
{
    if ((message < WM_MOUSEFIRST || message > WM_MOUSELAST) && message != WM_NCMOUSEMOVE && message != WM_MOUSELEAVE)
    {
        return;
    }
    const DWORD position = GetMessagePos();
    MSG relayed = {list, message, wparam, lparam, static_cast<DWORD>(GetMessageTime()), {GET_X_LPARAM(position), GET_Y_LPARAM(position)}};
    SendMessageW(tip, TTM_RELAYEVENT, static_cast<WPARAM>(GetMessageExtraInfo()), reinterpret_cast<LPARAM>(&relayed));
}

std::wstring CellTipText(HWND list, const ListState* state)
{
    const int row = state->tip_row;
    const int column = state->tip_column;
    RECT cell = {};
    if (row < 0 || column < 0 || !(column == 0 ? ListView_GetItemRect(list, row, &cell, LVIR_LABEL) : ListView_GetSubItemRect(list, row, column, LVIR_BOUNDS, &cell)) || !Alive(list, state))
    {
        return {};
    }
    std::vector<wchar_t> buffer;
    std::wstring text;
    HookParent(list, state);
    ReadCell(list, state, row, column, &buffer, &text);
    if (!Alive(list, state))
    {
        return {};
    }
    const int available = static_cast<int>(cell.right - cell.left) - Scale(column == 0 ? kTipLabelInset : kTipCellInset, WindowDpi(list));
    if (text.empty() || available <= 0 || (text.size() <= kTipMeasureLimit && ListView_GetStringWidth(list, text.c_str()) <= available))
    {
        return {};
    }
    size_t limit = std::min(text.size(), kTipTextLimit);
    for (size_t index = 0, lines = 0; index < limit; ++index)
    {
        if (text[index] == L'\n' && ++lines == kTipLineLimit)
        {
            limit = index;
        }
    }
    if (limit > 0 && limit < text.size() && IS_HIGH_SURROGATE(text[limit - 1]))
    {
        --limit;
    }
    if (limit < text.size())
    {
        text.resize(limit);
        text += L"...";
    }
    return text;
}

LRESULT CALLBACK HeaderProc(HWND header, UINT message, WPARAM wparam, LPARAM lparam)
{
    const SubclassedHeader* entry = HeaderEntry(header);
    if (!entry)
    {
        return DefWindowProcW(header, message, wparam, lparam);
    }
    // destruction erases the entry before the forwarded call
    const WNDPROC next = entry->next;
    ListState* state = entry->state;
    if ((message == WM_ERASEBKGND || message == WM_PAINT || message == WM_PRINTCLIENT) && ThemeHighContrast())
    {
        return CallWindowProcW(next, header, message, wparam, lparam);
    }
    switch (message)
    {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        PaintBuffered(header);
        return 0;
    case WM_PRINTCLIENT:
        PaintHeader(header, reinterpret_cast<HDC>(wparam), state);
        return 0;
    case WM_CONTEXTMENU:
        {
            POINT screen = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (screen.x == -1 && screen.y == -1)
            {
                RECT rect = {};
                GetWindowRect(header, &rect);
                screen = {rect.left + 12, rect.bottom - 4};
            }
            ShowColumnMenu(GetParent(header), state, screen);
            return 0;
        }
    case WM_THEMECHANGED:
        ReleaseHeaderTheme(state);
        InvalidateRect(header, nullptr, TRUE);
        break;
    case WM_SIZE:
        LayoutGridButton(GetParent(header), state);
        break;
    case WM_NCDESTROY:
        ReleaseHeaderTheme(state);
        std::erase_if(t_headers, [&](const SubclassedHeader& item) { return item.header == header; });
        break;
    default:
        break;
    }
    return CallWindowProcW(next, header, message, wparam, lparam);
}

// grid edges are cached per paint, horizontal scrolling repaints everything
LRESULT ScrollKeepingGrid(HWND list, UINT message, WPARAM wparam, LPARAM lparam)
{
    const int before = GetScrollPos(list, SB_HORZ);
    const LRESULT result = DefSubclassProc(list, message, wparam, lparam);
    if (GetScrollPos(list, SB_HORZ) != before)
    {
        InvalidateRect(list, nullptr, TRUE);
    }
    return result;
}

// translate native positions to logical subitems for notifications
LRESULT CALLBACK ParentProc(HWND parent, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR)
{
    if (message == WM_NOTIFY && lparam)
    {
        auto* header = reinterpret_cast<NMHDR*>(lparam);
        ListState* state = StateOf(header->hwndFrom);
        if (state && state->model.AnyHidden() && !state->model.IsRawNotify(header))
        {
            if (int* field = ColumnModel::NotifySubitem(header))
            {
                const int position = *field;
                *field = state->model.Subitem(position);
                const LRESULT result = DefSubclassProc(parent, message, wparam, lparam);
                *field = position;
                return result;
            }
        }
    }
    else if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(parent, ParentProc, kParentSubclassId);
    }
    return DefSubclassProc(parent, message, wparam, lparam);
}

// list reparented with hidden columns gets it at its next paint
void HookParent(HWND list, const ListState* state)
{
    if (state->model.AnyHidden())
    {
        EnsureSubclass(GetParent(list), ParentProc, kParentSubclassId);
    }
}

LRESULT CALLBACK ListProc(HWND list, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR data)
{
    auto* state = reinterpret_cast<ListState*>(data);
    if (state->model.TakeNative(message, wparam, lparam))
    {
        return DefSubclassProc(list, message, wparam, lparam);
    }
    if (message == g_grid_message && message != 0)
    {
        RefreshGridLines(list, state);
        return 0;
    }
    if (message == g_copy_message && message != 0)
    {
        const auto pending = [list, wparam](const CopyRequest* request) {
            return reinterpret_cast<WPARAM>(request) == wparam && request->list == list && !request->text;
        };
        {
            const std::lock_guard lock(g_copy_lock);
            if (std::ranges::none_of(g_copy_requests, pending))
            {
                return FALSE;
            }
        }
        std::wstring text = SelectedRowsText(list);
        const std::lock_guard lock(g_copy_lock);
        const auto request = std::ranges::find_if(g_copy_requests, pending);
        if (request == g_copy_requests.end())
        {
            return FALSE;
        }
        (*request)->text = std::move(text);
        return TRUE;
    }
    // nested column changes could invalidate references held across native calls
    if (state->pins > 0 && (message == LVM_INSERTCOLUMNW || message == LVM_DELETECOLUMN || message == LVM_SETCOLUMNWIDTH || message == LVM_SETCOLUMNW || message == LVM_SETCOLUMNORDERARRAY))
    {
        return message == LVM_INSERTCOLUMNW ? -1 : FALSE;
    }
    ++state->pins;
    if (state->tip && (message == LVM_SETITEMCOUNT || message == LVM_DELETEALLITEMS || message == LVM_DELETEITEM))
    {
        SendMessageW(state->tip, TTM_POP, 0, 0);
    }
    LRESULT translated = 0;
    const bool handled = state->model.Translate(list, message, wparam, lparam, &translated);
    if (!Unpin(list, state))
    {
        return translated;
    }
    if (handled)
    {
        HookParent(list, state);
        return translated;
    }
    if (state->resize_posted && message == ColumnsResizedMessage())
    {
        state->resize_posted = false;
        ++state->pins;
        const bool saved = !state->shown_dip.empty() && state->shown_dip.size() == static_cast<size_t>(state->model.Count());
        const int width_dip = saved ? state->shown_dip.front() : kDefaultWidthDip;
        state->model.Reconcile(list, Scale(width_dip, WindowDpi(list)));
        if (!Unpin(list, state))
        {
            return 0;
        }
        HookParent(list, state);
        if (RememberWidths(list, state))
        {
            ColumnsChanged(list, state);
        }
        return 0;
    }
    if (message == WM_PAINT)
    {
        // region stays invalid, the batch invalidates what it moved and the next paint covers both
        if (state->paint_batches > 0)
        {
            state->paint_skipped = true;
            return 0;
        }
        HookParent(list, state);
    }
    if (state->tip)
    {
        RelayToTip(list, state->tip, message, wparam, lparam);
    }
    switch (message)
    {
    case WM_COMMAND:
        if (state->grid_button && reinterpret_cast<HWND>(lparam) == state->grid_button && LOWORD(wparam) == kGridCommand)
        {
            const bool shown = SendMessageW(state->grid_button, TB_ISBUTTONCHECKED, kGridCommand, 0) != 0;
            ApplyGridLines(shown);
            if (g_grid_changed)
            {
                g_grid_changed(g_grid_changed_context, shown);
            }
            return 0;
        }
        break;
    case WM_NOTIFY:
        {
            const auto* header = reinterpret_cast<const NMHDR*>(lparam);
            if (state->grid_button && header->hwndFrom == state->grid_button && header->code == NM_CUSTOMDRAW)
            {
                return PaintGridButton(list, state, reinterpret_cast<NMTBCUSTOMDRAW*>(lparam));
            }
            if (state->tip && header->hwndFrom == state->tip && header->code == TTN_GETDISPINFOW)
            {
                std::wstring text = CellTipText(list, state);
                if (!Alive(list, state))
                {
                    return 0;
                }
                state->tip_text = std::move(text);
                reinterpret_cast<NMTTDISPINFOW*>(lparam)->lpszText = state->tip_text.data();
                return 0;
            }
            if (state->tip && header->hwndFrom == state->tip && header->code == TTN_SHOW)
            {
                PlaceTipNearCursor(state->tip, WindowDpi(list));
                return TRUE;
            }
            if (header->hwndFrom != ListView_GetHeader(list))
            {
                break;
            }
            // column width or order changes move grid lines in rows the list doesnt repaint
            if (g_grid_lines && header->code == HDN_ITEMCHANGEDW)
            {
                InvalidateRect(list, nullptr, FALSE);
            }
            if (header->code == HDN_BEGINTRACKW || header->code == HDN_DIVIDERDBLCLICKW)
            {
                const int column = state->model.Subitem(reinterpret_cast<const NMHEADERW*>(lparam)->iItem);
                // dragging an unavailable column divider would reveal the column
                if (column >= 0 && static_cast<size_t>(column) < state->columns.size() && !state->columns[static_cast<size_t>(column)].available)
                {
                    return TRUE;
                }
                if (header->code == HDN_DIVIDERDBLCLICKW)
                {
                    // replace native fitting, which measures only visible rows in owner data lists
                    FitListColumn(list, column);
                    if (!Alive(list, state))
                    {
                        return 0;
                    }
                }
            }
            // the header applies the width after the end of drag notification
            if ((header->code == HDN_ENDTRACKW || header->code == HDN_DIVIDERDBLCLICKW) && !state->resize_posted)
            {
                state->resize_posted = PostMessageW(list, ColumnsResizedMessage(), 0, 0) != FALSE;
            }
            if (header->code == HDN_DIVIDERDBLCLICKW)
            {
                return 0;
            }
            break;
        }
    case WM_MOUSEMOVE:
        if (state->tip)
        {
            LVHITTESTINFO hit = {};
            hit.pt = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            const int row = static_cast<int>(state->model.Direct(list, LVM_SUBITEMHITTEST, 0, reinterpret_cast<LPARAM>(&hit)));
            const int column = row >= 0 ? state->model.Subitem(hit.iSubItem) : -1;
            if (row != state->tip_row || column != state->tip_column)
            {
                state->tip_row = row;
                state->tip_column = column;
                SendMessageW(state->tip, TTM_POP, 0, 0);
            }
        }
        break;
    case WM_HSCROLL:
    case WM_VSCROLL:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case LVM_SCROLL:
    case LVM_ENSUREVISIBLE:
        if (state->tip)
        {
            SendMessageW(state->tip, TTM_POP, 0, 0);
        }
        if (g_grid_lines)
        {
            return ScrollKeepingGrid(list, message, wparam, lparam);
        }
        break;
    case WM_WINDOWPOSCHANGED:
        if (state->grid_button)
        {
            const LRESULT result = DefSubclassProc(list, message, wparam, lparam);
            if (Alive(list, state))
            {
                LayoutGridButton(list, state);
            }
            return result;
        }
        break;
    // the vista target hides the dpi notification sent before the parent resizes
    case 0x02E2:
        RememberWidths(list, state);
        break;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        HideFocusRectangle(list);
        break;
    case WM_UPDATEUISTATE:
        {
            const LRESULT result = DefSubclassProc(list, message, wparam, lparam);
            // requests to hide focus cues come back here and can recurse
            if (LOWORD(wparam) != UIS_SET)
            {
                HideFocusRectangle(list);
            }
            return result;
        }
    case WM_KEYDOWN:
        if (wparam == VK_SPACE && state->typed.Alive() && GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_MENU) >= 0)
        {
            return 0;
        }
        if (state->dialog_keys && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_SHIFT) >= 0 && GetKeyState(VK_MENU) >= 0 && (wparam == 'C' || wparam == 'A'))
        {
            RunListRowCommand(list, wparam == 'C' ? kMenuCopy : kMenuSelectAll);
            return 0;
        }
        if (g_grid_lines)
        {
            return ScrollKeepingGrid(list, message, wparam, lparam);
        }
        break;
    case WM_CHAR:
        // keep shortcut characters out of incremental search
        if (state->dialog_keys && (wparam == 0x03 || wparam == 0x01))
        {
            return 0;
        }
        // native search delegates matching for owner data lists
        if (TypeToSelect(list, state, static_cast<wchar_t>(wparam)))
        {
            return 0;
        }
        break;
    case WM_RBUTTONDOWN:
        if (state->dialog_keys)
        {
            LVHITTESTINFO hit = {};
            hit.pt = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (ListView_HitTest(list, &hit) < 0)
            {
                SetFocus(list);
                return 0;
            }
        }
        break;
    case WM_CONTEXTMENU:
        if (state->dialog_keys && reinterpret_cast<HWND>(wparam) == list)
        {
            ShowRowMenu(list, state, lparam);
            return 0;
        }
        break;
    case LVM_DELETEITEM:
    case LVM_DELETEALLITEMS:
        {
            const UINT id = message == LVM_DELETEITEM ? static_cast<UINT>(state->model.Direct(list, LVM_MAPINDEXTOID, wparam, 0)) : 0;
            // a rejected delete keeps the row, and the saved cells are its only copy
            const LRESULT deleted = DefSubclassProc(list, message, wparam, lparam);
            if (deleted && Alive(list, state))
            {
                state->model.ForgetCells(message, id);
            }
            return deleted;
        }
    case WM_NCDESTROY:
        // sibling button and top level tooltip would otherwise outlive the list
        if (state->grid_button && IsWindow(state->grid_button))
        {
            DestroyWindow(state->grid_button);
        }
        state->grid_images.reset();
        if (state->tip && IsWindow(state->tip))
        {
            DestroyWindow(state->tip);
        }
        {
            const std::lock_guard<std::mutex> lock(g_lists_lock);
            std::erase(g_lists, list);
        }
        std::erase_if(t_attached, [&](const AttachedList& entry) { return entry.list == list; });
        RemoveWindowSubclass(list, ListProc, kListSubclassId);
        if (state->pins == 0)
        {
            delete state;
        }
        break;
    default:
        break;
    }
    return DefSubclassProc(list, message, wparam, lparam);
}

bool Attach(HWND list, const ListViewHooks* hooks, DWORD extra_styles, bool dialog_keys)
{
    if (!list)
    {
        return false;
    }
    const DWORD mask = LVS_EX_INFOTIP | LVS_EX_LABELTIP | LVS_EX_GRIDLINES | LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_BORDERSELECT | LVS_EX_TRACKSELECT |
                       LVS_EX_ONECLICKACTIVATE | LVS_EX_TWOCLICKACTIVATE | LVS_EX_UNDERLINEHOT;
    // native label tips and grid lines would duplicate custom drawing
    extra_styles &= ~static_cast<DWORD>(LVS_EX_LABELTIP | LVS_EX_INFOTIP | LVS_EX_GRIDLINES);
    ListView_SetExtendedListViewStyleEx(list, mask | extra_styles, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | extra_styles);
    if (hooks && hooks->frame)
    {
        AttachThemedBorder(list);
    }
    ListState* state = StateOf(list);
    if (!state)
    {
        auto created = std::make_unique<ListState>();
        created->dpi = WindowDpi(list);
        if (!SetWindowSubclass(list, ListProc, kListSubclassId, reinterpret_cast<DWORD_PTR>(created.get())))
        {
            return false;
        }
        state = created.release();
        {
            const std::lock_guard<std::mutex> lock(g_lists_lock);
            g_lists.push_back(list);
        }
        t_attached.push_back({list, state});
    }
    state->hooks = hooks;
    state->dialog_keys = state->dialog_keys || dialog_keys;
    ++state->pins;
    state->model.Load(list);
    if (!Unpin(list, state))
    {
        return false;
    }
    HWND header = ListView_GetHeader(list);
    if (header && !HeaderEntry(header))
    {
        t_headers.push_back({header, reinterpret_cast<WNDPROC>(GetWindowLongPtrW(header, GWLP_WNDPROC)), state});
        if (!SetWindowLongPtrW(header, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(HeaderProc)))
        {
            t_headers.pop_back();
        }
    }
    HideFocusRectangle(list);
    if (!Alive(list, state) || !RememberWidths(list, state))
    {
        return false;
    }
    if (!state->tip)
    {
        AddCellTip(list, state);
    }
    return true;
}

}

int ColumnSubItem(HWND list, int position)
{
    const ListState* state = StateOf(list);
    return state ? state->model.Subitem(position) : position;
}

void RecordListSort(HWND list, int subitem, int bits)
{
    if (ListState* state = StateOf(list))
    {
        state->model.RecordSort(subitem, bits);
    }
}

bool AttachListView(HWND list, const ListViewHooks* hooks, DWORD extra_styles)
{
    return Attach(list, hooks, extra_styles, false);
}

bool AttachDialogListView(HWND list, const ListViewHooks* hooks, DWORD extra_styles)
{
    return Attach(list, hooks, extra_styles, true);
}

void RefreshListView(HWND list)
{
    ListState* state = StateOf(list);
    ReleaseHeaderTheme(state);
    if (state)
    {
        HookParent(list, state);
        if (!RememberWidths(list, state))
        {
            return;
        }
    }
    if (HWND header = list ? ListView_GetHeader(list) : nullptr)
    {
        InvalidateRect(header, nullptr, TRUE);
    }
    // the header query, frame hooks and grid layout can close the list and free its state
    if (state && !Alive(list, state))
    {
        return;
    }
    if (state && state->grid_button)
    {
        ApplyFrame(state->hooks, state->grid_button);
        if (!Alive(list, state) || !LoadGridIcon(list, state))
        {
            return;
        }
        LayoutGridButton(list, state);
        if (!Alive(list, state))
        {
            return;
        }
        InvalidateRect(state->grid_button, nullptr, TRUE);
    }
    if (state && state->tip)
    {
        HWND tip = state->tip;
        ApplyFrame(state->hooks, tip);
        SendMessageW(tip, TTM_SETMAXTIPWIDTH, 0, Scale(kTipMaxWidth, WindowDpi(list)));
    }
    InvalidateRect(list, nullptr, TRUE);
}

void ShowListGridButton(HWND list)
{
    ListState* state = StateOf(list);
    if (!state || state->grid_button || !GetParent(list))
    {
        return;
    }
    // an empty string terminates the toolbar string list
    std::wstring label = Text(L"Grid Lines");
    HWND button = CreateWindowExW(0, TOOLBARCLASSNAMEW, label.c_str(), WS_CHILD | WS_CLIPSIBLINGS | TBSTYLE_FLAT | TBSTYLE_TOOLTIPS | CCS_NODIVIDER | CCS_NOPARENTALIGN | CCS_NORESIZE, 0, 0, 0, 0, GetParent(list), nullptr, nullptr, nullptr);
    if (!button)
    {
        return;
    }
    label.push_back(L'\0');
    SendMessageW(button, TB_SETPARENT, reinterpret_cast<WPARAM>(list), 0);
    SendMessageW(button, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    // keep label as accessible name and tooltip without drawing it
    SendMessageW(button, TB_SETMAXTEXTROWS, 0, 0);
    SendMessageW(button, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_DOUBLEBUFFER);
    TBBUTTON item = {};
    item.idCommand = kGridCommand;
    item.fsState = static_cast<BYTE>(TBSTATE_ENABLED | (g_grid_lines ? TBSTATE_CHECKED : 0));
    item.fsStyle = BTNS_CHECK;
    item.iString = SendMessageW(button, TB_ADDSTRINGW, 0, reinterpret_cast<LPARAM>(label.c_str()));
    SendMessageW(button, TB_ADDBUTTONSW, 1, reinterpret_cast<LPARAM>(&item));
    state->grid_button = button;
    // list would paint over the overlapping sibling
    SetWindowLongPtrW(list, GWL_STYLE, GetWindowLongPtrW(list, GWL_STYLE) | WS_CLIPSIBLINGS);
    if (!Alive(list, state) || !LoadGridIcon(list, state))
    {
        return;
    }
    ApplyFrame(state->hooks, button);
    LayoutGridButton(list, state);
}

void SetListGridIcons(int dark_icon, int light_icon)
{
    g_grid_icons[0] = dark_icon;
    g_grid_icons[1] = light_icon;
}

void SetListGridChanged(void (*changed)(void* context, bool shown), void* context)
{
    g_grid_changed = changed;
    g_grid_changed_context = context;
}

void SetAllListGridLines(bool shown)
{
    if (g_grid_lines != shown)
    {
        ApplyGridLines(shown);
    }
}

bool AllListGridLines()
{
    return g_grid_lines;
}

LRESULT DrawListGrid(HWND list, NMLVCUSTOMDRAW* draw, LRESULT result)
{
    ListState* state = StateOf(list);
    if (!state || !g_grid_lines || !draw)
    {
        return result;
    }
    // group view sends each group header through the list stages too, the grid follows the rows
    if (state->grid_rows && draw->dwItemType == LVCDI_GROUP)
    {
        return result;
    }
    switch (draw->nmcd.dwDrawStage)
    {
    case CDDS_PREPAINT:
        ReadGridEdges(list, state);
        state->grid_rows = state->model.Direct(list, LVM_ISGROUPVIEWENABLED, 0, 0) != 0;
        return result | CDRF_NOTIFYPOSTPAINT | (state->grid_rows ? CDRF_NOTIFYITEMDRAW : 0);
    case CDDS_ITEMPREPAINT:
        return state->grid_rows && draw->dwItemType == LVCDI_ITEM ? result | CDRF_NOTIFYPOSTPAINT : result;
    case CDDS_ITEMPOSTPAINT:
        {
            RECT row = {};
            if (state->grid_rows && draw->dwItemType == LVCDI_ITEM && ItemBounds(list, state, static_cast<int>(draw->nmcd.dwItemSpec), &row))
            {
                PaintGrid(list, state, draw->nmcd.hdc, row, row.bottom - 1, row.bottom - row.top);
            }
            return result;
        }
    case CDDS_POSTPAINT:
        if (state->grid_rows)
        {
            PaintGridTail(list, state, draw->nmcd.hdc);
        }
        else
        {
            PaintGridOnce(list, state, draw->nmcd.hdc);
        }
        return result;
    default:
        return result;
    }
}

bool DrawDialogListView(NMHDR* header, LRESULT* result)
{
    const ListState* state = header && header->code == NM_CUSTOMDRAW ? StateOf(header->hwndFrom) : nullptr;
    if (!state || !state->dialog_keys)
    {
        return false;
    }
    auto* draw = reinterpret_cast<NMLVCUSTOMDRAW*>(header);
    const ThemeColors colors = CurrentThemeColors();
    LRESULT rows = CDRF_DODEFAULT;
    if (draw->nmcd.dwDrawStage == CDDS_PREPAINT)
    {
        rows = CDRF_NOTIFYITEMDRAW;
    }
    else if (draw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT && !ThemeHighContrast())
    {
        draw->nmcd.uItemState &= ~(CDIS_FOCUS | CDIS_HOT);
        if (!(draw->nmcd.uItemState & CDIS_SELECTED))
        {
            draw->clrText = colors.text;
            draw->clrTextBk = SurfaceColor(header->hwndFrom, colors.panel);
        }
    }
    *result = DrawListGrid(header->hwndFrom, draw, rows);
    return true;
}

bool ListTypeSearchActive(HWND list)
{
    const ListState* state = StateOf(list);
    return state && state->typed.Alive();
}

void SetListColumns(HWND list, const std::vector<ListColumn>& columns)
{
    if (!list)
    {
        return;
    }
    const UINT dpi = WindowDpi(list);
    const int existing = ColumnCount(list);
    HWND header = ListView_GetHeader(list);
    PaintBatch batch(list, -1);
    // a column send can close the list and free its state
    const auto position = [list](int subitem) {
        const ListState* state = StateOf(list);
        return state ? state->model.Position(subitem) : subitem;
    };
    for (size_t index = 0; index < columns.size(); ++index)
    {
        const ListColumn& column = columns[index];
        LVCOLUMNW item = {};
        item.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
        item.pszText = const_cast<wchar_t*>(column.title.c_str());
        item.fmt = column.format;
        // first column holds the item text and state
        const bool shown = index == 0 || (column.visible && column.available);
        item.cx = shown ? Scale(column.width_dip > 0 || index != 0 ? column.width_dip : column.default_width_dip, dpi) : 0;
        item.iSubItem = static_cast<int>(index);
        if (static_cast<int>(index) < existing)
        {
            // format changes clear the sort arrow, restore it from app sort state
            HDITEMW sort = {};
            sort.mask = HDI_FORMAT;
            const int before = position(static_cast<int>(index));
            const int arrow = header && before >= 0 && Header_GetItem(header, before, &sort) ? sort.fmt & (HDF_SORTUP | HDF_SORTDOWN) : 0;
            ListView_SetColumn(list, static_cast<int>(index), &item);
            const int after = position(static_cast<int>(index));
            if (arrow && after >= 0 && Header_GetItem(header, after, &sort) && !(sort.fmt & arrow))
            {
                sort.fmt |= arrow;
                Header_SetItem(header, after, &sort);
            }
        }
        else
        {
            ListView_InsertColumn(list, static_cast<int>(index), &item);
        }
    }
    for (int index = existing - 1; index >= static_cast<int>(columns.size()); --index)
    {
        ListView_DeleteColumn(list, index);
    }
    if (ListState* state = StateOf(list))
    {
        state->dpi = dpi;
        state->dpi_widths.clear();
        state->columns = columns;
        if (!state->columns.empty())
        {
            state->columns[0].visible = true;
            state->columns[0].available = true;
        }
        state->shown_dip.assign(columns.size(), kDefaultWidthDip);
        for (size_t index = 0; index < columns.size(); ++index)
        {
            state->shown_dip[index] = columns[index].width_dip > 0 ? columns[index].width_dip : columns[index].default_width_dip;
        }
    }
}

bool ListColumnRect(HWND list, int subitem, RECT* rect)
{
    const ListState* state = StateOf(list);
    const int position = state ? state->model.Position(subitem) : subitem;
    HWND header = list ? ListView_GetHeader(list) : nullptr;
    if (!rect || position < 0 || !header || !Header_GetItemRect(header, position, rect))
    {
        return false;
    }
    MapWindowPoints(header, list, reinterpret_cast<POINT*>(rect), 2);
    return true;
}

std::vector<ListColumn> ListColumns(HWND list)
{
    ListState* state = StateOf(list);
    const int count = ColumnCount(list);
    std::vector<ListColumn> columns = state ? state->columns : std::vector<ListColumn>();
    columns.resize(static_cast<size_t>(std::max(count, 0)));
    if (state && !RememberWidths(list, state))
    {
        return {};
    }
    const UINT dpi = WindowDpi(list);
    for (int index = 0; index < count; ++index)
    {
        ListColumn& column = columns[static_cast<size_t>(index)];
        const int width = ListView_GetColumnWidth(list, index);
        if (!Alive(list, state))
        {
            return {};
        }
        if (column.title.empty())
        {
            column.title = ColumnTitle(list, index);
        }
        column.visible = width > 0;
        column.width_dip = width > 0 ? Unscale(width, dpi) : state ? state->shown_dip[static_cast<size_t>(index)]
                                                                   : column.width_dip;
    }
    return columns;
}

int FitListColumn(HWND list, int column)
{
    if (const ListState* state = StateOf(list); state && column >= 0 && static_cast<size_t>(column) < state->columns.size() && !state->columns[static_cast<size_t>(column)].available)
    {
        return ListView_GetColumnWidth(list, column);
    }
    const std::wstring title = ColumnTitle(list, column);
    // native fit and the final width would each paint the columns right of this one
    PaintBatch batch(list, column);
    ListView_SetColumnWidth(list, column, LVSCW_AUTOSIZE);
    int width = ListView_GetColumnWidth(list, column);
    if (GetWindowLongPtrW(list, GWL_STYLE) & LVS_OWNERDATA)
    {
        const auto [all, shown] = CellTextWidths(list, column);
        width = std::max(width, width - shown + all);
    }
    width = std::max(width, ListView_GetStringWidth(list, title.c_str()) + Scale(16, WindowDpi(list)));
    width = std::min(width, kMaxColumnWidth);
    ListView_SetColumnWidth(list, column, width);
    return ListView_GetColumnWidth(list, column);
}

std::wstring ListCellText(HWND list, int row, int subitem)
{
    const ListState* state = StateOf(list);
    if (state)
    {
        HookParent(list, state);
    }
    std::vector<wchar_t> buffer;
    std::wstring text;
    ReadCell(list, state, row, subitem, &buffer, &text);
    return text;
}

std::wstring SelectedRowsText(HWND list)
{
    DWORD process = 0;
    const bool local = list && GetWindowThreadProcessId(list, &process) == GetCurrentThreadId();
    if (process != GetCurrentProcessId())
    {
        return {};
    }
    if (!local && g_copy_message)
    {
        // hooks and the column model belong to the list thread
        CopyRequest request{list};
        {
            const std::lock_guard lock(g_copy_lock);
            g_copy_requests.push_back(&request);
        }
        SendMessageW(list, g_copy_message, reinterpret_cast<WPARAM>(&request), 0);
        const std::lock_guard lock(g_copy_lock);
        std::erase(g_copy_requests, &request);
        if (request.text)
        {
            return std::move(*request.text);
        }
    }
    // the state of another thread can be freed between messages
    const int count = local ? ColumnCount(list) : Header_GetItemCount(ListView_GetHeader(list));
    std::vector<int> order(static_cast<size_t>(std::max(count, 0)));
    if (count <= 0 || !ListView_GetColumnOrderArray(list, count, order.data()))
    {
        return {};
    }
    std::erase_if(order, [list](int column) { return ListView_GetColumnWidth(list, column) <= 0; });
    const ListState* state = local ? StateOf(list) : nullptr;
    if (state)
    {
        HookParent(list, state);
    }
    const auto next = [&](int row) {
        row = static_cast<int>(state ? state->model.Direct(list, LVM_GETNEXTITEM, static_cast<WPARAM>(row), MAKELPARAM(LVNI_SELECTED, 0)) : ListView_GetNextItem(list, row, LVNI_SELECTED));
        return Alive(list, state) ? row : -1;
    };
    std::vector<wchar_t> buffer;
    std::wstring text;
    std::wstring cell;
    bool first = true;
    for (int row = order.empty() ? -1 : next(-1); row >= 0; row = next(row))
    {
        text.append(first ? L"" : L"\r\n");
        first = false;
        for (size_t index = 0; index < order.size(); ++index)
        {
            ReadCell(list, state, row, order[index], &buffer, &cell);
            if (!Alive(list, state))
            {
                return text;
            }
            std::replace_if(cell.begin(), cell.end(), [](wchar_t character) { return character == L'\t' || character == L'\r' || character == L'\n'; }, L' ');
            text.append(index ? L"\t" : L"").append(cell);
        }
    }
    return text;
}

std::vector<int> SelectedListItems(HWND list)
{
    std::vector<int> rows;
    const ListState* state = list && GetWindowThreadProcessId(list, nullptr) == GetCurrentThreadId() ? StateOf(list) : nullptr;
    // a read can close the list and free its state
    const auto send = [&](UINT message, WPARAM wparam, LPARAM lparam) {
        if (!Alive(list, state))
        {
            return 0;
        }
        return static_cast<int>(state ? state->model.Direct(list, message, wparam, lparam) : SendMessageW(list, message, wparam, lparam));
    };
    const int count = list ? send(LVM_GETITEMCOUNT, 0, 0) : 0;
    if (count <= 0)
    {
        return rows;
    }
    rows.reserve(static_cast<size_t>(std::clamp(send(LVM_GETSELECTEDCOUNT, 0, 0), 0, count)));
    for (int row = -1; static_cast<int>(rows.size()) < count;)
    {
        const int next = send(LVM_GETNEXTITEM, static_cast<WPARAM>(row), MAKELPARAM(LVNI_SELECTED, 0));
        if (next <= row || !Alive(list, state))
        {
            break;
        }
        rows.push_back(next);
        row = next;
    }
    return rows;
}

void SetListRows(HWND list, const TextRows& rows)
{
    if (!list || rows.size() > static_cast<size_t>(INT_MAX))
    {
        return;
    }
    ListView_DeleteAllItems(list);
    ListView_SetItemCount(list, static_cast<int>(rows.size()));
    for (size_t row = 0; row < rows.size(); ++row)
    {
        LVITEMW item = {};
        item.mask = LVIF_TEXT | LVIF_PARAM;
        item.iItem = static_cast<int>(row);
        item.lParam = static_cast<LPARAM>(row);
        item.pszText = const_cast<wchar_t*>(rows[row].empty() ? L"" : rows[row][0].c_str());
        const int index = ListView_InsertItem(list, &item);
        for (size_t column = 1; index >= 0 && column < std::min<size_t>(rows[row].size(), INT_MAX); ++column)
        {
            ListView_SetItemText(list, index, static_cast<int>(column), const_cast<wchar_t*>(rows[row][column].c_str()));
        }
    }
}

void DrawCellTextMatch(HDC dc, const RECT& rect, std::wstring_view text, int start, int length, COLORREF color)
{
    constexpr int kMaxChars = 512;
    const int total = static_cast<int>(std::min<size_t>(text.size(), kMaxChars));
    if (start < 0 || length <= 0 || start >= total)
    {
        return;
    }
    length = std::min(length, total - start);
    const int available = rect.right - rect.left;
    SIZE full = {};
    if (available <= 0 || !GetTextExtentPoint32W(dc, text.data(), total, &full))
    {
        return;
    }
    // the list draws a cut cell with an ellipsis, the match stays in the space before it
    int visible = total;
    if (full.cx > available)
    {
        SIZE ellipsis = {};
        SIZE fitted = {};
        if (!GetTextExtentPoint32W(dc, L"...", 3, &ellipsis) || ellipsis.cx >= available || !GetTextExtentExPointW(dc, text.data(), total, available - ellipsis.cx, &visible, nullptr, &fitted))
        {
            return;
        }
    }
    if (start >= visible)
    {
        return;
    }
    length = std::min(length, visible - start);
    SIZE prefix = {};
    TEXTMETRICW metrics = {};
    if (!GetTextExtentPoint32W(dc, text.data(), start, &prefix) || !GetTextMetricsW(dc, &metrics))
    {
        return;
    }
    const int y = rect.top + (rect.bottom - rect.top - metrics.tmHeight) / 2;
    const int old_mode = SetBkMode(dc, TRANSPARENT);
    const COLORREF old_color = SetTextColor(dc, color);
    ExtTextOutW(dc, rect.left + prefix.cx, y, ETO_CLIPPED, &rect, text.data() + start, static_cast<UINT>(length), nullptr);
    SetTextColor(dc, old_color);
    SetBkMode(dc, old_mode);
}

ListSelection CaptureListSelection(HWND list)
{
    ListSelection selection;
    const int count = list ? ListView_GetItemCount(list) : 0;
    if (count <= 0)
    {
        return selection;
    }
    selection.all = static_cast<int>(ListView_GetSelectedCount(list)) == count;
    if (!selection.all)
    {
        selection.rows = SelectedListItems(list);
    }
    selection.focused = ListView_GetNextItem(list, -1, LVNI_FOCUSED);
    selection.mark = ListView_GetSelectionMark(list);
    return selection;
}

void ApplyListSelection(HWND list, const ListSelection& selection)
{
    if (!list)
    {
        return;
    }
    const int count = ListView_GetItemCount(list);
    const auto in_range = [count](int row) { return row >= 0 && row < count; };
    bool all = count > 0 && selection.all;
    if (!all && count > 0 && selection.rows.size() >= static_cast<size_t>(count))
    {
        std::vector<bool> seen(static_cast<size_t>(count));
        for (const int row : selection.rows)
        {
            if (in_range(row))
            {
                seen[static_cast<size_t>(row)] = true;
            }
        }
        all = std::find(seen.begin(), seen.end(), false) == seen.end();
    }
    // a redraw scope could enable painting that the caller disabled
    ListView_SetItemState(list, -1, all ? LVIS_SELECTED : 0, LVIS_SELECTED | LVIS_FOCUSED);
    for (size_t index = 0; !all && index < selection.rows.size(); ++index)
    {
        if (in_range(selection.rows[index]))
        {
            ListView_SetItemState(list, selection.rows[index], LVIS_SELECTED, LVIS_SELECTED);
        }
    }
    if (in_range(selection.focused))
    {
        ListView_SetItemState(list, selection.focused, LVIS_FOCUSED, LVIS_FOCUSED);
    }
    // without an anchor the list extends from the focused row of the moment
    ListView_SetSelectionMark(list, in_range(selection.mark) ? selection.mark : -1);
}

void SelectAllListItems(HWND list)
{
    if (list && !(GetWindowLongPtrW(list, GWL_STYLE) & LVS_SINGLESEL))
    {
        ListView_SetItemState(list, -1, LVIS_SELECTED, LVIS_SELECTED);
    }
}

void InvertListSelection(HWND list)
{
    const int count = list ? ListView_GetItemCount(list) : 0;
    if (count <= 0 || (GetWindowLongPtrW(list, GWL_STYLE) & LVS_SINGLESEL))
    {
        return;
    }
    const std::vector<int> selected = SelectedListItems(list);
    const int kept = static_cast<int>(selected.size());
    int first = 0;
    while (first < kept && selected[static_cast<size_t>(first)] == first)
    {
        ++first;
    }
    if (kept <= count - kept)
    {
        ListView_SetItemState(list, -1, LVIS_SELECTED, LVIS_SELECTED);
        for (const int row : selected)
        {
            ListView_SetItemState(list, row, 0, LVIS_SELECTED);
        }
    }
    else
    {
        ListView_SetItemState(list, -1, 0, LVIS_SELECTED);
        for (int row = 0, next = 0; row < count; ++row)
        {
            if (next < kept && selected[static_cast<size_t>(next)] == row)
            {
                ++next;
                continue;
            }
            ListView_SetItemState(list, row, LVIS_SELECTED, LVIS_SELECTED);
        }
    }
    const int focus = first < count ? first : 0;
    ListView_SetItemState(list, focus, LVIS_FOCUSED, LVIS_FOCUSED);
    ListView_SetSelectionMark(list, focus);
    ListView_EnsureVisible(list, focus, FALSE);
}

bool SelectOnlyListRow(HWND list, int row, bool ensure_visible)
{
    if (!list || row < 0 || row >= ListView_GetItemCount(list))
    {
        return false;
    }
    SelectOnly(list, row, ensure_visible);
    return true;
}

int ContextMenuRow(HWND list, LPARAM screen_point, POINT* screen)
{
    *screen = {GET_X_LPARAM(screen_point), GET_Y_LPARAM(screen_point)};
    if (screen->x != -1 || screen->y != -1)
    {
        LVHITTESTINFO hit = {};
        hit.pt = *screen;
        ScreenToClient(list, &hit.pt);
        const int row = ListView_HitTest(list, &hit);
        // context menus can target an unselected row
        if (row >= 0 && !ListView_GetItemState(list, row, LVIS_SELECTED))
        {
            SelectOnlyListRow(list, row, false);
        }
        return row;
    }
    int row = ListView_GetNextItem(list, -1, LVNI_FOCUSED | LVNI_SELECTED);
    row = row >= 0 ? row : ListView_GetNextItem(list, -1, LVNI_SELECTED);
    RECT rect = {};
    if (row < 0 || !ListView_EnsureVisible(list, row, FALSE) || !ListView_GetItemRect(list, row, &rect, LVIR_LABEL))
    {
        rect = {};
        GetClientRect(ListView_GetHeader(list), &rect);
    }
    *screen = {rect.left, rect.bottom};
    ClientToScreen(list, screen);
    return row;
}

void AppendListRowCommands(HMENU menu, HWND list)
{
    const bool selected = ListView_GetSelectedCount(list) > 0;
    const bool can_select_all = ListView_GetItemCount(list) > 0 && !(GetWindowLongPtrW(list, GWL_STYLE) & LVS_SINGLESEL);
    AppendMenuItem(menu, MF_STRING | (selected ? 0 : MF_GRAYED), kMenuCopy, Text(L"&Copy"), L"Ctrl+C");
    AppendMenuItem(menu, MF_STRING | (can_select_all ? 0 : MF_GRAYED), kMenuSelectAll, Text(L"Select &All"), L"Ctrl+A");
}

bool RunListRowCommand(HWND list, UINT command)
{
    if (command == kMenuCopy)
    {
        CopySelection(list);
        return true;
    }
    if (command == kMenuSelectAll)
    {
        SelectAllListItems(list);
        return true;
    }
    return false;
}

bool ListViewItemData(HWND list, int row, LPARAM* data)
{
    LVITEMW item = {};
    item.mask = LVIF_PARAM;
    item.iItem = row;
    if (!list || row < 0 || !data || !ListView_GetItem(list, &item))
    {
        return false;
    }
    *data = item.lParam;
    return true;
}

bool SelectedListViewData(HWND list, LPARAM* data)
{
    return list && ListViewItemData(list, ListView_GetNextItem(list, -1, LVNI_SELECTED), data);
}

int FindListViewItemByData(HWND list, LPARAM data)
{
    LVFINDINFOW find = {};
    find.flags = LVFI_PARAM;
    find.lParam = data;
    return list ? ListView_FindItem(list, -1, &find) : -1;
}

}
