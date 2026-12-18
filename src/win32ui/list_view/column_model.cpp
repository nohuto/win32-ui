// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/list_view/column_model_internal.h"

#include <algorithm>
#include <climits>
#include <cstring>
#include <cwchar>

namespace win32ui
{

namespace
{

bool OwnerData(HWND list)
{
    return (GetWindowLongPtrW(list, GWL_STYLE) & LVS_OWNERDATA) != 0;
}

}

// a header reports no length and may point pszText at its own copy instead of filling the buffer
std::wstring HeaderText(HWND header, int index, std::wstring_view fallback)
{
    constexpr size_t kMaxTitle = size_t{1} << 20;
    wchar_t first[64];
    std::vector<wchar_t> grown;
    wchar_t* buffer = first;
    size_t size = std::size(first);
    for (;;)
    {
        HDITEMW item = {};
        item.mask = HDI_TEXT;
        item.pszText = buffer;
        item.cchTextMax = static_cast<int>(size);
        if (!Header_GetItem(header, index, &item))
        {
            return std::wstring(fallback);
        }
        if (item.pszText != buffer)
        {
            return item.pszText && item.pszText != LPSTR_TEXTCALLBACKW ? item.pszText : L"";
        }
        const size_t length = wcsnlen(buffer, size);
        if (length + 1 < size || size >= kMaxTitle)
        {
            return std::wstring(buffer, length);
        }
        grown.resize(size * 2);
        buffer = grown.data();
        size = grown.size();
    }
}

// subclass above the list can send its own messages first, only this exact call passes untranslated
LRESULT ColumnModel::Native(HWND list, UINT message, WPARAM wparam, LPARAM lparam)
{
    const Pending outer = pending_;
    pending_ = {message, wparam, lparam};
    const LRESULT result = SendMessageW(list, message, wparam, lparam);
    if (IsWindow(list))
    {
        pending_ = outer;
    }
    return result;
}

// class procedure past the subclass layers, only on the list thread
LRESULT ColumnModel::Direct(HWND list, UINT message, WPARAM wparam, LPARAM lparam) const
{
    return Local() ? CallWindowProcW(native_, list, message, wparam, lparam) : SendMessageW(list, message, wparam, lparam);
}

bool ColumnModel::Local() const
{
    return native_ && thread_ == GetCurrentThreadId();
}

bool ColumnModel::TakeNative(UINT message, WPARAM wparam, LPARAM lparam)
{
    if (pending_.message == 0 || pending_.message != message || pending_.wparam != wparam || pending_.lparam != lparam)
    {
        return false;
    }
    pending_ = {};
    return true;
}

bool ColumnModel::IsRawNotify(const NMHDR* header) const
{
    return raw_notify_ && raw_notify_ == header;
}

void ColumnModel::Rebuild()
{
    positions_.assign(columns_.size(), -1);
    subitems_.clear();
    for (size_t index = 0; index < columns_.size(); ++index)
    {
        if (columns_[index].shown)
        {
            positions_[index] = static_cast<int>(subitems_.size());
            subitems_.push_back(static_cast<int>(index));
        }
    }
}

void ColumnModel::Load(HWND list)
{
    native_ = reinterpret_cast<WNDPROC>(GetClassLongPtrW(list, GCLP_WNDPROC));
    thread_ = GetWindowThreadProcessId(list, nullptr);
    HWND header = ListView_GetHeader(list);
    const int count = header ? Header_GetItemCount(header) : 0;
    if (count <= 0 || !columns_.empty())
    {
        return;
    }
    columns_.resize(static_cast<size_t>(count));
    for (int position = 0; position < count; ++position)
    {
        LVCOLUMNW item = {};
        item.mask = LVCF_FMT | LVCF_WIDTH;
        const bool read = Native(list, LVM_GETCOLUMNW, static_cast<WPARAM>(position), reinterpret_cast<LPARAM>(&item)) != 0;
        Column& column = columns_[static_cast<size_t>(position)];
        column.title = HeaderText(header, position);
        if (!IsWindow(list))
        {
            return;
        }
        if (read)
        {
            column.format = item.fmt;
            column.width = item.cx;
        }
    }
    order_.resize(static_cast<size_t>(count));
    const bool ordered = Native(list, LVM_GETCOLUMNORDERARRAY, static_cast<WPARAM>(count), reinterpret_cast<LPARAM>(order_.data())) != 0;
    if (!IsWindow(list))
    {
        return;
    }
    if (!ordered)
    {
        for (int index = 0; index < count; ++index)
        {
            order_[static_cast<size_t>(index)] = index;
        }
    }
    Rebuild();
    for (int subitem = count - 1; subitem > 0; --subitem)
    {
        if (columns_[static_cast<size_t>(subitem)].width == 0)
        {
            Hide(list, subitem);
        }
    }
}

int ColumnModel::Count() const
{
    return static_cast<int>(columns_.size());
}

bool ColumnModel::AnyHidden() const
{
    return subitems_.size() != columns_.size();
}

int ColumnModel::Position(int subitem) const
{
    if (subitem < 0 || static_cast<size_t>(subitem) >= positions_.size())
    {
        return subitem;
    }
    return positions_[static_cast<size_t>(subitem)];
}

void ColumnModel::Reconcile(HWND list, int first_width)
{
    for (int subitem = Count() - 1; subitem >= 0; --subitem)
    {
        const int position = Position(subitem);
        if (position < 0)
        {
            continue;
        }
        const LRESULT width = Native(list, LVM_GETCOLUMNWIDTH, static_cast<WPARAM>(position), 0);
        if (!IsWindow(list))
        {
            return;
        }
        if (width > 0)
        {
            continue;
        }
        if (subitem == 0)
        {
            Native(list, LVM_SETCOLUMNWIDTH, 0, MAKELPARAM(std::clamp(first_width, 1, SHRT_MAX), 0));
        }
        else
        {
            Hide(list, subitem);
        }
    }
}

int ColumnModel::InsertPosition(int subitem) const
{
    const size_t end = std::min(static_cast<size_t>(std::max(subitem, 0)), columns_.size());
    return static_cast<int>(std::count_if(columns_.begin(), columns_.begin() + static_cast<std::ptrdiff_t>(end), [](const Column& column) { return column.shown; }));
}

int ColumnModel::Subitem(int position) const
{
    if (position < 0)
    {
        return position;
    }
    if (static_cast<size_t>(position) < subitems_.size())
    {
        return subitems_[static_cast<size_t>(position)];
    }
    return static_cast<int>(columns_.size()) + position - static_cast<int>(subitems_.size());
}

std::wstring ColumnModel::Title(int subitem) const
{
    return subitem >= 0 && static_cast<size_t>(subitem) < columns_.size() ? columns_[static_cast<size_t>(subitem)].title : std::wstring();
}

void ColumnModel::RecordSort(int subitem, int bits)
{
    for (size_t index = 0; index < columns_.size(); ++index)
    {
        columns_[index].sort = static_cast<int>(index) == subitem ? bits : 0;
    }
}

// user drags reorder native columns, hidden ones keep their place between them
void ColumnModel::SyncOrder(HWND list)
{
    std::vector<int> native(subitems_.size());
    if (native.empty() || !Native(list, LVM_GETCOLUMNORDERARRAY, native.size(), reinterpret_cast<LPARAM>(native.data())) || !IsWindow(list))
    {
        return;
    }
    size_t next = 0;
    for (int& subitem : order_)
    {
        if (columns_[static_cast<size_t>(subitem)].shown && next < native.size())
        {
            subitem = Subitem(native[next++]);
        }
    }
}

void ColumnModel::ApplyOrder(HWND list)
{
    std::vector<int> native;
    for (const int subitem : order_)
    {
        if (columns_[static_cast<size_t>(subitem)].shown)
        {
            native.push_back(Position(subitem));
        }
    }
    if (!native.empty())
    {
        Native(list, LVM_SETCOLUMNORDERARRAY, native.size(), reinterpret_cast<LPARAM>(native.data()));
    }
}

bool ColumnModel::Hide(HWND list, int subitem)
{
    Column& column = columns_[static_cast<size_t>(subitem)];
    if (!column.shown)
    {
        return true;
    }
    SyncOrder(list);
    // a subclass can destroy the list during a native call
    if (!IsWindow(list))
    {
        return false;
    }
    const int position = Position(subitem);
    const int width = static_cast<int>(Native(list, LVM_GETCOLUMNWIDTH, static_cast<WPARAM>(position), 0));
    if (!IsWindow(list))
    {
        return false;
    }
    column.width = width > 0 ? width : column.width;
    HDITEMW header_item = {};
    header_item.mask = HDI_FORMAT;
    HWND header = ListView_GetHeader(list);
    if (header && Header_GetItem(header, position, &header_item))
    {
        // format change can clear the arrow first, the recorded sort stays then
        if (const int sort = header_item.fmt & (HDF_SORTUP | HDF_SORTDOWN))
        {
            column.sort = sort;
        }
        // HDM_SETITEMW can rename a shown column past the model
        column.title = HeaderText(header, position, column.title);
    }
    decltype(column.texts) texts;
    if (!OwnerData(list))
    {
        // native list drops the text of a deleted column, kept by item id, callback cells stay out and ask the parent
        const int rows = static_cast<int>(Direct(list, LVM_GETITEMCOUNT, 0, 0));
        std::vector<wchar_t> buffer(1024);
        for (int row = 0; row < rows; ++row)
        {
            for (;;)
            {
                LVITEMW item = {};
                item.mask = LVIF_TEXT | LVIF_NORECOMPUTE;
                item.iItem = row;
                item.iSubItem = position;
                item.pszText = buffer.data();
                item.cchTextMax = static_cast<int>(buffer.size());
                if (!Direct(list, LVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&item)))
                {
                    return false;
                }
                if (item.pszText == LPSTR_TEXTCALLBACKW)
                {
                    break;
                }
                // list may point at its own copy instead of filling the buffer
                const bool own = item.pszText != buffer.data();
                const size_t length = own ? (item.pszText ? std::wcslen(item.pszText) : 0) : wcsnlen_s(buffer.data(), buffer.size());
                if (own || length + 1 < buffer.size())
                {
                    const UINT id = static_cast<UINT>(Direct(list, LVM_MAPINDEXTOID, static_cast<WPARAM>(row), 0));
                    texts.try_emplace(id, item.pszText ? item.pszText : L"", length);
                    break;
                }
                buffer.resize(buffer.size() * 2);
            }
        }
    }
    const bool deleted = Native(list, LVM_DELETECOLUMN, static_cast<WPARAM>(position), 0) != 0;
    if (!deleted || !IsWindow(list))
    {
        return false;
    }
    // pending cells have no native copy, merge keeps them over the snapshot
    column.texts.merge(texts);
    column.shown = false;
    Rebuild();
    ApplyOrder(list);
    return true;
}

