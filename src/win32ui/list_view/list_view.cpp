// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/list_view/list_view.h"

#include "win32ui/accessible_name.h"
#include "win32ui/dialog/dialog_layout.h"
#include "win32ui/dialog/dialog_layout_internal.h"
#include "win32ui/dialog/message_dialog.h"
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
#include "win32ui/theme/theme.h"
#include "win32ui/typed_text_internal.h"
#include "win32ui/window.h"
#include "win32ui/window_metrics.h"

#include <uxtheme.h>
#include <vsstyle.h>
#include <windowsx.h>

#include <algorithm>
#include <climits>
#include <cwchar>
#include <memory>
#include <utility>

namespace win32ui
{

namespace
{

constexpr UINT_PTR kListSubclassId = 1;
constexpr UINT_PTR kParentSubclassId = 0x4C56;
constexpr int kHeaderTextPadding = 8;
constexpr int kDefaultWidthDip = 100;
// LVM_SETCOLUMNWIDTH takes a signed 16 bit width
constexpr int kMaxColumnWidth = SHRT_MAX;
constexpr int kMenuFitColumn = 1;
constexpr int kMenuFitAll = 2;
constexpr int kMenuReset = 3;
constexpr int kMenuColumnBase = 16;
// above the ids of app row menus
constexpr UINT kMenuCopy = 0x7F00;
constexpr UINT kMenuSelectAll = 0x7F01;
constexpr size_t kMaxCellText = size_t{1} << 20;
constexpr size_t kDrawnTextLimit = 512;
constexpr size_t kCopiedTextLimit = 259;
// text insets of the control, in pixels at every dpi
constexpr int kCellTextInset = 6;
constexpr int kRightTextInset = 8;
constexpr int kLabelTextInset = 2;
constexpr int kGridButtonWidth = 22;
constexpr int kGridGlyphSize = 16;
constexpr int kGridCommand = 1;
constexpr int kTipMaxWidth = 900;
constexpr size_t kTipMeasureLimit = 512;
constexpr size_t kTipTextLimit = 2000;
constexpr size_t kTipLineLimit = 60;
constexpr int kTipLabelInset = 8;
constexpr int kTipCellInset = 16;

struct ListSort
{
    ListItemCompare compare = nullptr;
    void* context = nullptr;
    int column = -1;
    bool ascending = true;
    SortKeys earlier;
};

struct ListState
{
    ListSort sort;
    ULONGLONG attachment_id = 0;
    const ListViewHooks* hooks = nullptr;
    int pins = 1;
    bool dialog_keys = false;
    std::vector<ListColumn> columns;
    // as set by the app, columns has them fitted to the titles
    std::vector<int> default_dip;
    std::vector<int> shown_dip;
    UINT dpi = 0;

    // scaled from the original width, dpi round trips would add up rounding
    struct DpiWidth
    {
        int origin = 0;
        UINT origin_dpi = 0;
        int set = 0;
    };

