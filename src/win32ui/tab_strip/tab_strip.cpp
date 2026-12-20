// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/tab_strip/tab_strip.h"

#include "win32ui/accessible_name.h"
#include "win32ui/dialog/dialog_layout.h"
#include "win32ui/dialog/dialog_layout_internal.h"
#include "win32ui/focus.h"
#include "win32ui/gdi/buffered_paint.h"
#include "win32ui/gdi/fonts.h"
#include "win32ui/gdi/gdi_cache.h"
#include "win32ui/handle_owner.h"
#include "win32ui/text/text.h"
#include "win32ui/theme/palette.h"
#include "win32ui/window_metrics.h"

#include <commctrl.h>
#include <oleacc.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cwchar>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace win32ui
{

namespace
{

constexpr UINT_PTR kTabSubclassId = 1;
// button tabs have their own gaps, so use little padding
constexpr int kPadXDip = 10;
constexpr int kPadYDip = 2;
constexpr int kCloseDip = 14;
constexpr int kCloseGapDip = 6;
constexpr int kRowMinDip = 24;
constexpr int kTipMaxWidthDip = 600;
constexpr size_t kMaxLabel = 32768;

struct TabState
{
    const TabStripHooks* hooks = nullptr;
    int pins = 1;
    int hot = -1;
    int close_hot = -1;
    int close_down = -1;
    bool tracking = false;
    std::array<int, 5> fit_inputs = {};
    int fit_height = 0;
    int row_height = 0;
    UniqueImageList close_room;
    int close_room_width = 0;
    bool installing = false;
    bool rerun = false;
    HWND tip = nullptr;
    int tip_tools = 0;
    std::wstring tip_text;
    LPARAM tab_changes = 0;
    std::shared_ptr<TabState*> accessible_link;
};

UINT CloseMessage()
{
    static const UINT message = RegisterWindowMessageW(L"win32ui.TabStripClose");
    return message;
}

LRESULT CALLBACK TabProc(HWND strip, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR data);

TabState* StateOf(HWND strip)
{
    DWORD_PTR data = 0;
    return strip && GetWindowSubclass(strip, TabProc, kTabSubclassId, &data) ? reinterpret_cast<TabState*>(data) : nullptr;
}

// the control may return its own text instead of filling the buffer
std::wstring_view TabText(HWND strip, int index, std::wstring* buffer)
{
    if (buffer->size() < 256)
    {
        buffer->assign(256, L'\0');
    }
    for (;;)
    {
        TCITEMW item = {};
        item.mask = TCIF_TEXT;
        item.pszText = buffer->data();
        item.cchTextMax = static_cast<int>(buffer->size());
        if (!TabCtrl_GetItem(strip, index, &item) || !item.pszText)
        {
            return {};
        }
        // native control truncates labels to the supplied buffer
        const size_t length = wcsnlen(item.pszText, buffer->size());
        if (length + 1 < buffer->size() || buffer->size() >= kMaxLabel)
        {
            return std::wstring_view(item.pszText, length);
        }
        buffer->assign(buffer->size() * 2, L'\0');
    }
}

bool CanClose(const TabState* state, int index)
{
    return state->hooks && state->hooks->close && (!state->hooks->closable || state->hooks->closable(state->hooks->context, index));
}

bool CloseRect(HWND strip, const TabState* state, int index, RECT* rect)
{
    RECT item = {};
    if (index < 0 || !CanClose(state, index) || !TabCtrl_GetItemRect(strip, index, &item))
    {
        return false;
    }
    const UINT dpi = WindowDpi(strip);
    const int height = item.bottom - item.top;
    const int size = std::min(Scale(kCloseDip, dpi), std::max(Scale(8, dpi), height - Scale(6, dpi)));
    rect->right = item.right - Scale(kCloseGapDip, dpi);
    rect->left = rect->right - size;
    rect->top = item.top + (height - size) / 2;
    rect->bottom = rect->top + size;
    return rect->left < rect->right;
}

// padding applies to every tab, so the x space comes from an item image
void ReserveCloseRoom(HWND strip, TabState* state, UINT dpi)
{
    // tab control adds the image width plus the horizontal padding
    const int width = std::max(1, Scale(kCloseDip + 2 * kCloseGapDip, dpi) - 2 * Scale(kPadXDip, dpi));
    if (!state->close_room || state->close_room_width != width)
    {
        UniqueImageList images(ImageList_Create(width, 1, ILC_COLOR32, 1, 0));
        if (!images || !ImageList_SetImageCount(images.get(), 1))
        {
            return;
        }
        TabCtrl_SetImageList(strip, images.get());
        if (TabCtrl_GetImageList(strip) != images.get())
        {
            return;
        }
        state->close_room = std::move(images);
        state->close_room_width = width;
    }
    const int count = TabCtrl_GetItemCount(strip);
    for (int index = 0; index < count; ++index)
    {
        TCITEMW item = {};
        item.mask = TCIF_IMAGE;
        item.iImage = CanClose(state, index) ? 0 : -1;
        TabCtrl_SetItem(strip, index, &item);
    }
}

RECT LabelRect(HWND strip, const TabState* state, int index, const RECT& item)
{
    const UINT dpi = WindowDpi(strip);
    RECT close = {};
    RECT text = item;
    text.left += Scale(kPadXDip, dpi);
    text.right = CloseRect(strip, state, index, &close) ? std::max(text.left, close.left - Scale(kCloseGapDip, dpi)) : item.right - Scale(kPadXDip, dpi);
    return text;
}

std::wstring ClippedLabel(HWND strip, const TabState* state, int index)
{
    // a font callback can rename or resize the strip, so geometry follows it
    const HFONT font = reinterpret_cast<HFONT>(SendMessageW(strip, WM_GETFONT, 0, 0));
    RECT item = {};
    if (!TabCtrl_GetItemRect(strip, index, &item))
    {
        return {};
    }
    const RECT text = LabelRect(strip, state, index, item);
    std::wstring label;
    label.assign(TabText(strip, index, &label));
    SIZE size = {};
    HDC dc = GetDC(strip);
    const HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
    GetTextExtentPoint32W(dc, label.data(), static_cast<int>(label.size()), &size);
    if (old)
    {
        SelectObject(dc, old);
    }
    ReleaseDC(strip, dc);
    RECT client = {};
    GetClientRect(strip, &client);
    const LONG visible = std::min(text.right, client.right) - std::max(text.left, client.left);
    return size.cx > visible ? std::move(label) : std::wstring();
}

void SyncTips(HWND strip, TabState* state)
{
    if (!state->tip)
    {
        return;
    }
    const int count = TabCtrl_GetItemCount(strip);
    TTTOOLINFOW tool = {sizeof(tool)};
    tool.hwnd = strip;
    for (int index = 0; index < std::max(count, state->tip_tools); ++index)
    {
        tool.uId = static_cast<UINT_PTR>(index);
        if (index >= count)
        {
            SendMessageW(state->tip, TTM_DELTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
            continue;
        }
        TabCtrl_GetItemRect(strip, index, &tool.rect);
        if (index < state->tip_tools)
        {
            SendMessageW(state->tip, TTM_NEWTOOLRECTW, 0, reinterpret_cast<LPARAM>(&tool));
            continue;
        }
        tool.uFlags = TTF_SUBCLASS;
        tool.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(state->tip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
    }
    state->tip_tools = count;
}

class TabAccessible final : public IAccessible
{
  public:
    TabAccessible(HWND strip, UniqueCom<IAccessible> standard, std::shared_ptr<TabState*> link)
        : strip_(strip), standard_(std::move(standard)), link_(std::move(link))
    {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** object) override
    {
        if (!object)
        {
            return E_POINTER;
        }
        *object = id == IID_IUnknown || id == IID_IDispatch || id == IID_IAccessible ? static_cast<IAccessible*>(this) : nullptr;
        if (!*object)
        {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return static_cast<ULONG>(InterlockedIncrement(&references_));
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG left = InterlockedDecrement(&references_);
        if (left == 0)
        {
            delete this;
        }
        return static_cast<ULONG>(left);
    }

    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* count) override
    {
        if (count)
        {
            *count = 0;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS*, VARIANT*, EXCEPINFO*, UINT*) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE get_accParent(IDispatch** parent) override
    {
        return Connected() ? standard_.get()->get_accParent(parent) : CO_E_OBJNOTCONNECTED;
    }

    HRESULT STDMETHODCALLTYPE get_accChildCount(long* count) override
    {
        TabState* state = *link_;
        if (!state)
        {
            return CO_E_OBJNOTCONNECTED;
        }
        if (!count)
        {
            return E_POINTER;
        }
        const StatePin pin(state);
        SnapshotCloses(state);
        *count = tab_count_ + static_cast<long>(closes_.size());
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accChild(VARIANT child, IDispatch** dispatch) override
    {
        if (!Connected())
        {
            return CO_E_OBJNOTCONNECTED;
        }
        if (CloseIndex(child) < 0)
        {
            return standard_.get()->get_accChild(child, dispatch);
        }
        *dispatch = nullptr;
        return S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE get_accName(VARIANT child, BSTR* name) override
    {
        if (!Connected())
        {
            return CO_E_OBJNOTCONNECTED;
        }
        if (CloseIndex(child) < 0)
        {
            return standard_.get()->get_accName(child, name);
        }
        *name = SysAllocString(Text(L"Close Tab"));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accValue(VARIANT child, BSTR* value) override
    {
        if (!Connected())
        {
            return CO_E_OBJNOTCONNECTED;
        }
        return CloseIndex(child) < 0 ? standard_.get()->get_accValue(child, value) : Nothing(value);
    }

    HRESULT STDMETHODCALLTYPE get_accDescription(VARIANT child, BSTR* description) override
    {
        if (!Connected())
        {
            return CO_E_OBJNOTCONNECTED;
        }
        const int index = CloseIndex(child);
        if (index < 0)
        {
            return standard_.get()->get_accDescription(child, description);
        }
        std::wstring buffer;
        const std::wstring_view text = TabText(strip_, index, &buffer);
        *description = SysAllocStringLen(text.data(), static_cast<UINT>(text.size()));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accRole(VARIANT child, VARIANT* role) override
    {
        if (!Connected())
        {
            return CO_E_OBJNOTCONNECTED;
        }
        if (CloseIndex(child) < 0)
        {
            return standard_.get()->get_accRole(child, role);
        }
        role->vt = VT_I4;
        role->lVal = ROLE_SYSTEM_PUSHBUTTON;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accState(VARIANT child, VARIANT* state_out) override
    {
        TabState* state = *link_;
        if (!state)
        {
            return CO_E_OBJNOTCONNECTED;
        }
        const StatePin pin(state);
        const int index = CloseIndex(child);
        if (index < 0)
        {
            return standard_.get()->get_accState(child, state_out);
        }
        RECT close = {};
        RECT client = {};
        RECT shown = {};
        GetClientRect(strip_, &client);
        const bool visible = IsWindowVisible(strip_) && CloseRect(strip_, state, index, &close) && IntersectRect(&shown, &close, &client);
        state_out->vt = VT_I4;
        state_out->lVal = (visible ? 0 : STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN) | (EnabledUpTo(strip_, GetAncestor(strip_, GA_ROOT)) ? 0 : STATE_SYSTEM_UNAVAILABLE);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_accHelp(VARIANT child, BSTR* help) override
    {
        if (!Connected())
        {
            return CO_E_OBJNOTCONNECTED;
        }
        return CloseIndex(child) < 0 ? standard_.get()->get_accHelp(child, help) : Nothing(help);
    }

    HRESULT STDMETHODCALLTYPE get_accHelpTopic(BSTR* file, VARIANT child, long* topic) override
    {
        if (!Connected())
        {
            return CO_E_OBJNOTCONNECTED;
        }
        return CloseIndex(child) < 0 ? standard_.get()->get_accHelpTopic(file, child, topic) : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE get_accKeyboardShortcut(VARIANT child, BSTR* shortcut) override
    {
        if (!Connected())
        {
            return CO_E_OBJNOTCONNECTED;
        }
        return CloseIndex(child) < 0 ? standard_.get()->get_accKeyboardShortcut(child, shortcut) : Nothing(shortcut);
    }

    HRESULT STDMETHODCALLTYPE get_accFocus(VARIANT* child) override
    {
        return Connected() ? standard_.get()->get_accFocus(child) : CO_E_OBJNOTCONNECTED;
    }

    HRESULT STDMETHODCALLTYPE get_accSelection(VARIANT* children) override
    {
        return Connected() ? standard_.get()->get_accSelection(children) : CO_E_OBJNOTCONNECTED;
    }

    HRESULT STDMETHODCALLTYPE get_accDefaultAction(VARIANT child, BSTR* action) override
    {
        if (!Connected())
        {
            return CO_E_OBJNOTCONNECTED;
        }
        return CloseIndex(child) < 0 ? standard_.get()->get_accDefaultAction(child, action) : get_accName(child, action);
    }

    HRESULT STDMETHODCALLTYPE accSelect(long flags, VARIANT child) override
    {
        if (!Connected())
        {
            return CO_E_OBJNOTCONNECTED;
        }
        return CloseIndex(child) < 0 ? standard_.get()->accSelect(flags, child) : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE accLocation(long* left, long* top, long* width, long* height, VARIANT child) override
    {
        TabState* state = *link_;
        if (!state)
        {
            return CO_E_OBJNOTCONNECTED;
        }
        const StatePin pin(state);
        const int index = CloseIndex(child);
        if (index < 0)
        {
            return standard_.get()->accLocation(left, top, width, height, child);
        }
        RECT close = {};
        if (!CloseRect(strip_, state, index, &close))
        {
            return S_FALSE;
        }
        MapWindowPoints(strip_, nullptr, reinterpret_cast<POINT*>(&close), 2);
        *left = close.left;
        *top = close.top;
        *width = close.right - close.left;
        *height = close.bottom - close.top;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE accNavigate(long direction, VARIANT start, VARIANT* end) override
    {
        if (!Connected())
        {
            return CO_E_OBJNOTCONNECTED;
        }
        return CloseIndex(start) < 0 ? standard_.get()->accNavigate(direction, start, end) : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE accHitTest(long x, long y, VARIANT* child) override
    {
        TabState* state = *link_;
        if (!state)
        {
            return CO_E_OBJNOTCONNECTED;
        }
        const StatePin pin(state);
        POINT point = {x, y};
        ScreenToClient(strip_, &point);
        RECT client = {};
        GetClientRect(strip_, &client);
        if (PtInRect(&client, point) && (tab_count_ < 0 || tab_changes_ == state->tab_changes))
        {
            TCHITTESTINFO hit = {point};
            const int index = TabCtrl_HitTest(strip_, &hit);
            RECT close = {};
            if (CloseRect(strip_, state, index, &close) && PtInRect(&close, point))
            {
                if (tab_count_ < 0)
                {
                    SnapshotCloses(state);
                }
                const auto position = std::find(closes_.begin(), closes_.end(), index);
                if (position != closes_.end())
                {
                    child->vt = VT_I4;
                    child->lVal = tab_count_ + static_cast<long>(position - closes_.begin()) + 1;
                    return S_OK;
                }
            }
        }
        return standard_.get()->accHitTest(x, y, child);
    }

    HRESULT STDMETHODCALLTYPE accDoDefaultAction(VARIANT child) override
    {
        TabState* state = *link_;
        if (!state)
        {
            return CO_E_OBJNOTCONNECTED;
        }
        const StatePin pin(state);
        if (tab_count_ >= 0 && tab_changes_ != state->tab_changes && child.vt == VT_I4 && child.lVal > tab_count_)
        {
            return E_FAIL;
        }
        const int index = CloseIndex(child);
        if (index < 0)
        {
            return standard_.get()->accDoDefaultAction(child);
        }
        if (!EnabledUpTo(strip_, GetAncestor(strip_, GA_ROOT)))
        {
            return E_FAIL;
        }
        long ordinal = child.lVal - tab_count_;
        for (int tab = 0; tab <= index; ++tab)
        {
            if (CanClose(state, tab) && --ordinal == 0)
            {
                if (tab != index)
                {
                    return E_FAIL;
                }
                return PostMessageW(strip_, CloseMessage(), static_cast<WPARAM>(index), tab_changes_) ? S_OK : E_FAIL;
            }
        }
        return E_FAIL;
    }

    HRESULT STDMETHODCALLTYPE put_accName(VARIANT, BSTR) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE put_accValue(VARIANT, BSTR) override
    {
        return E_NOTIMPL;
    }

  private:
    bool Connected() const
    {
        return *link_ != nullptr;
    }

    void SnapshotCloses(const TabState* state)
    {
        tab_changes_ = state->tab_changes;
        tab_count_ = TabCtrl_GetItemCount(strip_);
        closes_.clear();
        for (int index = 0; index < tab_count_; ++index)
        {
            if (CanClose(state, index))
            {
                closes_.push_back(index);
            }
        }
    }

    int CloseIndex(const VARIANT& child)
    {
        TabState* state = *link_;
        if (child.vt != VT_I4 || !state || child.lVal <= 0)
        {
            return -1;
        }
        const StatePin pin(state);
        if (tab_count_ < 0)
        {
            if (child.lVal <= TabCtrl_GetItemCount(strip_))
            {
                return -1;
            }
            SnapshotCloses(state);
        }
        if (child.lVal <= tab_count_ || tab_changes_ != state->tab_changes)
        {
            return -1;
        }
        const auto position = static_cast<size_t>(child.lVal - tab_count_ - 1);
        return position < closes_.size() ? closes_[position] : -1;
    }

    static HRESULT Nothing(BSTR* text)
    {
        *text = nullptr;
        return S_FALSE;
    }

    HWND strip_;
    UniqueCom<IAccessible> standard_;
    std::shared_ptr<TabState*> link_;
    int tab_count_ = -1;
    LPARAM tab_changes_ = 0;
    std::vector<int> closes_;
    LONG references_ = 1;
};

void ForgetTabs(HWND strip, TabState* state)
{
    state->hot = -1;
    state->close_hot = -1;
    if (state->close_down >= 0)
    {
        state->close_down = -1;
        if (GetCapture() == strip)
        {
            ReleaseCapture();
        }
    }
}

void UpdateHot(HWND strip, TabState* state, POINT point)
{
    TCHITTESTINFO hit = {};
    hit.pt = point;
    const int index = TabCtrl_HitTest(strip, &hit);
    RECT close = {};
    const int close_hot = CloseRect(strip, state, index, &close) && PtInRect(&close, point) ? index : -1;
    if (index != state->hot || close_hot != state->close_hot)
    {
        state->hot = index;
        state->close_hot = close_hot;
        InvalidateRect(strip, nullptr, FALSE);
    }
}

void DrawItem(HDC hdc, HWND strip, const TabState* state, const ThemeColors& colors, int index, const RECT& item, bool selected, std::wstring* label_buffer)
{
    const bool hot = index == state->hot;
    COLORREF background = hot ? colors.hover : colors.panel;
    COLORREF label = hot ? colors.text : colors.muted_text;
    if (selected)
    {
        const bool highlight = colors.surface == colors.hover;
        background = highlight ? colors.selection : colors.surface;
        label = highlight ? colors.selection_text : colors.text;
    }
    FillRect(hdc, &item, CachedBrush(background));
    const HGDIOBJ old_pen = SelectObject(hdc, CachedPen(colors.border));
    MoveToEx(hdc, item.left, item.bottom, nullptr);
    LineTo(hdc, item.left, item.top);
    LineTo(hdc, item.right, item.top);
    LineTo(hdc, item.right, item.bottom);
    LineTo(hdc, item.left, item.bottom);
    SelectObject(hdc, old_pen);

    const UINT dpi = WindowDpi(strip);
    RECT close = {};
    const bool has_close = CloseRect(strip, state, index, &close);
    RECT text = LabelRect(strip, state, index, item);
    SetTextColor(hdc, label);
    SetBkMode(hdc, TRANSPARENT);
    const std::wstring_view content = TabText(strip, index, label_buffer);
    DrawTextW(hdc, content.data(), static_cast<int>(content.size()), &text, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (!has_close)
    {
        return;
    }
    const bool down = index == state->close_down;
    const bool close_hot = index == state->close_hot;
    if (down || close_hot)
    {
        FillRect(hdc, &close, CachedBrush(down ? colors.selection : colors.hover));
    }
    DrawCloseGlyph(hdc, close, down ? colors.selection_text : close_hot ? colors.text
                                                                        : label,
                   dpi);
}

void Paint(HWND strip, const TabState* state, HDC hdc)
{
    const ThemeColors colors = CurrentThemeColors();
    RECT client = {};
    GetClientRect(strip, &client);
    FillRect(hdc, &client, CachedBrush(colors.background));
    const HFONT font = reinterpret_cast<HFONT>(SendMessageW(strip, WM_GETFONT, 0, 0));
    const HGDIOBJ old_font = font ? SelectObject(hdc, font) : nullptr;
    const int count = TabCtrl_GetItemCount(strip);
    const int current = TabCtrl_GetCurSel(strip);
    std::wstring label_buffer;
    for (int index = 0; index < count; ++index)
    {
        RECT item = {};
        if (TabCtrl_GetItemRect(strip, index, &item) && RectVisible(hdc, &item))
        {
            DrawItem(hdc, strip, state, colors, index, item, index == current, &label_buffer);
        }
    }
    RECT focused = {};
    if (GetFocus() == strip && !(SendMessageW(strip, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS) && TabCtrl_GetItemRect(strip, TabCtrl_GetCurFocus(strip), &focused))
    {
        const int inset = Scale(3, WindowDpi(strip));
        InflateRect(&focused, -inset, -inset);
        SetTextColor(hdc, RGB(0, 0, 0));
        SetBkColor(hdc, RGB(255, 255, 255));
        DrawFocusRect(hdc, &focused);
    }
    if (old_font)
    {
        SelectObject(hdc, old_font);
    }
}

void SetMultiline(HWND strip, bool multiline)
{
    const LONG_PTR style = GetWindowLongPtrW(strip, GWL_STYLE);
    const LONG_PTR wanted = multiline ? style | TCS_MULTILINE : style & ~static_cast<LONG_PTR>(TCS_MULTILINE);
    if (wanted != style)
    {
        SetWindowLongPtrW(strip, GWL_STYLE, wanted);
        SetWindowPos(strip, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
}

int RowsHeight(HWND strip, int width, int row_height)
{
    RECT window = {};
    GetWindowRect(strip, &window);
    const int height = std::max<int>(row_height, window.bottom - window.top);
    if (window.right - window.left != width || window.bottom - window.top != height)
    {
        SetWindowPos(strip, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
    }
    int last_bottom = -1;
    const int count = TabCtrl_GetItemCount(strip);
    for (int index = 0; index < count; ++index)
    {
        RECT item = {};
        if (TabCtrl_GetItemRect(strip, index, &item))
        {
            last_bottom = std::max<int>(last_bottom, item.bottom);
        }
    }
    return std::max(row_height, last_bottom + 1);
}

// notify parent like a click so it can keep the current tab
void SelectFocused(HWND strip)
{
    const int focus = TabCtrl_GetCurFocus(strip);
    const int current = TabCtrl_GetCurSel(strip);
    if (focus < 0 || focus == current)
    {
        return;
    }
    HWND parent = GetParent(strip);
    const int count = TabCtrl_GetItemCount(strip);
    NMHDR header = {strip, static_cast<UINT_PTR>(GetDlgCtrlID(strip)), static_cast<UINT>(TCN_SELCHANGING)};
    if (SendMessageW(parent, WM_NOTIFY, header.idFrom, reinterpret_cast<LPARAM>(&header)))
    {
        TabCtrl_SetCurFocus(strip, current);
        return;
    }
    // a selection callback can invalidate the focus index
    if (!IsWindow(strip) || TabCtrl_GetItemCount(strip) != count)
    {
        return;
    }
    TabCtrl_SetCurSel(strip, focus);
    header.code = static_cast<UINT>(TCN_SELCHANGE);
    SendMessageW(parent, WM_NOTIFY, header.idFrom, reinterpret_cast<LPARAM>(&header));
}

LRESULT CALLBACK TabProc(HWND strip, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR data)
{
    auto* state = reinterpret_cast<TabState*>(data);
    const StatePin pin(state);
    const POINT point = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    if (message == CloseMessage())
    {
        // inserts and deletes can shift a posted close index, ignore those presses and disabled strips
        if (const int index = static_cast<int>(wparam); lparam == state->tab_changes && EnabledUpTo(strip, GetAncestor(strip, GA_ROOT)) && index < TabCtrl_GetItemCount(strip) && CanClose(state, index))
        {
            ForgetTabs(strip, state);
            if (state->hooks)
            {
                state->hooks->close(state->hooks->context, index);
            }
        }
        return 0;
    }
    switch (message)
    {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        PaintBuffered(strip);
        return 0;
    case WM_PRINTCLIENT:
        SyncTips(strip, state);
        Paint(strip, state, reinterpret_cast<HDC>(wparam));
        return 0;
    case WM_NOTIFY:
        if (const auto* header = reinterpret_cast<NMHDR*>(lparam); header->hwndFrom == state->tip && header->code == TTN_GETDISPINFOW)
        {
            const int index = static_cast<int>(header->idFrom);
            std::wstring label = ClippedLabel(strip, state, index);
            // the pin can free a closed strip before the tooltip copies the text
            if (!IsWindow(strip))
            {
                return 0;
            }
            state->tip_text = std::move(label);
            reinterpret_cast<NMTTDISPINFOW*>(lparam)->lpszText = state->tip_text.data();
            return 0;
        }
        break;
    case WM_GETOBJECT:
        if (static_cast<LONG>(lparam) == OBJID_CLIENT && state->hooks && state->hooks->close)
        {
            UniqueCom<IAccessible> standard;
            if (SUCCEEDED(CreateStdAccessibleObject(strip, OBJID_CLIENT, IID_PPV_ARGS(standard.put()))))
            {
                if (!state->accessible_link)
                {
                    state->accessible_link = std::make_shared<TabState*>(state);
                }
                auto* accessible = new TabAccessible(strip, std::move(standard), state->accessible_link);
                const LRESULT result = LresultFromObject(IID_IAccessible, wparam, accessible);
                accessible->Release();
                return result;
            }
        }
        break;
    case WM_MOUSEMOVE:
        UpdateHot(strip, state, point);
        if (!state->tracking)
        {
            TRACKMOUSEEVENT track = {sizeof(track), TME_LEAVE, strip, 0};
            state->tracking = TrackMouseEvent(&track) != FALSE;
        }
        break;
    case WM_MOUSELEAVE:
        state->tracking = false;
        if (state->hot != -1 || state->close_hot != -1)
        {
            state->hot = -1;
            state->close_hot = -1;
            InvalidateRect(strip, nullptr, FALSE);
        }
        break;
    case WM_LBUTTONDOWN:
        {
            TCHITTESTINFO hit = {};
            hit.pt = point;
            const int index = TabCtrl_HitTest(strip, &hit);
            RECT close = {};
            if (CloseRect(strip, state, index, &close) && PtInRect(&close, point))
            {
                state->close_down = index;
                SetCapture(strip);
                InvalidateRect(strip, nullptr, FALSE);
                return 0;
            }
            break;
        }
    case WM_LBUTTONUP:
        if (state->close_down >= 0)
        {
            const int index = state->close_down;
            state->close_down = -1;
            ReleaseCapture();
            InvalidateRect(strip, nullptr, FALSE);
            RECT close = {};
            if (CloseRect(strip, state, index, &close) && PtInRect(&close, point) && state->hooks)
            {
                state->hot = -1;
                state->close_hot = -1;
                state->hooks->close(state->hooks->context, index);
            }
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
        if (state->close_down >= 0)
        {
            state->close_down = -1;
            InvalidateRect(strip, nullptr, FALSE);
        }
        break;
    case WM_KEYDOWN:
        // arrow keys move button tab focus and selection together
        if (wparam == VK_LEFT || wparam == VK_RIGHT || wparam == VK_UP || wparam == VK_DOWN || wparam == VK_HOME || wparam == VK_END)
        {
            const LRESULT result = DefSubclassProc(strip, message, wparam, lparam);
            SelectFocused(strip);
            return result;
        }
        break;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_UPDATEUISTATE:
        InvalidateRect(strip, nullptr, FALSE);
        break;
    case TCM_INSERTITEMA:
    case TCM_INSERTITEMW:
    case TCM_DELETEITEM:
    case TCM_DELETEALLITEMS:
        ++state->tab_changes;
        ForgetTabs(strip, state);
        state->row_height = 0;
        break;
    case WM_SETFONT:
        state->row_height = 0;
        break;
    case WM_PARENTNOTIFY:
        // single row scroll arrows appear dynamically and need the theme
        if (LOWORD(wparam) == WM_CREATE)
        {
            ApplyFrame(state->hooks, reinterpret_cast<HWND>(lparam));
        }
        break;
    case WM_NCDESTROY:
        // top level tooltip would otherwise outlive the strip
        if (state->tip && IsWindow(state->tip))
        {
            DestroyWindow(state->tip);
        }
        if (state->accessible_link)
        {
            *state->accessible_link = nullptr;
        }
        TabCtrl_SetImageList(strip, nullptr);
        RemoveWindowSubclass(strip, TabProc, kTabSubclassId);
        state->hooks = nullptr;
        --state->pins;
        break;
    default:
        break;
    }
    return DefSubclassProc(strip, message, wparam, lparam);
}

} // namespace

HWND CreateTabStrip(HWND parent, int id, const wchar_t* name, const TabStripHooks* hooks)
{
    HWND strip = CreateControl(parent, WC_TABCONTROLW, L"", WS_CLIPSIBLINGS | TCS_BUTTONS | TCS_MULTILINE | TCS_RAGGEDRIGHT | TCS_FOCUSNEVER, id);
    if (!strip)
    {
        return nullptr;
    }
    auto state = std::make_unique<TabState>();
    state->hooks = hooks;
    if (!SetWindowSubclass(strip, TabProc, kTabSubclassId, reinterpret_cast<DWORD_PTR>(state.get())))
    {
        DestroyWindow(strip);
        return nullptr;
    }
    state->tip = CreateTooltip(strip);
    state.release();
    SetAccessibleName(strip, name ? name : L"");
    RefreshTabStrip(strip);
    return StateOf(strip) ? strip : nullptr;
}

void RefreshTabStrip(HWND strip)
{
    TabState* state = StateOf(strip);
    if (!state)
    {
        return;
    }
    // a nested install would leave a list this call then adopts and frees, requests during the refresh get one whole replay
    if (state->installing)
    {
        state->rerun = true;
        return;
    }
    const StatePin pin(state);
    state->installing = true;
    for (int pass = 0; pass == 0 || (pass == 1 && std::exchange(state->rerun, false)); ++pass)
    {
        // renames and font changes can change rows without changing cached fit inputs
        state->fit_inputs = {};
        state->row_height = 0;
        state->hot = -1;
        state->close_hot = -1;
        const UINT dpi = WindowDpi(strip);
        ReserveCloseRoom(strip, state, dpi);
        TabCtrl_SetPadding(strip, Scale(kPadXDip, dpi), Scale(kPadYDip, dpi));
        SendMessageW(strip, TCM_SETMINTABWIDTH, 0, Scale(kTabMinWidthDip, dpi));
        ApplyFrame(state->hooks, strip);
        ApplyFrame(state->hooks, FindWindowExW(strip, nullptr, UPDOWN_CLASSW, nullptr));
        if (state->tip)
        {
            ApplyFrame(state->hooks, state->tip);
            SendMessageW(state->tip, TTM_SETMAXTIPWIDTH, 0, Scale(kTipMaxWidthDip, dpi));
        }
    }
    state->installing = false;
    state->rerun = false;
    InvalidateRect(strip, nullptr, FALSE);
}

int TabStripRowHeight(HWND strip)
{
    if (!strip)
    {
        return 0;
    }
    const UINT dpi = WindowDpi(strip);
    const int minimum = std::max<int>(Scale(kRowMinDip, dpi), FontMetrics(nullptr, strip).tmHeight + Scale(kPadYDip, dpi) * 2 + 2);
    RECT item = {};
    return TabCtrl_GetItemRect(strip, 0, &item) ? std::max<int>(minimum, item.bottom - item.top) : minimum;
}

int FitTabStrip(HWND strip, int width, int max_height)
{
    TabState* state = StateOf(strip);
    if (!state)
    {
        return 0;
    }
    const StatePin pin(state);
    if (!state->row_height)
    {
        state->row_height = TabStripRowHeight(strip);
    }
    const int row_height = state->row_height;
    const int count = TabCtrl_GetItemCount(strip);
    int widths = 0;
    for (int index = 0; index < count; ++index)
    {
        RECT item = {};
        if (TabCtrl_GetItemRect(strip, index, &item))
        {
            widths += item.right - item.left;
        }
    }
    const std::array<int, 5> inputs = {width, row_height, max_height, count, widths};
    if (inputs == state->fit_inputs)
    {
        return state->fit_height;
    }
    state->fit_inputs = inputs;
    SetMultiline(strip, true);
    state->fit_height = RowsHeight(strip, width, row_height);
    if (state->fit_height > max_height)
    {
        SetMultiline(strip, false);
        state->fit_height = row_height;
        // reselecting scrolls to the active tab without sending a notification
        if (const int current = TabCtrl_GetCurSel(strip); current > 0)
        {
            TabCtrl_SetCurSel(strip, 0);
            TabCtrl_SetCurSel(strip, current);
        }
    }
    return state->fit_height;
}

void DrawCloseGlyph(HDC hdc, const RECT& rect, COLORREF color, UINT dpi)
{
    const int radius = Scale(3, dpi);
    const int center_x = (rect.left + rect.right) / 2;
    const int center_y = (rect.top + rect.bottom) / 2;
    const HGDIOBJ old_pen = SelectObject(hdc, CachedPen(color, std::max(1, Scale(1, dpi))));
    MoveToEx(hdc, center_x - radius, center_y - radius, nullptr);
    LineTo(hdc, center_x + radius + 1, center_y + radius + 1);
    MoveToEx(hdc, center_x + radius, center_y - radius, nullptr);
    LineTo(hdc, center_x - radius - 1, center_y + radius + 1);
    SelectObject(hdc, old_pen);
}

} // namespace win32ui