bool ColumnModel::RestoreTexts(HWND list, int subitem, bool rollback)
{
    Column& column = columns_[static_cast<size_t>(subitem)];
    const int position = Position(subitem);
    // LVM_MAPIDTOINDEX searches the rows linearly, walking the rows once keeps this O(n)
    const int rows = column.texts.empty() ? 0 : static_cast<int>(Direct(list, LVM_GETITEMCOUNT, 0, 0));
    std::vector<UINT> written;
    for (int row = 0; row < rows && written.size() < column.texts.size(); ++row)
    {
        const UINT id = static_cast<UINT>(Direct(list, LVM_MAPINDEXTOID, static_cast<WPARAM>(row), 0));
        const auto entry = column.texts.find(id);
        if (entry == column.texts.end())
        {
            continue;
        }
        LVITEMW text = {};
        text.iSubItem = position;
        text.pszText = entry->second.data();
        if (!Direct(list, LVM_SETITEMTEXTW, static_cast<WPARAM>(row), reinterpret_cast<LPARAM>(&text)))
        {
            if (rollback && Direct(list, LVM_DELETECOLUMN, static_cast<WPARAM>(position), 0))
            {
                column.shown = false;
                Rebuild();
            }
            else
            {
                for (const UINT done : written)
                {
                    column.texts.erase(done);
                }
            }
            return false;
        }
        written.push_back(id);
    }
    column.texts.clear();
    return true;
}