    std::vector<DpiWidth> dpi_widths;
    ColumnModel model;
    // nested column changes would invalidate references the model holds
    int model_busy = 0;
    UniqueNative<HTHEME, CloseThemeData> header_theme;
    TypedText typed;
    HWND grid_button = nullptr;
    UniqueImageList grid_images;
    std::vector<int> grid_edges;
    bool grid_rows = false;
    bool clip_subitems = false;
    HWND tip = nullptr;
    std::wstring tip_text;
    int tip_row = -1;
    int tip_column = -1;
    std::vector<ListMatch> matches;
    std::wstring match_text;
    RECT match_cell = {};
    RECT match = {};
    bool resize_posted = false;
    bool selection_posted = false;
    int paint_batches = 0;
    bool paint_skipped = false;
    LONG paint_left = 0;
    int paint_scroll = 0;
};

bool g_grid_lines = false;
constexpr int kGridIcons[] = {32100, 32101}; // win32ui.rc, a named icon would become the icon of the exe
void (*g_grid_changed)(void* context, bool shown) = nullptr;
bool (*g_grid_allowed)(void* context, HWND list) = nullptr;
void* g_grid_changed_context = nullptr;

struct AttachedList
{
    HWND list;
    ListState* state;
};

// avoids a window property lookup on every custom draw
thread_local std::vector<AttachedList> t_attached;

struct SubclassedHeader
{
    HWND header;
    WNDPROC next;
    ListState* state;
};

// SetWindowSubclass would add a property lookup per column on every paint
thread_local std::vector<SubclassedHeader> t_headers;

LRESULT CALLBACK HeaderProc(HWND header, UINT message, WPARAM wparam, LPARAM lparam);

SubclassedHeader* HeaderEntry(HWND header)
{
    const auto entry = std::ranges::find(t_headers, header, &SubclassedHeader::header);
    return entry == t_headers.end() ? nullptr : &*entry;
}

ListState* StateOf(HWND list)
{
    const auto entry = std::ranges::find(t_attached, list, &AttachedList::list);
    return entry == t_attached.end() ? nullptr : entry->state;
}

// caller pins the state for the lifetime of the batch
class PaintBatch
{
  public:
    PaintBatch(HWND list, ListState* state, int subitem)
        : list_(list), state_(state)
    {
        if (!state_)
        {
            return;
        }
        RECT column = {};
        const LONG left = subitem >= 0 && ListColumnRect(list, subitem, &column) ? column.left : LONG_MIN;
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
        if (!state_ || --state_->paint_batches > 0 || !state_->paint_skipped)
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

  private:
    HWND list_;
    ListState* state_;
};

void UpdateFocusRectangle(HWND list)
{
    const bool hide = !ThemeHighContrast() || (SendMessageW(GetParent(list), WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    const bool hidden = (SendMessageW(list, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS) != 0;
    if (hide != hidden)
    {
        SendMessageW(list, WM_UPDATEUISTATE, MAKEWPARAM(hide ? UIS_SET : UIS_CLEAR, UISF_HIDEFOCUS), 0);
    }
}

void ColumnsChanged(HWND list, const ListState* state)
{
    if (state->hooks && state->hooks->columns_changed)
    {
        state->hooks->columns_changed(state->hooks->context, list);
    }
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

void FollowDpi(HWND list, ListState* state)
{
    const UINT dpi = WindowDpi(list);
    if (dpi == state->dpi)
    {
        return;
    }
    const UINT old_dpi = std::exchange(state->dpi, dpi);
    const int count = old_dpi ? ColumnCount(list) : 0;
    state->dpi_widths.resize(static_cast<size_t>(std::max(count, 0)));
    // width messages can replace the columns or bring a newer dpi
    const auto replaced = [&] { return state->dpi != dpi || state->dpi_widths.size() != static_cast<size_t>(count); };
    PaintBatch batch(list, state, -1);
    for (int column = 0; column < count; ++column)
    {
        const int width = ListView_GetColumnWidth(list, column);
        if (replaced())
        {
            return;
        }
        if (width <= 0)
        {
            continue;
        }
        ListState::DpiWidth tracked = state->dpi_widths[static_cast<size_t>(column)];
        if (tracked.set != width)
        {
            tracked = {width, old_dpi, 0};
        }
        ListView_SetColumnWidth(list, column, std::clamp(MulDiv(tracked.origin, static_cast<int>(dpi), static_cast<int>(tracked.origin_dpi)), 1, kMaxColumnWidth));
        tracked.set = ListView_GetColumnWidth(list, column);
        if (replaced())
        {
            return;
        }
        state->dpi_widths[static_cast<size_t>(column)] = tracked;
    }
}

void RememberWidths(HWND list, ListState* state)
{
    FollowDpi(list, state);
    const int count = ColumnCount(list);
    state->shown_dip.resize(static_cast<size_t>(std::max(count, 0)), kDefaultWidthDip);
    const UINT dpi = WindowDpi(list);
    for (int column = 0; column < count; ++column)
    {
        const int width = ListView_GetColumnWidth(list, column);
        // reading a width can replace the columns
        if (width > 0 && static_cast<size_t>(column) < state->shown_dip.size())
        {
            state->shown_dip[static_cast<size_t>(column)] = Unscale(width, dpi);
        }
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
        state->header_theme.reset(OpenThemeData(header, VSCLASS_HEADER));
    }
    SIZE arrow_size = {0, 0};
    const bool themed_arrow = state->header_theme && IsThemePartDefined(state->header_theme.get(), HP_HEADERSORTARROW, 0);
    if (themed_arrow)
    {
        GetThemePartSize(state->header_theme.get(), hdc, HP_HEADERSORTARROW, HSAS_SORTEDUP, nullptr, TS_TRUE, &arrow_size);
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
            DrawThemeBackground(state->header_theme.get(), hdc, HP_HEADERSORTARROW, sorted_up ? HSAS_SORTEDUP : HSAS_SORTEDDOWN, &arrow_rect, nullptr);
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

void ShowColumnMenu(HWND list, ListState* state, POINT screen)
{
    HWND header = ListView_GetHeader(list);
    RememberWidths(list, state);
    const int count = ColumnCount(list);
    if (count <= 0)
    {
        return;
    }
    std::vector<ListColumn> columns = state->columns;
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
    if (state->columns != columns || ColumnCount(list) != count)
    {
        return;
    }
    if (chosen == kMenuFitColumn)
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
        for (ListColumn& reset : columns)
        {
            reset.width_dip = reset.default_width_dip;
            reset.visible = true;
        }
        SetListColumns(list, columns);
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
    RememberWidths(list, state);
    ColumnsChanged(list, state);
}

void FitDefaultWidths(HWND list, std::vector<ListColumn>* columns)
{
    const int dpi = static_cast<int>(WindowDpi(list));
    for (ListColumn& column : *columns)
    {
        const bool by_default = column.width_dip == column.default_width_dip;
        const int title = ListView_GetStringWidth(list, column.title.c_str()) + Scale(2 * kHeaderTextPadding, dpi);
        column.default_width_dip = std::max(column.default_width_dip, (title * 96 + dpi - 1) / dpi);
        column.width_dip = by_default ? column.default_width_dip : column.width_dip;
    }
}

const std::wstring* HookText(HWND list, const ListState* state, int row, int subitem, std::wstring* buffer)
{
    const ListViewHooks* hooks = state ? state->hooks : nullptr;
    return hooks && hooks->cell_text ? hooks->cell_text(hooks->context, list, row, subitem, buffer) : nullptr;
}

void AnswerText(HWND list, const ListState* state, LVITEMW* item)
{
    if (!(item->mask & LVIF_TEXT) || !item->pszText || item->cchTextMax <= 0)
    {
        return;
    }
    item->pszText[0] = L'\0';
    std::wstring buffer;
    const std::wstring* text = HookText(list, state, item->iItem, item->iSubItem, &buffer);
    // control keeps the pointer for later requests and measures the whole text on every paint
    if (text && text != &buffer && text->size() <= kDrawnTextLimit)
    {
        item->pszText = const_cast<wchar_t*>(text->c_str());
    }
    else if (text)
    {
        wcsncpy_s(item->pszText, static_cast<size_t>(item->cchTextMax), text->c_str(), _TRUNCATE);
    }
}

void ReadCell(HWND list, const ListState* state, int row, int subitem, std::vector<wchar_t>* buffer, std::wstring* text)
{
    if (const std::wstring* own = HookText(list, state, row, subitem, text))
    {
        if (own != text)
        {
            *text = *own;
        }
        return;
    }
    const int position = state ? state->model.Position(subitem) : -1;
    const bool owner_data = (GetWindowLongPtrW(list, GWL_STYLE) & LVS_OWNERDATA) != 0;
    const UINT message = owner_data ? LVM_GETITEMW : LVM_GETITEMTEXTW;
    const WPARAM wparam = owner_data ? 0 : static_cast<WPARAM>(row);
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
        size_t length = static_cast<size_t>(std::max<LRESULT>(0, sent));
        if (owner_data && sent)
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
    ListState* state = StateOf(list);
    const StatePin pin(state);
    const int count = ListView_GetItemCount(list);
    const int top = ListView_GetTopIndex(list);
    const int last = top + ListView_GetCountPerPage(list);
    const HFONT font = reinterpret_cast<HFONT>(SendMessageW(list, WM_GETFONT, 0, 0));
    HDC dc = GetDC(list);
    const HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
    std::vector<wchar_t> buffer;
    std::wstring text;
    int all = 0;
    int shown = 0;
    // reading a cell can close the list
    for (int row = 0; row < count && IsWindow(list); ++row)
    {
        ReadCell(list, state, row, column, &buffer, &text);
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
    // shift and arrow keys would extend from an earlier anchor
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
    if (state->typed.text.empty() || count <= 0)
    {
        return true;
    }
    int match = -1;
    int nearest = -1;
    std::vector<wchar_t> buffer;
    std::wstring text;
    std::wstring nearest_text;
    for (int row = 0; row < count && match < 0 && IsWindow(list); ++row)
    {
        ReadCell(list, state, row, 0, &buffer, &text);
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

void LoadGridIcon(HWND list, ListState* state)
{
    const UINT dpi = WindowDpi(list);
    const int id = kGridIcons[ThemeLightGlyphs() ? 1 : 0];
    UniqueImageList images = CreateIconStrip(Scale(kGridGlyphSize, dpi), 1, [&](int) { return LoadIconResource(id, dpi); });
    if (!images)
    {
        return;
    }
    SendMessageW(state->grid_button, TB_SETIMAGELIST, 0, reinterpret_cast<LPARAM>(images.get()));
    if (SendMessageW(state->grid_button, TB_GETIMAGELIST, 0, 0) == reinterpret_cast<LRESULT>(images.get()))
    {
        state->grid_images = std::move(images);
    }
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
    // toolbar sizes its button again on a font message, from the icon and this padding
    const int icon = Scale(kGridGlyphSize, WindowDpi(list));
    SendMessageW(button, TB_SETPADDING, 0, MAKELPARAM(std::max(0, width - icon), std::max(0, height - icon)));
    SendMessageW(button, TB_SETBUTTONSIZE, 0, MAKELPARAM(width, height));
    // just above the list, so siblings above it also cover the button
    HWND above = GetWindow(list, GW_HWNDPREV);
    const UINT order = above == button ? SWP_NOZORDER : 0;
    SetWindowPos(button, above && above != button ? above : HWND_TOP, client.right - width, client.top, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW | order);
}

void RefreshGridLines(HWND list, const ListState* state)
{
    if (state->grid_button)
    {
        SendMessageW(state->grid_button, TB_CHECKBUTTON, kGridCommand, MAKELPARAM(g_grid_lines ? TRUE : FALSE, 0));
    }
    InvalidateRect(list, nullptr, TRUE);
}

void ApplyGridLines(bool shown)
{
    g_grid_lines = shown;
    for (const auto& [list, state] : t_attached)
    {
        RefreshGridLines(list, state);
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
    // mouse input is relayed, TTF_SUBCLASS would add another subclass to the list
    TOOLINFOW info = {};
    info.cbSize = sizeof(info);
    info.uFlags = TTF_IDISHWND;
    info.hwnd = list;
    info.uId = reinterpret_cast<UINT_PTR>(list);
    info.lpszText = LPSTR_TEXTCALLBACKW;
    SendMessageW(state->tip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
    SendMessageW(state->tip, TTM_SETMAXTIPWIDTH, 0, Scale(kTipMaxWidth, WindowDpi(list)));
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
    if (row < 0 || column < 0)
    {
        return {};
    }
    RECT cell = {};
    if (!(column == 0 ? ListView_GetItemRect(list, row, &cell, LVIR_LABEL) : ListView_GetSubItemRect(list, row, column, LVIR_BOUNDS, &cell)))
    {
        return {};
    }
    std::vector<wchar_t> buffer;
    std::wstring text;
    ReadCell(list, state, row, column, &buffer, &text);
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
    // WM_NCDESTROY erases the entry before the forwarded call
    const WNDPROC next = entry->next;
    ListState* state = entry->state;
    const StatePin pin(state);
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
        state->header_theme.reset();
        InvalidateRect(header, nullptr, TRUE);
        break;
    case WM_SIZE:
        LayoutGridButton(GetParent(header), state);
        break;
    case WM_NCDESTROY:
        state->header_theme.reset();
        std::erase_if(t_headers, [&](const SubclassedHeader& item) { return item.header == header; });
        break;
    default:
        break;
    }
    return CallWindowProcW(next, header, message, wparam, lparam);
}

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

bool LeaveOutMatch(HWND list, ListState* state, HDC dc, int row, const ListMatch& match)
{
    const auto [subitem, start, length] = match;
    std::wstring& text = state->match_text;
    text = ListCellText(list, row, subitem);
    text.resize(text.size() > kDrawnTextLimit ? kCopiedTextLimit : text.size());
    const int size = static_cast<int>(text.size());
    RECT label = {};
    RECT& cell = state->match_cell;
    if (start < 0 || start >= size || length <= 0 || !ListView_GetItemRect(list, row, &label, LVIR_LABEL) || !ListColumnRect(list, subitem, &cell))
    {
        return false;
    }
    LVCOLUMNW column = {.mask = LVCF_FMT};
    const bool right = ListView_GetColumn(list, subitem, &column) && (column.fmt & LVCFMT_JUSTIFYMASK) == LVCFMT_RIGHT;
    cell = {subitem == 0 ? label.left + kLabelTextInset : cell.left + kCellTextInset, label.top, cell.right - (right ? kRightTextInset : kCellTextInset), label.bottom};
    const int available = cell.right - cell.left;
    const HGDIOBJ old_font = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(list, WM_GETFONT, 0, 0)));
    SIZE extent = {};
    int visible = GetTextExtentPoint32W(dc, text.c_str(), size, &extent) ? size : 0;
    if (right)
    {
        cell.left = cell.right - extent.cx;
    }
    // match stays before the ellipsis of a cut text, cut right aligned text shows none
    if (extent.cx > available && (right || !GetTextExtentPoint32W(dc, L"...", 3, &extent) || extent.cx >= available || !GetTextExtentExPointW(dc, text.c_str(), size, available - extent.cx, &visible, nullptr, &extent)))
    {
        visible = 0;
    }
    SIZE before = {};
    SIZE through = {};
    const bool found = start < visible && GetTextExtentPoint32W(dc, text.c_str(), start, &before) && GetTextExtentPoint32W(dc, text.c_str(), start + std::min(length, visible - start), &through);
    SelectObject(dc, old_font);
    if (found)
    {
        state->match = {cell.left + before.cx, cell.top, cell.left + through.cx, cell.bottom};
        ExcludeClipRect(dc, state->match.left, state->match.top, state->match.right, state->match.bottom);
    }
    return found;
}

// text drawn over the text of the control would keep its edges
LRESULT DrawMatch(HWND list, ListState* state, const NMLVCUSTOMDRAW* draw, LRESULT result)
{
    const ListViewHooks* hooks = state->hooks;
    const HDC dc = draw->nmcd.hdc;
    const int row = static_cast<int>(draw->nmcd.dwItemSpec);
    switch (draw->nmcd.dwDrawStage)
    {
    case CDDS_PREPAINT:
        return result | CDRF_NOTIFYITEMDRAW;
    case CDDS_ITEMPREPAINT:
        {
            const ThemeColors& colors = CurrentThemeColors();
            const bool readable = colors.focus != colors.selection || !ListView_GetItemState(list, row, LVIS_SELECTED);
            state->matches.clear();
            if (draw->dwItemType == LVCDI_ITEM && readable)
            {
                hooks->row_matches(hooks->context, list, row, &state->matches);
            }
            return state->matches.empty() ? result : result | CDRF_NOTIFYSUBITEMDRAW;
        }
    case CDDS_ITEMPREPAINT | CDDS_SUBITEM:
        {
            const auto match = std::ranges::find(state->matches, state->model.Subitem(draw->iSubItem), &ListMatch::subitem);
            return match != state->matches.end() && LeaveOutMatch(list, state, dc, row, *match) ? result | CDRF_NOTIFYPOSTPAINT : result;
        }
    case CDDS_ITEMPOSTPAINT | CDDS_SUBITEM:
        if (!IsRectEmpty(&state->match))
        {
            const RECT& match = state->match;
            // regions take device coordinates, the paint buffer of the control has a moved origin
            RECT device = match;
            LPtoDP(dc, reinterpret_cast<POINT*>(&device), 2);
            HRGN region = CreateRectRgnIndirect(&device);
            ExtSelectClipRgn(dc, region, RGN_OR);
            DeleteObject(region);
            const int saved = SaveDC(dc);
            IntersectClipRect(dc, match.left, match.top, match.right, match.bottom);
            SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(list, WM_GETFONT, 0, 0)));
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, CurrentThemeColors().focus);
            DrawTextW(dc, state->match_text.c_str(), static_cast<int>(state->match_text.size()), &state->match_cell, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            RestoreDC(dc, saved);
            state->match = {};
        }
        return result;
    default:
        return result;
    }
}

LRESULT DrawListExtras(HWND list, NMLVCUSTOMDRAW* draw, LRESULT result)
{
    ListState* state = StateOf(list);
    if (!state)
    {
        return result;
    }
    const StatePin pin(state);
    const DWORD stage = draw->nmcd.dwDrawStage;
    if (stage == CDDS_PREPAINT)
    {
        // only v6 report views give usable subitem rectangles
        state->clip_subitems = (GetWindowLongPtrW(list, GWL_STYLE) & WS_HSCROLL) && state->model.Direct(list, LVM_GETVIEW, 0, 0) == LV_VIEW_DETAILS;
        if (!(result & CDRF_SKIPDEFAULT) && (state->clip_subitems || (ThemeDark() && !ThemeHighContrast())))
        {
            result |= CDRF_NOTIFYITEMDRAW;
        }
    }
    else if (stage == CDDS_ITEMPREPAINT && !(result & CDRF_SKIPDEFAULT))
    {
        if (state->clip_subitems && result == CDRF_DODEFAULT && draw->dwItemType == LVCDI_ITEM)
        {
            result |= CDRF_NOTIFYSUBITEMDRAW;
        }
        // dark style hides a selected row without focus, CDIS_SELECTED is set for every row with LVS_SHOWSELALWAYS
        if (ThemeDark() && !ThemeHighContrast() && draw->dwItemType == LVCDI_ITEM && ListView_GetItemState(list, draw->nmcd.dwItemSpec, LVIS_SELECTED))
        {
            if (const HWND focus = GetFocus(); focus != list && !IsChild(list, focus))
            {
                FillRect(draw->nmcd.hdc, &draw->nmcd.rc, CachedBrush(CurrentThemeColors().hover));
            }
        }
    }
    else if (state->clip_subitems && stage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM) && draw->iSubItem > 0 && result == CDRF_DODEFAULT && !RectVisible(draw->nmcd.hdc, &draw->nmcd.rc))
    {
        return CDRF_SKIPDEFAULT;
    }
    if (state->hooks && state->hooks->row_matches && !(result & CDRF_SKIPDEFAULT))
    {
        result = DrawMatch(list, state, draw, result);
    }
    if (!g_grid_lines)
    {
        return result;
    }
    // group headers go through the list stages too
    if (state->grid_rows && draw->dwItemType == LVCDI_GROUP)
    {
        return result;
    }
    switch (stage)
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

UINT SelectionChangedMessage()
{
    static const UINT message = RegisterWindowMessageW(L"win32ui.list_view.selection_changed");
    return message;
}

void PostSelectionChange(ListState* state, const NMHDR* header)
{
    const auto changed = [](const auto* change) { return ((change->uOldState ^ change->uNewState) & (LVIS_SELECTED | LVIS_FOCUSED)) != 0; };
    if (state->hooks && state->hooks->selection_changed && !state->selection_posted &&
        ((header->code == LVN_ITEMCHANGED && changed(reinterpret_cast<const NMLISTVIEW*>(header))) || (header->code == LVN_ODSTATECHANGED && changed(reinterpret_cast<const NMLVODSTATECHANGE*>(header)))))
    {
        state->selection_posted = PostMessageW(header->hwndFrom, SelectionChangedMessage(), 0, 0) != FALSE;
    }
}

LRESULT CALLBACK ParentProc(HWND parent, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR)
{
    if (message == WM_NOTIFY && lparam)
    {
        auto* header = reinterpret_cast<NMHDR*>(lparam);
        ListState* state = StateOf(header->hwndFrom);
        int* field = state && state->model.AnyHidden() && !state->model.IsRawNotify(header) ? ColumnModel::NotifySubitem(header) : nullptr;
        const int position = field ? *field : 0;
        if (field)
        {
            *field = state->model.Subitem(position);
        }
        if (state && header->code == LVN_GETDISPINFOW)
        {
            AnswerText(header->hwndFrom, state, &reinterpret_cast<NMLVDISPINFOW*>(header)->item);
        }
        else if (state)
        {
            PostSelectionChange(state, header);
        }
        const LRESULT result = DefSubclassProc(parent, message, wparam, lparam);
        if (field)
        {
            *field = position;
        }
        return state && header->code == NM_CUSTOMDRAW ? DrawListExtras(header->hwndFrom, reinterpret_cast<NMLVCUSTOMDRAW*>(header), result) : result;
    }
    else if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(parent, ParentProc, kParentSubclassId);
    }
    return DefSubclassProc(parent, message, wparam, lparam);
}

void Detach(HWND list, ListState* state);

void Sort(HWND list, ListState* state, int column, bool toggle)
{
    ListSort& sort = state->sort;
    SortListViewItems(list, column, toggle, &sort.column, &sort.ascending, &sort.earlier, sort.compare, sort.context);
}

LRESULT CALLBACK ListProc(HWND list, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR data)
{
    auto* state = reinterpret_cast<ListState*>(data);
    const StatePin pin(state);
    if (state->model.TakeNative(message, wparam, lparam))
    {
        return DefSubclassProc(list, message, wparam, lparam);
    }
    if (state->model_busy > 0 && (message == LVM_INSERTCOLUMNW || message == LVM_DELETECOLUMN || message == LVM_SETCOLUMNWIDTH || message == LVM_SETCOLUMNW || message == LVM_SETCOLUMNORDERARRAY))
    {
        return message == LVM_INSERTCOLUMNW ? -1 : FALSE;
    }
    if (state->tip && (message == LVM_SETITEMCOUNT || message == LVM_DELETEALLITEMS || message == LVM_DELETEITEM))
    {
        SendMessageW(state->tip, TTM_POP, 0, 0);
    }
    LRESULT translated = 0;
    ++state->model_busy;
    const bool handled = state->model.Translate(list, message, wparam, lparam, &translated);
    --state->model_busy;
    if (handled)
    {
        return translated;
    }
    if (state->resize_posted && message == ColumnsResizedMessage())
    {
        state->resize_posted = false;
        const bool saved = !state->shown_dip.empty() && state->shown_dip.size() == static_cast<size_t>(state->model.Count());
        const int width_dip = saved ? state->shown_dip.front() : kDefaultWidthDip;
        ++state->model_busy;
        state->model.Reconcile(list, Scale(width_dip, WindowDpi(list)));
        --state->model_busy;
        RememberWidths(list, state);
        ColumnsChanged(list, state);
        return 0;
    }
    if (state->selection_posted && message == SelectionChangedMessage())
    {
        state->selection_posted = false;
        if (state->hooks && state->hooks->selection_changed)
        {
            state->hooks->selection_changed(state->hooks->context, list);
        }
        return 0;
    }
    if (message == WM_PAINT)
    {
        // region stays invalid, the next paint covers it and what the batch moved
        if (state->paint_batches > 0)
        {
            state->paint_skipped = true;
            return 0;
        }
        // list can have a new parent
        EnsureSubclass(GetParent(list), ParentProc, kParentSubclassId);
    }
    if (state->tip)
    {
        RelayToTip(list, state->tip, message, wparam, lparam);
    }
    switch (message)
    {
    case WM_COMMAND:
        if (IsListGridCommand(list, wparam, lparam))
        {
            if (g_grid_allowed)
            {
                const bool allowed = g_grid_allowed(g_grid_changed_context, list);
                if (!IsWindow(list) || StateOf(list) != state)
                {
                    return 0;
                }
                if (!allowed)
                {
                    RefreshGridLines(list, state);
                    return 0;
                }
            }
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
                // state of a closed list is gone before the tooltip copies the text
                if (!IsWindow(list))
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
            if (header->code == HDN_ITEMCHANGEDW)
            {
                // grid lines also move in rows the list doesnt repaint
                if (g_grid_lines)
                {
                    InvalidateRect(list, nullptr, FALSE);
                }
                const auto* change = reinterpret_cast<const NMHEADERW*>(lparam);
                if (change->pitem && (change->pitem->mask & HDI_WIDTH) && GetCapture() == header->hwndFrom)
                {
                    LRESULT result = 0;
                    {
                        // control paints twice per divider movement
                        PaintBatch batch(list, state, state->model.Subitem(change->iItem));
                        result = DefSubclassProc(list, message, wparam, lparam);
                    }
                    UpdateWindow(list);
                    return result;
                }
            }
            if (header->code == HDN_ITEMCLICKW && state->sort.compare)
            {
                const LRESULT result = DefSubclassProc(list, message, wparam, lparam);
                if (IsWindow(list))
                {
                    Sort(list, state, state->model.Subitem(reinterpret_cast<const NMHEADERW*>(lparam)->iItem), true);
                }
                return result;
            }
            if (header->code == HDN_BEGINTRACKW || header->code == HDN_DIVIDERDBLCLICKW)
            {
                const int column = state->model.Subitem(reinterpret_cast<const NMHEADERW*>(lparam)->iItem);
                // dragging the divider would reveal an unavailable column
                if (column >= 0 && static_cast<size_t>(column) < state->columns.size() && !state->columns[static_cast<size_t>(column)].available)
                {
                    return TRUE;
                }
                if (header->code == HDN_DIVIDERDBLCLICKW)
                {
                    // native fitting measures only the visible rows of owner data lists
                    FitListColumn(list, column);
                }
            }
            // header applies the width only after this notification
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
    case WM_WINDOWPOSCHANGED:
        if (state->grid_button)
        {
            const LRESULT result = DefSubclassProc(list, message, wparam, lparam);
            LayoutGridButton(list, state);
            return result;
        }
        break;
    // WM_DPICHANGED_BEFOREPARENT
    case 0x02E2:
        RefreshListView(list);
        break;
    case WM_SETFONT:
        {
            const LRESULT result = DefSubclassProc(list, message, wparam, lparam);
            const std::vector<ListColumn> columns = ListColumns(list);
            std::vector<ListColumn> fitted = columns;
            FitDefaultWidths(list, &fitted);
            // columns added without SetListColumns stay
            if (columns.size() == state->columns.size() &&
                !std::ranges::equal(fitted, state->columns, {}, &ListColumn::default_width_dip, &ListColumn::default_width_dip))
            {
                SetListColumns(list, columns);
            }
            return result;
        }
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        UpdateFocusRectangle(list);
        break;
    case WM_UPDATEUISTATE:
        {
            const LRESULT result = DefSubclassProc(list, message, wparam, lparam);
            // hiding focus cues comes back here and can recurse
            if (LOWORD(wparam) != UIS_SET && !ThemeHighContrast())
            {
                UpdateFocusRectangle(list);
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
        [[fallthrough]];
    case WM_HSCROLL:
    case WM_VSCROLL:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case LVM_SCROLL:
    case LVM_ENSUREVISIBLE:
        if (message != WM_KEYDOWN && state->tip)
        {
            SendMessageW(state->tip, TTM_POP, 0, 0);
        }
        if (g_grid_lines)
        {
            return ScrollKeepingGrid(list, message, wparam, lparam);
        }
        break;
    case WM_CHAR:
        // shortcut characters would reach the native search
        if (state->dialog_keys && (wparam == 0x03 || wparam == 0x01))
        {
            return 0;
        }
        // native search leaves the matching of owner data lists to the parent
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
            // rejected delete keeps the row and its saved cells
            const LRESULT deleted = DefSubclassProc(list, message, wparam, lparam);
            if (deleted)
            {
                state->model.ForgetCells(list, message, id);
            }
            return deleted;
        }
    case WM_NCDESTROY:
        Detach(list, state);
        break;
    default:
        break;
    }
    return DefSubclassProc(list, message, wparam, lparam);
}

void Detach(HWND list, ListState* state)
{
    if (state->grid_button && IsWindow(state->grid_button))
    {
        DestroyWindow(state->grid_button);
    }
    state->grid_images.reset();
    if (state->tip && IsWindow(state->tip))
    {
        DestroyWindow(state->tip);
    }
    std::erase_if(t_attached, [&](const AttachedList& entry) { return entry.list == list; });
    RemoveWindowSubclass(list, ListProc, kListSubclassId);
    state->hooks = nullptr;
    --state->pins;
}

bool Attach(HWND list, const ListViewHooks* hooks, DWORD extra_styles, bool dialog_keys)
{
    if (!list)
    {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return false;
    }
    ListState* state = StateOf(list);
    const bool first = !state;
    if (first)
    {
        auto created = std::make_unique<ListState>();
        created->dpi = WindowDpi(list);
        if (!SetWindowSubclass(list, ListProc, kListSubclassId, reinterpret_cast<DWORD_PTR>(created.get())))
        {
            SetLastError(ERROR_GEN_FAILURE);
            return false;
        }
        static thread_local ULONGLONG next_id = 0;
        state = created.release();
        state->attachment_id = ++next_id;
        t_attached.push_back({list, state});
    }
    const StatePin pin(state);
    // lists dont report their window text as accessible name
    if (const std::wstring name = WindowText(list); !name.empty())
    {
        SetAccessibleName(list, name);
    }
    state->hooks = hooks;
    state->dialog_keys = state->dialog_keys || dialog_keys;
    ++state->model_busy;
    state->model.Load(list);
    --state->model_busy;
    if (!IsWindow(list))
    {
        return false;
    }
    HWND header = ListView_GetHeader(list);
    if (header && !HeaderEntry(header))
    {
        t_headers.push_back({header, reinterpret_cast<WNDPROC>(GetWindowLongPtrW(header, GWLP_WNDPROC)), state});
        if (!SetWindowLongPtrW(header, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(HeaderProc)))
        {
            const DWORD error = GetLastError();
            t_headers.pop_back();
            if (first && StateOf(list) == state)
            {
                Detach(list, state);
            }
            SetLastError(error);
            return false;
        }
    }
    const DWORD mask = LVS_EX_INFOTIP | LVS_EX_LABELTIP | LVS_EX_GRIDLINES | LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_BORDERSELECT | LVS_EX_TRACKSELECT |
                       LVS_EX_ONECLICKACTIVATE | LVS_EX_TWOCLICKACTIVATE | LVS_EX_UNDERLINEHOT;
    // native label tips and grid lines would double our own
    extra_styles &= ~static_cast<DWORD>(LVS_EX_LABELTIP | LVS_EX_INFOTIP | LVS_EX_GRIDLINES);
    ListView_SetExtendedListViewStyleEx(list, mask | extra_styles, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | extra_styles);
    AttachThemedBorder(list);
    EnsureSubclass(GetParent(list), ParentProc, kParentSubclassId);
    UpdateFocusRectangle(list);
    RememberWidths(list, state);
    if (!state->tip)
    {
        AddCellTip(list, state);
    }
    return IsWindow(list) != FALSE;
}

} // namespace

UINT ColumnsResizedMessage()
{
    static const UINT message = RegisterWindowMessageW(L"win32ui.list_view.columns_resized");
    return message;
}

ULONGLONG ListAttachmentId(HWND list)
{
    const ListState* state = StateOf(list);
    return state ? state->attachment_id : 0;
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

void SetListSort(HWND list, ListItemCompare compare, void* context, int column, bool ascending)
{
    if (ListState* state = StateOf(list))
    {
        state->sort = {compare, context, column, ascending, {}};
        UpdateListViewSort(list, -1, true);
        ResortList(list);
    }
}

void ResortList(HWND list)
{
    if (ListState* state = StateOf(list))
    {
        Sort(list, state, state->sort.column, false);
    }
}

HWND CreateListView(HWND parent, int id, const wchar_t* name, DWORD style, const ListViewHooks* hooks, DWORD extra_styles)
{
    const HWND list = CreateControl(parent, WC_LISTVIEWW, name, LVS_REPORT | LVS_SHOWSELALWAYS | style, id);
    if (list && !AttachListView(list, hooks, extra_styles))
    {
        DestroyWindow(list);
        return nullptr;
    }
    return list;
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
    const StatePin pin(state);
    if (state)
    {
        state->header_theme.reset();
        UpdateFocusRectangle(list);
        RememberWidths(list, state);
    }
    if (HWND header = list ? ListView_GetHeader(list) : nullptr)
    {
        InvalidateRect(header, nullptr, TRUE);
    }
    if (state && state->grid_button)
    {
        ApplyThemeToWindow(state->grid_button);
        LoadGridIcon(list, state);
        LayoutGridButton(list, state);
        InvalidateRect(state->grid_button, nullptr, TRUE);
    }
    if (state && state->tip)
    {
        ApplyThemeToWindow(state->tip);
        SendMessageW(state->tip, TTM_SETMAXTIPWIDTH, 0, Scale(kTipMaxWidth, WindowDpi(list)));
    }
    InvalidateRect(list, nullptr, TRUE);
}

bool IsListGridCommand(HWND list, WPARAM wparam, LPARAM lparam)
{
    const ListState* state = StateOf(list);
    return state && state->grid_button && reinterpret_cast<HWND>(lparam) == state->grid_button && LOWORD(wparam) == kGridCommand;
}

void ShowListGridButton(HWND list)
{
    ListState* state = StateOf(list);
    if (!state || state->grid_button || !GetParent(list))
    {
        return;
    }
    const StatePin pin(state);
    std::wstring label = Text(L"Grid Lines");
    HWND button = CreateWindowExW(0, TOOLBARCLASSNAMEW, label.c_str(), WS_CHILD | WS_CLIPSIBLINGS | TBSTYLE_FLAT | TBSTYLE_TOOLTIPS | CCS_NODIVIDER | CCS_NOPARENTALIGN | CCS_NORESIZE, 0, 0, 0, 0, GetParent(list), nullptr, nullptr, nullptr);
    if (!button)
    {
        return;
    }
    // TB_ADDSTRINGW needs a second null
    label.push_back(L'\0');
    SendMessageW(button, TB_SETPARENT, reinterpret_cast<WPARAM>(list), 0);
    SendMessageW(button, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    SendMessageW(button, TB_SETMAXTEXTROWS, 0, 0);
    SendMessageW(button, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_DOUBLEBUFFER);
    TBBUTTON item = {};
    item.idCommand = kGridCommand;
    item.fsState = static_cast<BYTE>(TBSTATE_ENABLED | (g_grid_lines ? TBSTATE_CHECKED : 0));
    item.fsStyle = BTNS_CHECK;
    item.iString = SendMessageW(button, TB_ADDSTRINGW, 0, reinterpret_cast<LPARAM>(label.c_str()));
    SendMessageW(button, TB_ADDBUTTONSW, 1, reinterpret_cast<LPARAM>(&item));
    state->grid_button = button;
    SetAccessibleName(button, label.c_str());
    SetWindowLongPtrW(list, GWL_STYLE, GetWindowLongPtrW(list, GWL_STYLE) | WS_CLIPSIBLINGS);
    LoadGridIcon(list, state);
    ApplyThemeToWindow(button);
    LayoutGridButton(list, state);
}

void SetListGridChanged(void (*changed)(void* context, bool shown), void* context, bool (*allow)(void* context, HWND list))
{
    g_grid_changed = changed;
    g_grid_allowed = allow;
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
    *result = rows;
    return true;
}

bool ListTypeSearchActive(HWND list)
{
    const ListState* state = StateOf(list);
    return state && state->typed.Alive();
}

bool SetListColumns(HWND list, std::vector<ListColumn> columns)
{
    if (!list)
    {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return false;
    }
    std::vector<int> default_dip;
    default_dip.reserve(columns.size());
    for (const ListColumn& column : columns)
    {
        default_dip.push_back(column.default_width_dip);
    }
    FitDefaultWidths(list, &columns);
    ListState* state = StateOf(list);
    const StatePin pin(state);
    const UINT dpi = WindowDpi(list);
    const int existing = ColumnCount(list);
    HWND header = ListView_GetHeader(list);
    PaintBatch batch(list, state, -1);
    const RedrawScope list_redraw(list, RDW_INVALIDATE | RDW_NOERASE | RDW_ALLCHILDREN);
    const RedrawScope header_redraw(header, 0);
    const auto position = [state](int subitem) { return state ? state->model.Position(subitem) : subitem; };
    for (size_t index = 0; index < columns.size(); ++index)
    {
        const ListColumn& column = columns[index];
        LVCOLUMNW item = {};
        item.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
        item.pszText = const_cast<wchar_t*>(column.title.c_str());
        item.fmt = column.format;
        // first column holds the item text and state
        const bool shown = index == 0 || (column.visible && column.available);
        if (shown)
        {
            item.cx = Scale(column.width_dip > 0 || index != 0 ? column.width_dip : column.default_width_dip, dpi);
        }
        item.iSubItem = static_cast<int>(index);
        if (static_cast<int>(index) < existing)
        {
            // format changes can clear the header sort arrow
            HDITEMW sort = {};
            sort.mask = HDI_FORMAT;
            const int before = position(static_cast<int>(index));
            const int arrow = header && before >= 0 && Header_GetItem(header, before, &sort) ? sort.fmt & (HDF_SORTUP | HDF_SORTDOWN) : 0;
            if (!ListView_SetColumn(list, static_cast<int>(index), &item))
            {
                SetLastError(ERROR_GEN_FAILURE);
                return false;
            }
            const int after = position(static_cast<int>(index));
            if (arrow && after >= 0 && Header_GetItem(header, after, &sort) && !(sort.fmt & arrow))
            {
                sort.fmt |= arrow;
                Header_SetItem(header, after, &sort);
            }
        }
        else if (ListView_InsertColumn(list, static_cast<int>(index), &item) == -1)
        {
            SetLastError(ERROR_GEN_FAILURE);
            return false;
        }
    }
    for (int index = existing - 1; index >= static_cast<int>(columns.size()); --index)
    {
        if (!ListView_DeleteColumn(list, index))
        {
            SetLastError(ERROR_GEN_FAILURE);
            return false;
        }
    }
    if (state)
    {
        state->dpi = dpi;
        state->dpi_widths.clear();
        state->columns = std::move(columns);
        state->default_dip = std::move(default_dip);
        if (!state->columns.empty())
        {
            state->columns[0].available = true;
        }
        state->shown_dip.clear();
        state->shown_dip.reserve(state->columns.size());
        for (const ListColumn& column : state->columns)
        {
            state->shown_dip.push_back(column.width_dip > 0 ? column.width_dip : column.default_width_dip);
        }
    }
    return true;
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
    const StatePin pin(state);
    if (state)
    {
        RememberWidths(list, state);
    }
    const int count = ColumnCount(list);
    const std::vector<ListColumn> saved = state ? state->columns : std::vector<ListColumn>();
    const std::vector<int> shown_dip = state ? state->shown_dip : std::vector<int>();
    const std::vector<int> default_dip = state ? state->default_dip : std::vector<int>();
    std::vector<ListColumn> columns = saved;
    columns.resize(static_cast<size_t>(std::max(count, 0)));
    const UINT dpi = WindowDpi(list);
    for (int index = 0; index < count; ++index)
    {
        ListColumn& column = columns[static_cast<size_t>(index)];
        const int width = ListView_GetColumnWidth(list, index);
        if (column.title.empty())
        {
            column.title = ColumnTitle(list, index);
        }
        column.visible = width > 0;
        if (width > 0)
        {
            column.width_dip = Unscale(width, dpi);
        }
        else if (static_cast<size_t>(index) < shown_dip.size())
        {
            column.width_dip = shown_dip[static_cast<size_t>(index)];
        }
        if (static_cast<size_t>(index) < default_dip.size())
        {
            const int fitted = std::exchange(column.default_width_dip, default_dip[static_cast<size_t>(index)]);
            column.width_dip = column.width_dip == fitted ? column.default_width_dip : column.width_dip;
        }
    }
    // reads can close the list or replace its columns
    if (ColumnCount(list) != count || (state && state->columns != saved))
    {
        return {};
    }
    return columns;
}

int FitListColumn(HWND list, int column)
{
    ListState* state = StateOf(list);
    const StatePin pin(state);
    if (state && column >= 0 && static_cast<size_t>(column) < state->columns.size() && !state->columns[static_cast<size_t>(column)].available)
    {
        return ListView_GetColumnWidth(list, column);
    }
    const std::wstring title = ColumnTitle(list, column);
    PaintBatch batch(list, state, column);
    ListView_SetColumnWidth(list, column, LVSCW_AUTOSIZE);
    int width = ListView_GetColumnWidth(list, column);
    if (GetWindowLongPtrW(list, GWL_STYLE) & LVS_OWNERDATA)
    {
        const auto [all, shown] = CellTextWidths(list, column);
        width = std::max(width, width - shown + all);
    }
    width = std::max(width, ListView_GetStringWidth(list, title.c_str()) + Scale(2 * kHeaderTextPadding, WindowDpi(list)));
    width = std::min(width, kMaxColumnWidth);
    ListView_SetColumnWidth(list, column, width);
    return ListView_GetColumnWidth(list, column);
}

std::wstring ListCellText(HWND list, int row, int subitem)
{
    ListState* state = StateOf(list);
    const StatePin pin(state);
    std::vector<wchar_t> buffer;
    std::wstring text;
    ReadCell(list, state, row, subitem, &buffer, &text);
    return text;
}

std::wstring SelectedRowsText(HWND list)
{
    const int count = ColumnCount(list);
    std::vector<int> order(static_cast<size_t>(std::max(count, 0)));
    if (count <= 0 || !ListView_GetColumnOrderArray(list, count, order.data()))
    {
        return {};
    }
    std::erase_if(order, [list](int column) { return ListView_GetColumnWidth(list, column) <= 0; });
    ListState* state = StateOf(list);
    const StatePin pin(state);
    // closed list answers every query with row zero
    const auto next = [&](int row) {
        row = static_cast<int>(state ? state->model.Direct(list, LVM_GETNEXTITEM, static_cast<WPARAM>(row), MAKELPARAM(LVNI_SELECTED, 0)) : ListView_GetNextItem(list, row, LVNI_SELECTED));
        return IsWindow(list) ? row : -1;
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
            std::replace_if(cell.begin(), cell.end(), [](wchar_t character) { return character == L'\t' || character == L'\r' || character == L'\n'; }, L' ');
            text.append(index ? L"\t" : L"").append(cell);
        }
    }
    return text;
}

std::vector<int> SelectedListItems(HWND list)
{
    std::vector<int> rows;
    ListState* state = StateOf(list);
    const StatePin pin(state);
    const auto send = [&](UINT message, WPARAM wparam, LPARAM lparam) {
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
        if (next <= row || !IsWindow(list))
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

bool UpdateListRows(HWND list, TextRows* shown, TextRows rows)
{
    if (!list || !shown)
    {
        return false;
    }
    const bool refill = static_cast<size_t>(ListView_GetItemCount(list)) != rows.size() || shown->size() != rows.size();
    bool changed = refill;
    if (refill)
    {
        const RedrawScope redraw(list, RDW_INVALIDATE);
        SetListRows(list, rows);
    }
    else
    {
        for (size_t row = 0; row < rows.size(); ++row)
        {
            const std::vector<std::wstring>& before = (*shown)[row];
            rows[row].resize(std::max(rows[row].size(), before.size()));
            for (size_t column = 0; column < rows[row].size(); ++column)
            {
                if (column >= before.size() || rows[row][column] != before[column])
                {
                    const int item = FindListViewItemByData(list, static_cast<LPARAM>(row));
                    ListView_SetItemText(list, item, static_cast<int>(column), const_cast<wchar_t*>(rows[row][column].c_str()));
                    changed = true;
                }
            }
        }
    }
    *shown = std::move(rows);
    // earlier sort keys decide ties, any changed cell can move a row
    if (changed)
    {
        ResortList(list);
    }
    return refill;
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
    // RedrawScope could enable painting that the caller disabled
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
    // without a mark the list extends from the focused row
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

bool SelectOnlyListRow(HWND list, int row)
{
    if (!list || row < 0 || row >= ListView_GetItemCount(list))
    {
        return false;
    }
    SelectOnly(list, row, true);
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
        if (row >= 0 && !ListView_GetItemState(list, row, LVIS_SELECTED))
        {
            SelectOnly(list, row, false);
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

void TrackListMenu(HMENU menu, HWND list, POINT screen)
{
    const HWND parent = GetParent(list);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendListRowCommands(menu, list);
    const int chosen = TrackContextMenu(menu, screen, parent);
    if (chosen != 0 && IsWindow(list) && !RunListRowCommand(list, static_cast<UINT>(chosen)))
    {
        SendMessageW(parent, WM_COMMAND, chosen, 0);
    }
}

namespace
{

void EnableListCommands(HWND dialog, HWND list, int edit, int remove)
{
    const UINT count = ListView_GetSelectedCount(list);
    for (const int id : {edit, remove})
    {
        const HWND button = GetDlgItem(dialog, id);
        const bool enabled = id == edit ? count == 1 : count > 0;
        if (button && !enabled && GetFocus() == button)
        {
            SendMessageW(dialog, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(list), TRUE);
        }
        EnableWindow(button, enabled);
    }
}

LRESULT CALLBACK ListCommandProc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR commands)
{
    const HWND list = reinterpret_cast<HWND>(id);
    const int edit = LOWORD(commands);
    const int remove = HIWORD(commands);
    if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(dialog, ListCommandProc, id);
    }
    else if (message == WM_COMMAND && LOWORD(wparam) == IDOK && lparam && GetFocus() == list && ListView_GetSelectedCount(list) > 0)
    {
        return SendMessageW(dialog, WM_COMMAND, edit, 0);
    }
    else if (message == WM_NOTIFY && reinterpret_cast<const NMHDR*>(lparam)->hwndFrom == list)
    {
        const UINT code = reinterpret_cast<const NMHDR*>(lparam)->code;
        const WORD key = code == LVN_KEYDOWN ? reinterpret_cast<const NMLVKEYDOWN*>(lparam)->wVKey : 0;
        if (code == LVN_ITEMCHANGED)
        {
            EnableListCommands(dialog, list, edit, remove);
        }
        else if (code == LVN_ITEMACTIVATE || key == VK_F2 || key == VK_DELETE)
        {
            return SendMessageW(dialog, WM_COMMAND, key == VK_DELETE ? remove : edit, 0);
        }
    }
    return DefSubclassProc(dialog, message, wparam, lparam);
}

} // namespace

void SetListCommands(HWND list, int edit, int remove)
{
    const HWND dialog = GetParent(list);
    SetWindowSubclass(dialog, ListCommandProc, reinterpret_cast<UINT_PTR>(list), MAKELONG(edit, remove));
    EnableListCommands(dialog, list, edit, remove);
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

} // namespace win32ui
