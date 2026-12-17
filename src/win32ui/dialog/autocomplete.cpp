// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/dialog/autocomplete.h"

#include "win32ui/dialog/autocomplete_internal.h"
#include "win32ui/gdi/gdi_cache.h"
#include "win32ui/handle_owner.h"
#include "win32ui/system/strings.h"
#include "win32ui/theme/palette.h"
#include "win32ui/theme/theme.h"
#include "win32ui/window.h"
#include "win32ui/window_metrics.h"

#include <commctrl.h>
#include <shldisp.h>
#include <shlobj.h>
#include <uxtheme.h>
#include <vssym32.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <unordered_set>

namespace win32ui
{

namespace
{

constexpr UINT_PTR kSubclassId = 1;
constexpr wchar_t kPopupClass[] = L"Auto-Suggest Dropdown";
// busy edit thread gives no suggestions instead of holding the autocomplete thread
constexpr UINT kSuggestTimeoutMs = 2000;

std::atomic<bool> autocomplete_enabled = true;
// size loop of the popup itself, alignment stays out of it
thread_local bool popup_sizing = false;

struct SuggestCall
{
    LPARAM id = 0;
    std::shared_ptr<const AutoCompleteSuggest> suggest;
    // in the Expand text or empty for the edit text without the appended part, out the query used
    std::wstring query;
    std::optional<std::wstring> last;
    // the outcome, published under the pending lock once the provider returned, a sender that returned earlier never reads it
    bool done = false;
    HRESULT hr = S_OK;
    bool changed = false;
    std::vector<std::wstring> result;
};

struct PendingCalls
{
    std::mutex lock;
    ULONG_PTR last_id = 0;
    std::vector<std::shared_ptr<SuggestCall>> calls;
};

// never freed, autocomplete threads can still run while statics are destroyed at exit
PendingCalls& Pending()
{
    static PendingCalls* const pending = new PendingCalls;
    return *pending;
}

std::shared_ptr<SuggestCall> TakePending(LPARAM id)
{
    PendingCalls& pending = Pending();
    const std::lock_guard lock(pending.lock);
    const auto found = std::find_if(pending.calls.begin(), pending.calls.end(), [id](const auto& item) { return item->id == id; });
    if (found == pending.calls.end())
    {
        return nullptr;
    }
    std::shared_ptr<SuggestCall> taken = std::move(*found);
    pending.calls.erase(found);
    return taken;
}

UINT SuggestMessage()
{
    static const UINT message = RegisterWindowMessageW(L"win32ui.AutoCompleteSuggest");
    return message;
}

void RunSuggestCall(HWND edit, SuggestCall& call)
{
    std::wstring query;
    bool changed = false;
    std::vector<std::wstring> result;
    HRESULT hr = S_OK;
    try
    {
        query = call.query;
        if (query.empty())
        {
            query = WindowText(edit);
            DWORD start = 0;
            DWORD end = 0;
            SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
            // without the appended part, it is selected up to the end
            if (end > start && end == query.size())
            {
                query.resize(start);
            }
        }
        changed = query != call.last;
        if (changed)
        {
            result = (*call.suggest)(query);
        }
    }
    catch (const std::bad_alloc&)
    {
        hr = E_OUTOFMEMORY;
    }
    catch (...)
    {
        hr = E_FAIL;
    }
    const std::lock_guard lock(Pending().lock);
    call.query = std::move(query);
    call.changed = changed;
    call.result = std::move(result);
    call.hr = hr;
    call.done = true;
}

LRESULT CALLBACK EditProc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR)
{
    if (message == SuggestMessage())
    {
        const std::shared_ptr<SuggestCall> call = TakePending(lparam);
        if (call)
        {
            RunSuggestCall(edit, *call);
        }
        return call != nullptr;
    }
    if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(edit, EditProc, id);
    }
    return DefSubclassProc(edit, message, wparam, lparam);
}