bool ColumnModel::Show(HWND list, int subitem, int width)
{
    Column& column = columns_[static_cast<size_t>(subitem)];
    SyncOrder(list);
    if (!IsWindow(list))
    {
        return false;
    }
    const int position = InsertPosition(subitem);
    LVCOLUMNW item = {};
    item.mask = LVCF_TEXT | LVCF_FMT | LVCF_WIDTH | LVCF_SUBITEM;
    item.pszText = column.title.data();
    item.fmt = column.format;
    item.cx = width > 0 ? width : std::max(column.width, 1);
    item.iSubItem = subitem;
    if (Native(list, LVM_INSERTCOLUMNW, static_cast<WPARAM>(position), reinterpret_cast<LPARAM>(&item)) < 0 || !IsWindow(list))
    {
        return false;
    }
    column.shown = true;
    Rebuild();
    const bool restored = RestoreTexts(list, subitem, true);
    if (!column.shown)
    {
        return false;
    }
    if (column.sort)
    {
        HWND header = ListView_GetHeader(list);
        HDITEMW header_item = {};
        header_item.mask = HDI_FORMAT;
        if (header && Header_GetItem(header, position, &header_item))
        {
            header_item.fmt = (header_item.fmt & ~(HDF_SORTUP | HDF_SORTDOWN)) | column.sort;
            Header_SetItem(header, position, &header_item);
        }
    }
    if (width < 0)
    {
        Native(list, LVM_SETCOLUMNWIDTH, static_cast<WPARAM>(position), width);
    }
    if (!IsWindow(list))
    {
        return false;
    }
    ApplyOrder(list);
    return restored;
}

bool ColumnModel::HiddenText(HWND list, UINT message, LVITEMW* item, LRESULT* result)
{
    Column& column = columns_[static_cast<size_t>(item->iSubItem)];
    const bool set = message == LVM_SETITEMTEXTW || message == LVM_SETITEMW;
    const int row = item->iItem;
    if (set)
    {
        if (row < 0 || row >= static_cast<int>(Direct(list, LVM_GETITEMCOUNT, 0, 0)) || OwnerData(list))
        {
            *result = FALSE;
            return true;
        }
        if (message == LVM_SETITEMW && !(item->mask & LVIF_TEXT))
        {
            *result = TRUE;
            return true;
        }
        const UINT id = static_cast<UINT>(Direct(list, LVM_MAPINDEXTOID, static_cast<WPARAM>(row), 0));
        if (item->pszText == LPSTR_TEXTCALLBACKW)
        {
            column.texts.erase(id);
        }
        else
        {
            column.texts[id] = item->pszText ? item->pszText : L"";
        }
        *result = TRUE;
        return true;
    }
    // the list checks the row, a caller can leave the fields it does not ask for uninitialized
    LVITEMW fields = {};
    if (message == LVM_GETITEMW)
    {
        std::memcpy(&fields, item, sizeof(fields));
    }
    const UINT asked = fields.mask;
    fields.mask = (asked & ~static_cast<UINT>(LVIF_TEXT | LVIF_IMAGE)) | (OwnerData(list) ? 0 : LVIF_PARAM);
    fields.iItem = row;
    fields.iSubItem = 0;
    if (!Direct(list, LVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&fields)) || !IsWindow(list))
    {
        *result = FALSE;
        return true;
    }
    const LPARAM row_param = fields.mask & LVIF_PARAM ? fields.lParam : 0;
    if (message == LVM_GETITEMW)
    {
        if (!(asked & LVIF_PARAM))
        {
            std::memcpy(&fields.lParam, &item->lParam, sizeof(fields.lParam));
        }
        if (asked & LVIF_IMAGE)
        {
            fields.iImage = I_IMAGECALLBACK;
        }
        fields.mask = asked;
        fields.iSubItem = item->iSubItem;
        std::memcpy(item, &fields, sizeof(fields));
    }
    if (message == LVM_GETITEMW && !(item->mask & LVIF_TEXT))
    {
        *result = TRUE;
        return true;
    }
    const auto found = OwnerData(list) ? column.texts.end() : column.texts.find(static_cast<UINT>(Direct(list, LVM_MAPINDEXTOID, static_cast<WPARAM>(row), 0)));
    if (found == column.texts.end() && message == LVM_GETITEMW && (item->mask & LVIF_NORECOMPUTE))
    {
        item->pszText = LPSTR_TEXTCALLBACKW;
        *result = TRUE;
        return true;
    }
    if (!item->pszText || item->cchTextMax <= 0)
    {
        *result = 0;
        return true;
    }
    std::wstring text;
    if (found != column.texts.end())
    {
        text = found->second;
    }
    else
    {
        NMLVDISPINFOW info = {};
        info.hdr.hwndFrom = list;
        info.hdr.idFrom = static_cast<UINT_PTR>(GetDlgCtrlID(list));
        info.hdr.code = LVN_GETDISPINFOW;
        info.item.mask = LVIF_TEXT;
        info.item.iItem = row;
        info.item.iSubItem = item->iSubItem;
        info.item.lParam = row_param;
        info.item.pszText = item->pszText;
        info.item.cchTextMax = item->cchTextMax;
        item->pszText[0] = L'\0';
        const NMHDR* outer = raw_notify_;
        raw_notify_ = &info.hdr;
        SendMessageW(GetParent(list), WM_NOTIFY, info.hdr.idFrom, reinterpret_cast<LPARAM>(&info));
        if (!IsWindow(list))
        {
            *result = 0;
            return true;
        }
        raw_notify_ = outer;
        if (info.item.pszText && info.item.pszText != LPSTR_TEXTCALLBACKW)
        {
            text = info.item.pszText;
        }
        const size_t subitem = static_cast<size_t>(item->iSubItem);
        if ((info.item.mask & LVIF_DI_SETITEM) && !OwnerData(list) && subitem < columns_.size() && !columns_[subitem].shown)
        {
            columns_[subitem].texts[static_cast<UINT>(Direct(list, LVM_MAPINDEXTOID, static_cast<WPARAM>(row), 0))] = text;
        }
    }
    const size_t length = std::min(text.size(), static_cast<size_t>(item->cchTextMax - 1));
    std::wmemcpy(item->pszText, text.data(), length);
    item->pszText[length] = L'\0';
    *result = message == LVM_GETITEMW ? TRUE : static_cast<LRESULT>(length);
    return true;
}