// IAutoComplete enumerates on its own thread, the provider runs on the edit thread
class SuggestSource final : public IEnumString, public IACList
{
  public:
    SuggestSource(HWND edit, std::shared_ptr<const AutoCompleteSuggest> suggest)
        : edit_(edit), suggest_(std::move(suggest))
    {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (!out)
        {
            return E_POINTER;
        }
        *out = nullptr;
        if (riid == IID_IUnknown || riid == IID_IEnumString)
        {
            *out = static_cast<IEnumString*>(this);
        }
        else if (riid == IID_IACList)
        {
            *out = static_cast<IACList*>(this);
        }
        else
        {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return static_cast<ULONG>(InterlockedIncrement(&refs_));
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG count = static_cast<ULONG>(InterlockedDecrement(&refs_));
        if (count == 0)
        {
            delete this;
        }
        return count;
    }

    HRESULT STDMETHODCALLTYPE Next(ULONG celt, LPOLESTR* rgelt, ULONG* pceltFetched) override
    {
        if (!rgelt || (celt > 1 && !pceltFetched))
        {
            return E_POINTER;
        }
        if (pceltFetched)
        {
            *pceltFetched = 0;
        }
        if (const HRESULT hr = Begin(); FAILED(hr))
        {
            return hr;
        }
        ULONG fetched = 0;
        for (; fetched < celt && index_ + fetched < suggestions_.size(); ++fetched)
        {
            const std::wstring& item = suggestions_[index_ + fetched];
            // caller frees returned strings with CoTaskMemFree
            auto* buffer = static_cast<wchar_t*>(CoTaskMemAlloc((item.size() + 1) * sizeof(wchar_t)));
            if (!buffer)
            {
                for (ULONG i = 0; i < fetched; ++i)
                {
                    CoTaskMemFree(rgelt[i]);
                }
                return E_OUTOFMEMORY;
            }
            std::copy_n(item.c_str(), item.size() + 1, buffer);
            rgelt[fetched] = buffer;
        }
        index_ += fetched;
        if (pceltFetched)
        {
            *pceltFetched = fetched;
        }
        if (fetched < celt)
        {
            current_ = false;
            return S_FALSE;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Skip(ULONG celt) override
    {
        if (const HRESULT hr = Begin(); FAILED(hr))
        {
            return hr;
        }
        if (celt > suggestions_.size() - std::min(index_, suggestions_.size()))
        {
            index_ = suggestions_.size();
            return S_FALSE;
        }
        index_ += celt;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Reset() override
    {
        // the provider source can change between enumerations of the same text
        last_.reset();
        index_ = 0;
        return Refresh();
    }

    HRESULT STDMETHODCALLTYPE Clone(IEnumString** out) override
    {
        if (!out)
        {
            return E_POINTER;
        }
        *out = nullptr;
        UniqueCom<SuggestSource> clone(new (std::nothrow) SuggestSource(edit_, suggest_));
        if (!clone)
        {
            return E_OUTOFMEMORY;
        }
        try
        {
            clone.get()->suggestions_ = suggestions_;
            clone.get()->last_ = last_;
            clone.get()->expand_ = expand_;
        }
        catch (const std::bad_alloc&)
        {
            return E_OUTOFMEMORY;
        }
        clone.get()->index_ = index_;
        clone.get()->current_ = current_;
        *out = clone.release();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Expand(PCWSTR text) noexcept override
    {
        current_ = false;
        if (!text)
        {
            expand_.clear();
            return S_OK;
        }
        try
        {
            expand_ = text;
        }
        catch (const std::bad_alloc&)
        {
            return E_OUTOFMEMORY;
        }
        suggestions_.clear();
        index_ = 0;
        last_.reset();
        return S_OK;
    }

  private:
    ~SuggestSource() = default;

    // the switch applies in the middle of an enumeration too
    HRESULT Begin()
    {
        return current_ && autocomplete_enabled.load(std::memory_order_relaxed) ? S_OK : Refresh();
    }

    HRESULT Refresh()
    {
        current_ = false;
        if (!autocomplete_enabled.load(std::memory_order_relaxed) || !*suggest_)
        {
            Clear();
            return S_OK;
        }
        std::shared_ptr<SuggestCall> call;
        try
        {
            call = std::make_shared<SuggestCall>();
            call->suggest = suggest_;
            call->query = expand_;
            call->last = last_;
            PendingCalls& pending = Pending();
            const std::lock_guard lock(pending.lock);
            call->id = static_cast<LPARAM>(++pending.last_id);
            pending.calls.push_back(call);
        }
        catch (const std::bad_alloc&)
        {
            Clear();
            return E_OUTOFMEMORY;
        }
        const bool answered = SendMessageTimeoutW(edit_, SuggestMessage(), 0, call->id, SMTO_BLOCK, kSuggestTimeoutMs, nullptr) != 0;
        const DWORD error = answered ? ERROR_SUCCESS : GetLastError();
        TakePending(call->id);
        const std::lock_guard lock(Pending().lock);
        // a timeout or a provider still running after an early reply gives no suggestions
        const HRESULT hr = call->done ? call->hr : error == ERROR_TIMEOUT ? S_OK
                                                                          : HRESULT_FROM_WIN32(error);
        if (!call->done || FAILED(hr))
        {
            Clear();
        }
        else if (call->changed)
        {
            last_ = std::move(call->query);
            suggestions_ = std::move(call->result);
            index_ = 0;
        }
        current_ = SUCCEEDED(hr);
        return hr;
    }

    void Clear() noexcept
    {
        suggestions_.clear();
        index_ = 0;
        last_.reset();
    }

    LONG refs_ = 1;
    HWND edit_;
    std::shared_ptr<const AutoCompleteSuggest> suggest_;
    std::vector<std::wstring> suggestions_;
    size_t index_ = 0;
    bool current_ = false;
    std::optional<std::wstring> last_;
    std::wstring expand_;
};

BOOL CALLBACK ThemePopup(HWND window, LPARAM);

void AlignPopup(HWND popup, WINDOWPOS* pos)
{
    HWND anchor = GetFocus();
    if (!anchor || popup_sizing)
    {
        return;
    }
    if (ClassIs(GetParent(anchor), WC_COMBOBOXW))
    {
        anchor = GetParent(anchor);
    }
    RECT box = {};
    RECT current = {};
    GetWindowRect(anchor, &box);
    GetWindowRect(popup, &current);
    if ((pos->flags & SWP_NOSIZE) == 0)
    {
        pos->cx = box.right - box.left;
    }
    if ((pos->flags & SWP_NOMOVE) == 0)
    {
        const int height = (pos->flags & SWP_NOSIZE) ? current.bottom - current.top : pos->cy;
        pos->x = box.left;
        pos->y = pos->y < box.top ? box.top - height : box.bottom;
    }
}

LRESULT CALLBACK PopupProc(HWND popup, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR)
{
    switch (message)
    {
    case WM_NCDESTROY:
        RemoveWindowSubclass(popup, PopupProc, id);
        break;
    case WM_WINDOWPOSCHANGED:
        if (reinterpret_cast<WINDOWPOS*>(lparam)->flags & SWP_SHOWWINDOW)
        {
            ThemePopup(popup, 0);
        }
        break;
    case WM_ENTERSIZEMOVE:
    case WM_EXITSIZEMOVE:
        popup_sizing = message == WM_ENTERSIZEMOVE;
        break;
    case WM_WINDOWPOSCHANGING:
        AlignPopup(popup, reinterpret_cast<WINDOWPOS*>(lparam));
        break;
    case WM_DRAWITEM:
        {
            // suggestions are owner drawn, in system colors without this
            auto* draw = reinterpret_cast<DRAWITEMSTRUCT*>(lparam);
            if (draw->CtlType != ODT_LISTVIEW)
            {
                break;
            }
            const ThemeColors& colors = CurrentThemeColors();
            const bool selected = (draw->itemState & ODS_SELECTED) != 0;
            FillRect(draw->hDC, &draw->rcItem, CachedBrush(selected ? colors.selection : colors.surface));
            wchar_t text[1024] = {};
            ListView_GetItemText(draw->hwndItem, draw->itemID, 0, text, static_cast<int>(std::size(text)));
            RECT rect = draw->rcItem;
            rect.left += Scale(4, DpiForWindow(popup));
            SetBkMode(draw->hDC, TRANSPARENT);
            SetTextColor(draw->hDC, selected ? colors.selection_text : colors.text);
            DrawTextW(draw->hDC, text, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
            return TRUE;
        }
    case WM_ERASEBKGND:
        {
            RECT rect = {};
            GetClientRect(popup, &rect);
            FillRect(reinterpret_cast<HDC>(wparam), &rect, ThemeBrush(ThemeFill::kSurface));
            return TRUE;
        }
    default:
        break;
    }
    return DefSubclassProc(popup, message, wparam, lparam);
}

LRESULT CALLBACK SizeBoxProc(HWND box, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR)
{
    switch (message)
    {
    case WM_NCDESTROY:
        RemoveWindowSubclass(box, SizeBoxProc, id);
        break;
    case WM_ERASEBKGND:
        return TRUE;
    case WM_PAINT:
        {
            PAINTSTRUCT ps = {};
            HDC dc = BeginPaint(box, &ps);
            RECT rect = {};
            GetClientRect(box, &rect);
            FillRect(dc, &rect, ThemeBrush(ThemeFill::kSurface));
            if (HTHEME theme = OpenThemeData(box, VSCLASS_STATUS))
            {
                SIZE grip = {};
                GetThemePartSize(theme, dc, SP_GRIPPER, 0, &rect, TS_DRAW, &grip);
                rect.left = rect.right - grip.cx;
                rect.top = rect.bottom - grip.cy;
                DrawThemeBackground(theme, dc, SP_GRIPPER, 0, &rect, nullptr);
                CloseThemeData(theme);
            }
            EndPaint(box, &ps);
            return 0;
        }
    default:
        break;
    }
    return DefSubclassProc(box, message, wparam, lparam);
}

BOOL CALLBACK SubclassPopup(HWND window, LPARAM)
{
    if (ClassIs(window, kPopupClass))
    {
        EnsureSubclass(window, PopupProc, kSubclassId);
    }
    return TRUE;
}

BOOL CALLBACK ThemePopup(HWND window, LPARAM)
{
    if (!ClassIs(window, kPopupClass))
    {
        return TRUE;
    }
    ApplyThemeToWindow(window);
    EnsureSubclass(window, PopupProc, kSubclassId);
    EnumChildWindows(
        window,
        [](HWND child, LPARAM) -> BOOL {
            // the theme walk gives the list the panel color
            if (ClassIs(child, WC_LISTVIEWW))
            {
                ListView_SetBkColor(child, CurrentThemeColors().surface);
            }
            else if (ClassIs(child, WC_SCROLLBARW) && (GetWindowLongPtrW(child, GWL_STYLE) & (SBS_SIZEBOX | SBS_SIZEGRIP)))
            {
                EnsureSubclass(child, SizeBoxProc, kSubclassId);
            }
            return TRUE;
        },
        0
    );
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    return TRUE;
}

}

IEnumString* CreateSuggestSource(HWND edit, AutoCompleteSuggest suggest)
{
    UniqueCom<SuggestSource> source;
    try
    {
        source.reset(new SuggestSource(edit, std::make_shared<const AutoCompleteSuggest>(std::move(suggest))));
    }
    catch (const std::bad_alloc&)
    {
        return nullptr;
    }
    return EnsureSubclass(edit, EditProc, kSubclassId) ? source.release() : nullptr;
}

bool AttachAutoComplete(HWND edit, AutoCompleteSuggest suggest)
{
    COMBOBOXINFO combo = {sizeof(combo)};
    if (GetComboBoxInfo(edit, &combo) && combo.hwndItem)
    {
        edit = combo.hwndItem;
    }
    if (!edit)
    {
        return false;
    }
    UniqueCom<IAutoComplete2> autocomplete;
    if (FAILED(CoCreateInstance(CLSID_AutoComplete, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(autocomplete.put()))) ||
        FAILED(autocomplete.get()->SetOptions(ACO_AUTOSUGGEST | ACO_AUTOAPPEND | ACO_UPDOWNKEYDROPSLIST | ACO_USETAB)))
    {
        return false;
    }
    DWORD_PTR data = 0;
    const bool subclassed = GetWindowSubclass(edit, EditProc, kSubclassId, &data);
    const UniqueCom<IEnumString> source(CreateSuggestSource(edit, std::move(suggest)));
    if (!source || FAILED(autocomplete.get()->Init(edit, source.get(), nullptr, nullptr)))
    {
        if (!subclassed)
        {
            RemoveWindowSubclass(edit, EditProc, kSubclassId);
        }
        return false;
    }
    EnumThreadWindows(GetCurrentThreadId(), SubclassPopup, 0);
    // the edit keeps the autocomplete object alive
    return true;
}

void SetAutoCompleteEnabled(bool enabled) noexcept
{
    autocomplete_enabled.store(enabled, std::memory_order_relaxed);
}

void ApplyAutoCompleteTheme()
{
    EnumThreadWindows(GetCurrentThreadId(), ThemePopup, 0);
}

std::vector<std::wstring> SuggestComboPaths(HWND combo, std::wstring_view text)
{
    const size_t separator = text.find_last_of(L'\\');
    const std::wstring_view parent = separator == std::wstring_view::npos ? std::wstring_view() : text.substr(0, separator + 1);
    std::vector<std::wstring> items;
    std::unordered_set<std::wstring> seen;
    const int count = static_cast<int>(SendMessageW(combo, CB_GETCOUNT, 0, 0));
    for (int index = 0; index < count; ++index)
    {
        const LRESULT length = SendMessageW(combo, CB_GETLBTEXTLEN, index, 0);
        if (length <= static_cast<LRESULT>(parent.size()))
        {
            continue;
        }
        std::wstring path(static_cast<size_t>(length), L'\0');
        SendMessageW(combo, CB_GETLBTEXT, index, reinterpret_cast<LPARAM>(path.data()));
        if (!StartsWithInsensitive(path, parent))
        {
            continue;
        }
        path.resize(std::min(path.size(), path.find(L'\\', parent.size())));
        if (seen.insert(ToLower(path)).second)
        {
            items.push_back(std::move(path));
        }
    }
    return items;
}

}