bool ColumnModel::Translate(HWND list, UINT message, WPARAM wparam, LPARAM lparam, LRESULT* result)
{
    const int index = static_cast<int>(wparam);
    const bool known = index >= 0 && static_cast<size_t>(index) < columns_.size();
    switch (message)
    {
    case LVM_INSERTCOLUMNW:
        {
            auto* item = reinterpret_cast<LVCOLUMNW*>(lparam);
            if (!item)
            {
                return false;
            }
            const int subitem = std::clamp(index, 0, Count());
            SyncOrder(list);
            Column column;
            if ((item->mask & LVCF_TEXT) && item->pszText)
            {
                column.title = item->pszText;
            }
            column.format = item->mask & LVCF_FMT ? item->fmt : LVCFMT_LEFT;
            column.width = item->mask & LVCF_WIDTH ? item->cx : 0;
            column.shown = subitem == 0 || !(item->mask & LVCF_WIDTH) || item->cx != 0;
            LVCOLUMNW native = *item;
            native.mask &= ~static_cast<UINT>(LVCF_ORDER);
            if (column.shown && Native(list, LVM_INSERTCOLUMNW, static_cast<WPARAM>(InsertPosition(subitem)), reinterpret_cast<LPARAM>(&native)) < 0)
            {
                *result = -1;
                return true;
            }
            columns_.insert(columns_.begin() + subitem, std::move(column));
            for (int& entry : order_)
            {
                entry += entry >= subitem ? 1 : 0;
            }
            const int slot = item->mask & LVCF_ORDER ? item->iOrder : subitem;
            order_.insert(order_.begin() + std::clamp<std::ptrdiff_t>(slot, 0, static_cast<std::ptrdiff_t>(order_.size())), subitem);
            Rebuild();
            ApplyOrder(list);
            *result = subitem;
            return true;
        }
    case LVM_DELETECOLUMN:
        {
            if (!known)
            {
                return false;
            }
            SyncOrder(list);
            if (columns_[static_cast<size_t>(index)].shown && !Native(list, LVM_DELETECOLUMN, static_cast<WPARAM>(Position(index)), 0))
            {
                *result = FALSE;
                return true;
            }
            columns_.erase(columns_.begin() + index);
            std::erase(order_, index);
            for (int& entry : order_)
            {
                entry -= entry > index ? 1 : 0;
            }
            Rebuild();
            // new first column holds the item text and must be in place
            if (!columns_.empty() && !columns_[0].shown)
            {
                Show(list, 0, 0);
            }
            *result = TRUE;
            return true;
        }
    case LVM_GETCOLUMNWIDTH:
        if (!known)
        {
            return false;
        }
        *result = columns_[static_cast<size_t>(index)].shown ? Native(list, message, static_cast<WPARAM>(Position(index)), lparam) : 0;
        return true;
    case LVM_SETCOLUMNWIDTH:
        {
            if (!known)
            {
                return false;
            }
            const int width = static_cast<int>(static_cast<short>(LOWORD(lparam)));
            Column& column = columns_[static_cast<size_t>(index)];
            if (width == 0)
            {
                *result = index == 0 || Hide(list, index);
                return true;
            }
            if (!column.shown)
            {
                *result = Show(list, index, width);
                return true;
            }
            if (!column.texts.empty() && !RestoreTexts(list, index, false))
            {
                *result = FALSE;
                return true;
            }
            *result = Native(list, message, static_cast<WPARAM>(Position(index)), lparam);
            return true;
        }
    case LVM_GETCOLUMNW:
    case LVM_SETCOLUMNW:
        {
            auto* item = reinterpret_cast<LVCOLUMNW*>(lparam);
            if (!known || !item)
            {
                return false;
            }
            Column& column = columns_[static_cast<size_t>(index)];
            if (message == LVM_SETCOLUMNW)
            {
                const bool hide = (item->mask & LVCF_WIDTH) && item->cx == 0 && index != 0;
                const bool show = (item->mask & LVCF_WIDTH) && item->cx != 0;
                if (column.shown && show && !column.texts.empty() && !RestoreTexts(list, index, false))
                {
                    *result = FALSE;
                    return true;
                }
                if ((item->mask & LVCF_TEXT) && item->pszText)
                {
                    column.title = item->pszText;
                }
                if (item->mask & LVCF_FMT)
                {
                    column.format = item->fmt;
                }
                if (item->mask & LVCF_ORDER)
                {
                    SyncOrder(list);
                    std::erase(order_, index);
                    order_.insert(order_.begin() + std::clamp<std::ptrdiff_t>(item->iOrder, 0, static_cast<std::ptrdiff_t>(order_.size())), index);
                }
                if (column.shown)
                {
                    LVCOLUMNW native = *item;
                    native.mask &= ~static_cast<UINT>(LVCF_ORDER);
                    if ((native.mask & LVCF_WIDTH) && native.cx == 0)
                    {
                        native.mask &= ~static_cast<UINT>(LVCF_WIDTH);
                    }
                    *result = Native(list, message, static_cast<WPARAM>(Position(index)), reinterpret_cast<LPARAM>(&native));
                    if (hide && !Hide(list, index))
                    {
                        *result = FALSE;
                    }
                }
                else
                {
                    *result = !show || Show(list, index, item->cx);
                }
                if (item->mask & LVCF_ORDER)
                {
                    ApplyOrder(list);
                }
                return true;
            }
            if (column.shown)
            {
                *result = Native(list, message, static_cast<WPARAM>(Position(index)), lparam);
            }
            else
            {
                if ((item->mask & LVCF_TEXT) && item->pszText && item->cchTextMax > 0)
                {
                    wcsncpy_s(item->pszText, static_cast<size_t>(item->cchTextMax), column.title.c_str(), _TRUNCATE);
                }
                if (item->mask & LVCF_FMT)
                {
                    item->fmt = column.format;
                }
                if (item->mask & LVCF_WIDTH)
                {
                    item->cx = 0;
                }
                *result = TRUE;
            }
            if (item->mask & LVCF_SUBITEM)
            {
                item->iSubItem = index;
            }
            if (item->mask & LVCF_ORDER)
            {
                SyncOrder(list);
                item->iOrder = static_cast<int>(std::find(order_.begin(), order_.end(), index) - order_.begin());
            }
            return true;
        }
    case LVM_GETCOLUMNORDERARRAY:
    case LVM_SETCOLUMNORDERARRAY:
        {
            auto* order = reinterpret_cast<int*>(lparam);
            if (!order || columns_.empty() || static_cast<size_t>(index) != columns_.size())
            {
                return false;
            }
            if (message == LVM_GETCOLUMNORDERARRAY)
            {
                SyncOrder(list);
                std::copy(order_.begin(), order_.end(), order);
                *result = TRUE;
                return true;
            }
            std::vector<int> wanted(order, order + index);
            std::vector<int> sorted = wanted;
            std::sort(sorted.begin(), sorted.end());
            for (int expected = 0; expected < index; ++expected)
            {
                if (sorted[static_cast<size_t>(expected)] != expected)
                {
                    *result = FALSE;
                    return true;
                }
            }
            order_ = std::move(wanted);
            ApplyOrder(list);
            *result = TRUE;
            return true;
        }
    case LVM_GETITEMTEXTW:
    case LVM_SETITEMTEXTW:
    case LVM_GETITEMW:
    case LVM_SETITEMW:
        {
            auto* item = reinterpret_cast<LVITEMW*>(lparam);
            if (!item || item->iSubItem <= 0 || static_cast<size_t>(item->iSubItem) >= columns_.size())
            {
                return false;
            }
            Column& column = columns_[static_cast<size_t>(item->iSubItem)];
            const bool edit = message == LVM_SETITEMTEXTW || (message == LVM_SETITEMW && (item->mask & LVIF_TEXT));
            if (!AnyHidden() && (!edit || column.texts.empty()))
            {
                return false;
            }
            if (message == LVM_GETITEMTEXTW || message == LVM_SETITEMTEXTW)
            {
                item->iItem = index;
            }
            if (!column.shown)
            {
                return HiddenText(list, message, item, result);
            }
            const int subitem = item->iSubItem;
            item->iSubItem = Position(subitem);
            *result = Native(list, message, wparam, lparam);
            item->iSubItem = subitem;
            if (*result && edit && !column.texts.empty())
            {
                column.texts.erase(static_cast<UINT>(Direct(list, LVM_MAPINDEXTOID, static_cast<WPARAM>(item->iItem), 0)));
            }
            return true;
        }
    case LVM_GETSUBITEMRECT:
        {
            auto* rect = reinterpret_cast<RECT*>(lparam);
            if (!rect || rect->top <= 0 || static_cast<size_t>(rect->top) >= columns_.size() || !AnyHidden())
            {
                return false;
            }
            const int position = Position(rect->top);
            if (position < 0)
            {
                *result = FALSE;
                return true;
            }
            rect->top = position;
            *result = Native(list, message, wparam, lparam);
            return true;
        }
    case LVM_SUBITEMHITTEST:
        {
            auto* hit = reinterpret_cast<LVHITTESTINFO*>(lparam);
            if (!hit || !AnyHidden())
            {
                return false;
            }
            *result = Native(list, message, wparam, lparam);
            hit->iSubItem = Subitem(hit->iSubItem);
            return true;
        }
    case LVM_DELETEALLITEMS:
    case LVM_DELETEITEM:
        {
            if (std::ranges::none_of(columns_, [](const Column& column) { return !column.texts.empty(); }))
            {
                return false;
            }
            const UINT id = message == LVM_DELETEITEM ? static_cast<UINT>(Direct(list, LVM_MAPINDEXTOID, wparam, 0)) : 0;
            // a rejected delete keeps the row, and the saved cells are its only copy
            *result = Native(list, message, wparam, lparam);
            if (!*result)
            {
                return true;
            }
            for (Column& column : columns_)
            {
                if (message == LVM_DELETEALLITEMS)
                {
                    column.texts.clear();
                }
                else
                {
                    column.texts.erase(id);
                }
            }
            return true;
        }
    default:
        return false;
    }
}

int* ColumnModel::NotifySubitem(NMHDR* header)
{
    switch (header->code)
    {
    case LVN_GETDISPINFOW:
    case LVN_SETDISPINFOW:
    case LVN_BEGINLABELEDITW:
    case LVN_ENDLABELEDITW:
        return &reinterpret_cast<NMLVDISPINFOW*>(header)->item.iSubItem;
    case NM_CUSTOMDRAW:
        return &reinterpret_cast<NMLVCUSTOMDRAW*>(header)->iSubItem;
    case LVN_COLUMNCLICK:
    case LVN_ITEMCHANGING:
    case LVN_ITEMCHANGED:
    case LVN_INSERTITEM:
    case LVN_DELETEITEM:
    case LVN_BEGINDRAG:
    case LVN_BEGINRDRAG:
    case LVN_HOTTRACK:
        return &reinterpret_cast<NMLISTVIEW*>(header)->iSubItem;
    case NM_CLICK:
    case NM_DBLCLK:
    case NM_RCLICK:
    case NM_RDBLCLK:
    case LVN_ITEMACTIVATE:
        return &reinterpret_cast<NMITEMACTIVATE*>(header)->iSubItem;
    case LVN_GETINFOTIPW:
        return &reinterpret_cast<NMLVGETINFOTIPW*>(header)->iSubItem;
    default:
        return nullptr;
    }
}

}
