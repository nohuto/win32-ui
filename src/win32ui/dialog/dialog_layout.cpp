// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/dialog/dialog_layout.h"

#include "win32ui/dialog/dialog_layout_internal.h"
#include "win32ui/dialog/dialog_metrics.h"
#include "win32ui/gdi/gdi_cache.h"
#include "win32ui/handle_owner.h"
#include "win32ui/theme/palette.h"
#include "win32ui/theme/theme.h"
#include "win32ui/window.h"
#include "win32ui/window_metrics.h"
#include "win32ui/window_metrics_internal.h"

#include <commctrl.h>
#include <uxtheme.h>
#include <vsstyle.h>
#include <windowsx.h>

#include <algorithm>
#include <climits>
#include <iterator>
#include <numeric>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace win32ui
{

namespace
{

constexpr UINT kDcxUseStyle = 0x00010000;
constexpr UINT kDcxNoDeleteRgn = 0x00040000;
constexpr UINT_PTR kThemedBorderSubclassId = 31;
const HRGN kFullRegion = reinterpret_cast<HRGN>(1);

LRESULT CALLBACK ThemedBorderProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR)
{
    if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(hwnd, ThemedBorderProc, id);
        return DefSubclassProc(hwnd, message, wparam, lparam);
    }
    if (message != WM_NCPAINT)
    {
        return DefSubclassProc(hwnd, message, wparam, lparam);
    }
    const ThemeColors& colors = CurrentThemeColors();
    const LRESULT result = DefSubclassProc(hwnd, message, wparam, lparam);
    HRGN region = reinterpret_cast<HRGN>(wparam);
    UINT flags = DCX_WINDOW | DCX_CACHE | kDcxUseStyle;
    if (region == kFullRegion)
    {
        region = nullptr;
    }
    else if (region)
    {
        flags |= DCX_INTERSECTRGN | kDcxNoDeleteRgn;
    }
    HDC hdc = GetDCEx(hwnd, region, flags);
    if (!hdc)
    {
        return result;
    }
    RECT frame = {};
    if (GetWindowRect(hwnd, &frame))
    {
        SCROLLBARINFO vertical = {sizeof(vertical)};
        SCROLLBARINFO horizontal = {sizeof(horizontal)};
        if (GetScrollBarInfo(hwnd, OBJID_VSCROLL, &vertical) && GetScrollBarInfo(hwnd, OBJID_HSCROLL, &horizontal) && !(vertical.rgstate[0] & STATE_SYSTEM_INVISIBLE) &&
            !(horizontal.rgstate[0] & STATE_SYSTEM_INVISIBLE))
        {
            RECT corner = {vertical.rcScrollBar.left, horizontal.rcScrollBar.top, vertical.rcScrollBar.right, horizontal.rcScrollBar.bottom};
            OffsetRect(&corner, -frame.left, -frame.top);
            FillRect(hdc, &corner, CachedBrush(colors.panel));
        }
        OffsetRect(&frame, -frame.left, -frame.top);
        FrameRect(hdc, &frame, CachedBrush(colors.border));
    }
    ReleaseDC(hwnd, hdc);
    return result;
}

enum class Kind
{
    kOther,
    kButton,
    kLink,
    kLabel,
};

struct Fit
{
    std::wstring text;
    HFONT font = nullptr;
    LONG_PTR style = 0;
    Kind kind = Kind::kOther;
    UINT dpi = 0;
    int width = 0;
    int line = 0;
};

thread_local std::unordered_map<HWND, Fit> fits;

int Measure(HWND control, Kind kind, LONG_PTR style, const std::wstring& text, HFONT font, int* line)
{
    SIZE ideal = {};
    if (kind == Kind::kButton)
    {
        const LONG_PTR type = style & BS_TYPEMASK;
        // buttons without text and image report their current size as ideal
        const bool empty = text.empty() && !(style & (BS_ICON | BS_BITMAP));
        if (empty || type == BS_GROUPBOX || type == BS_OWNERDRAW || !SendMessageW(control, BCM_GETIDEALSIZE, 0, reinterpret_cast<LPARAM>(&ideal)))
        {
            return 0;
        }
        const bool push = type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON;
        return ideal.cx + Scale(push ? 13 : 12, WindowDpi(control));
    }
    if (kind == Kind::kLink)
    {
        SendMessageW(control, LM_GETIDEALSIZE, SHRT_MAX, reinterpret_cast<LPARAM>(&ideal));
        return ideal.cx;
    }
    const LONG_PTR type = style & SS_TYPEMASK;
    if (type != SS_LEFT && type != SS_CENTER && type != SS_RIGHT && type != SS_LEFTNOWORDWRAP && type != SS_SIMPLE)
    {
        return 0;
    }
    HDC hdc = GetDC(control);
    HGDIOBJ old_font = SelectObject(hdc, font);
    RECT needed = {};
    DrawTextW(hdc, text.c_str(), -1, &needed, DT_CALCRECT | DT_SINGLELINE | ((style & SS_NOPREFIX) ? DT_NOPREFIX : 0));
    SelectObject(hdc, old_font);
    ReleaseDC(control, hdc);
    *line = needed.bottom;
    return needed.right;
}

Kind ControlKind(HWND control)
{
    wchar_t class_name[16] = {};
    GetClassNameW(control, class_name, static_cast<int>(std::size(class_name)));
    return ClassIs(class_name, WC_BUTTONW)   ? Kind::kButton
           : ClassIs(class_name, WC_LINK)    ? Kind::kLink
           : ClassIs(class_name, WC_STATICW) ? Kind::kLabel
                                             : Kind::kOther;
}

int TextFitWidth(HWND control, Kind kind)
{
    if (kind == Kind::kOther)
    {
        return 0;
    }
    std::wstring text = WindowText(control);
    const auto font = reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0));
    const LONG_PTR style = GetWindowLongPtrW(control, GWL_STYLE) & 0xFFFF;
    const UINT dpi = WindowDpi(control);
    auto cached = fits.find(control);
    if (cached == fits.end() || cached->second.kind != kind || cached->second.font != font || cached->second.style != style || cached->second.dpi != dpi || cached->second.text != text)
    {
        if (fits.size() >= 512)
        {
            fits.clear();
        }
        Fit fit = {std::move(text), font, style, kind, dpi};
        fit.width = Measure(control, kind, style, fit.text, font, &fit.line);
        cached = fits.insert_or_assign(control, std::move(fit)).first;
    }
    RECT rect = {};
    GetClientRect(control, &rect);
    return cached->second.line && rect.bottom >= 2 * cached->second.line ? 0 : cached->second.width;
}

bool Resizable(HWND dialog)
{
    return (GetWindowLongPtrW(dialog, GWL_STYLE) & WS_THICKFRAME) != 0;
}

RECT SizeGripRect(HWND window, HTHEME theme)
{
    RECT rect = {};
    GetClientRect(window, &rect);
    SIZE grip = {};
    if (!theme || FAILED(GetThemePartSize(theme, nullptr, SP_GRIPPER, 0, nullptr, TS_TRUE, &grip)) || grip.cx <= 0 || grip.cy <= 0)
    {
        grip.cx = grip.cy = SystemMetricForDpi(SM_CXVSCROLL, WindowDpi(window));
    }
    rect.left = rect.right - grip.cx;
    rect.top = rect.bottom - grip.cy;
    return rect;
}

constexpr UINT_PTR kComboHeightSubclassId = 32;

void MatchComboHeight(HWND combo, HWND edit)
{
    RECT edit_rect = {};
    RECT combo_rect = {};
    if (!GetWindowRect(edit, &edit_rect) || !GetWindowRect(combo, &combo_rect))
    {
        return;
    }
    const LRESULT item = SendMessageW(combo, CB_GETITEMHEIGHT, static_cast<WPARAM>(-1), 0);
    const LONG frame = (combo_rect.bottom - combo_rect.top) - static_cast<LONG>(item);
    SendMessageW(combo, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), (edit_rect.bottom - edit_rect.top) - frame);
}

LRESULT CALLBACK ComboHeightProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data)
{
    if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(hwnd, ComboHeightProc, id);
        return DefSubclassProc(hwnd, message, wparam, lparam);
    }
    const LRESULT result = DefSubclassProc(hwnd, message, wparam, lparam);
    if (message == WM_THEMECHANGED || message == WM_SETFONT)
    {
        MatchComboHeight(hwnd, reinterpret_cast<HWND>(data));
    }
    return result;
}

void SetThinBorder(HWND control)
{
    SetWindowLongPtrW(control, GWL_EXSTYLE, GetWindowLongPtrW(control, GWL_EXSTYLE) & ~WS_EX_CLIENTEDGE);
    SetWindowLongPtrW(control, GWL_STYLE, GetWindowLongPtrW(control, GWL_STYLE) | WS_BORDER);
    SetWindowPos(control, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
}

} // namespace

HWND CreateTooltip(HWND owner)
{
    HWND tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, owner, nullptr, nullptr, nullptr);
    ApplyThemeToWindow(tip);
    return tip;
}

int TextHeight(HWND window, HFONT font, std::wstring_view text, int width, UINT format)
{
    if (text.size() > INT_MAX)
    {
        return 0;
    }
    HDC dc = GetDC(window);
    if (!dc)
    {
        return 0;
    }
    HGDIOBJ old = SelectObject(dc, font);
    RECT rect = {0, 0, std::max(1, width), 0};
    DrawTextW(dc, text.data(), static_cast<int>(text.size()), &rect, DT_CALCRECT | DT_NOPREFIX | format);
    SelectObject(dc, old);
    ReleaseDC(window, dc);
    return rect.bottom;
}

HWND CreateControl(HWND parent, const wchar_t* class_name, const wchar_t* text, DWORD style, int id)
{
    return CreateWindowExW(0, class_name, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
}

void Place(HWND control, int x, int y, int width, int height)
{
    if (control)
    {
        SetWindowPos(control, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

int TextFitWidth(HWND control)
{
    return TextFitWidth(control, ControlKind(control));
}

int PlaceButtonRow(std::initializer_list<HWND> buttons, int right, int y, int min_width, int height, int gap)
{
    int x = right + gap;
    bool placed = false;
    for (auto button = std::rbegin(buttons); button != std::rend(buttons); ++button)
    {
        if (!*button)
        {
            continue;
        }
        const int width = std::max(min_width, TextFitWidth(*button));
        x -= gap + width;
        Place(*button, x, y, width, height);
        placed = true;
    }
    return placed ? right - x : 0;
}

bool GrowDialogWidth(HWND dialog, int client_width)
{
    RECT client = {};
    RECT window = {};
    if (!GetClientRect(dialog, &client) || client.right >= client_width || !GetWindowRect(dialog, &window))
    {
        return false;
    }
    const LONG before = client.right;
    window.right += client_width - client.right;
    // hidden dialog is centered later, except when its minimized owner hides it
    if (IsWindowVisible(dialog) || IsIconic(GetWindow(dialog, GW_OWNER)))
    {
        ClampToWorkArea(&window, MonitorFromWindow(dialog, MONITOR_DEFAULTTONEAREST));
    }
    // maximum tracking width can prevent the resize and its layout pass
    SetWindowPos(dialog, nullptr, window.left, window.top, window.right - window.left, window.bottom - window.top, SWP_NOZORDER | SWP_NOACTIVATE);
    return GetClientRect(dialog, &client) && client.right > before;
}

void SetClientSize(HWND dialog, int width, int height, UINT dpi)
{
    RECT frame = {0, 0, width, height};
    AdjustWindowRectForDpi(&frame, dialog, dpi);
    SetWindowPos(dialog, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void FitDialogHeight(HWND dialog, int client_height)
{
    RECT client = {};
    if (GetClientRect(dialog, &client) && client.bottom != client_height)
    {
        SetClientSize(dialog, client.right, client_height, DpiForWindow(dialog));
    }
}

std::vector<int> ShareSpace(std::span<const int> wanted, int total, int minimum)
{
    std::vector<size_t> order(wanted.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](size_t left, size_t right) { return wanted[left] < wanted[right]; });
    std::vector<int> sizes(wanted.size());
    long long remaining = total;
    for (size_t position = 0; position < order.size(); ++position)
    {
        const size_t index = order[position];
        const long long share = remaining / static_cast<long long>(order.size() - position);
        sizes[index] = static_cast<int>(std::max<long long>(minimum, std::min<long long>(wanted[index], share)));
        remaining -= sizes[index];
    }
    return sizes;
}

void FitDialogText(HWND dialog)
{
    struct Control
    {
        HWND hwnd = nullptr;
        RECT rect = {};
        RECT initial = {};
        int fit = 0;
        bool field = false;
        bool push = false;
        bool group = false;
        bool option = false;
        bool group_start = false;
        Control* container = nullptr;
        int depth = 0;
        int short_by = 0;
    };

    std::vector<Control> controls;
    // group box over an equal earlier one takes its final rect, else each would contain the other
    std::vector<std::pair<HWND, size_t>> overlays;
    for (HWND child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
    {
        const LONG_PTR style = GetWindowLongPtrW(child, GWL_STYLE);
        if (!(style & WS_VISIBLE))
        {
            continue;
        }
        const Kind kind = ControlKind(child);
        const bool button = kind == Kind::kButton;
        const LONG_PTR type = style & BS_TYPEMASK;
        Control control;
        control.hwnd = child;
        ChildRect(dialog, child, &control.rect);
        control.initial = control.rect;
        control.fit = TextFitWidth(child, kind);
        control.field = !button && (kind != Kind::kLabel || GetWindowTextLengthW(child) == 0);
        control.push = button && (type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON);
        control.group = button && type == BS_GROUPBOX;
        control.option = button && (type == BS_AUTORADIOBUTTON || type == BS_RADIOBUTTON || type == BS_AUTOCHECKBOX || type == BS_CHECKBOX);
        control.group_start = (style & WS_GROUP) != 0;
        const auto same = std::find_if(controls.begin(), controls.end(), [&](const Control& other) { return control.group && other.group && EqualRect(&other.initial, &control.initial); });
        if (same != controls.end())
        {
            overlays.emplace_back(child, static_cast<size_t>(same - controls.begin()));
            continue;
        }
        controls.push_back(control);
    }
    RECT client = {};
    GetClientRect(dialog, &client);
    const UINT dpi = DpiForWindow(dialog);
    const int gap = Scale(4, dpi);
    const int option_gap = Scale(metrics::kOptionGap, dpi);
    auto width = [](const RECT& rect) { return static_cast<int>(rect.right - rect.left); };
    auto contains = [](const RECT& box, const RECT& rect) { return box.left <= rect.left && box.right >= rect.right && box.top <= rect.top && box.bottom >= rect.bottom; };
    auto at_edge = [&](const Control& control) { return control.initial.right >= client.right; };
    LONG content_left = client.right;
    LONG content_right = client.left;
    for (Control& control : controls)
    {
        if (!at_edge(control))
        {
            content_left = std::min(content_left, control.rect.left);
            content_right = std::max(content_right, control.rect.right);
        }
        for (Control& group : controls)
        {
            if (group.group && &group != &control && contains(group.initial, control.initial) && (!control.container || width(group.initial) < width(control.container->initial)))
            {
                control.container = &group;
            }
        }
    }
    const LONG designed_right = content_right;
    std::vector<Control*> order;
    order.reserve(controls.size());
    for (Control& control : controls)
    {
        for (const Control* parent = control.container; parent; parent = parent->container)
        {
            ++control.depth;
        }
        order.push_back(&control);
    }
    std::stable_sort(order.begin(), order.end(), [](const Control* a, const Control* b) { return a->depth > b->depth; });
    for (size_t i = 1; i < controls.size(); ++i)
    {
        Control& prior = controls[i - 1];
        Control& option = controls[i];
        if (prior.option && option.option && !option.group_start && option.rect.top == prior.rect.top && option.rect.left > prior.rect.left)
        {
            prior.rect.right = prior.rect.left + prior.fit;
            const LONG left = prior.rect.right + option_gap;
            option.rect.right = std::max(option.rect.right, left + option.fit);
            option.rect.left = left;
        }
    }
    auto inside = [](const Control& control, const Control& group) {
        for (const Control* parent = control.container; parent; parent = parent->container)
        {
            if (parent == &group)
            {
                return true;
            }
        }
        return false;
    };
    auto shift = [&](Control& control, LONG dx) {
        OffsetRect(&control.rect, dx, 0);
        if (!control.group || dx == 0)
        {
            return;
        }
        for (Control& child : controls)
        {
            if (inside(child, control))
            {
                OffsetRect(&child.rect, dx, 0);
            }
        }
    };
    auto needed = [&](const Control& control) {
        if (!control.group)
        {
            return control.fit;
        }
        LONG right = control.rect.left;
        int short_by = 0;
        for (const Control& child : controls)
        {
            if (child.container == &control)
            {
                right = std::max(right, child.rect.left + std::max(width(child.rect), child.fit) + std::min(control.initial.right - child.initial.right, static_cast<LONG>(gap)));
                short_by = std::max(short_by, child.short_by);
            }
        }
        return static_cast<int>(right + short_by - control.rect.left);
    };
    auto left_limit = [&](const Control& control) { return control.container ? control.container->rect.left + gap : content_left; };
    auto right_limit = [&](const Control& control) { return control.container ? control.container->rect.right - gap : content_right; };
    auto shrinkable = [&](const Control& field) { return std::max(0, width(field.rect) - width(field.initial) / 2); };
    auto same_row = [&](const Control& a, const Control& b) { return &a != &b && a.container == b.container && !at_edge(b) && a.rect.top < b.rect.bottom && a.rect.bottom > b.rect.top; };
    std::vector<Control*> row;
    std::vector<Control*> right_side;
    std::vector<int> chained;
    std::vector<LONG> spacing;
    std::vector<LONG> slack;
    std::vector<int> reach;
    auto widen = [&](Control& control, int missing) {
        row.clear();
        right_side.clear();
        for (Control& other : controls)
        {
            if (same_row(control, other))
            {
                row.push_back(&other);
                if (other.rect.left >= control.rect.right)
                {
                    right_side.push_back(&other);
                }
            }
        }
        std::sort(right_side.begin(), right_side.end(), [](const Control* a, const Control* b) { return a->rect.left < b->rect.left; });
        const auto first_field = std::find_if(right_side.begin(), right_side.end(), [&](const Control* other) {
            return other->field && std::any_of(controls.begin(), controls.end(), [&](const Control& field) { return &field != other && field.field && field.rect.left == other->rect.left; });
        });
        Control* next = first_field != right_side.end() ? *first_field : right_side.empty() ? nullptr
                                                                                            : right_side.front();
        const LONG end = first_field != right_side.end() ? (*first_field)->rect.left - gap : right_limit(control);
        right_side.erase(first_field, right_side.end());
        const size_t count = right_side.size();
        chained.assign(count, -1);
        spacing.resize(count);
        slack.resize(count);
        reach.resize(count);
        auto previous_right = [&](size_t i) { return chained[i] < 0 ? control.rect.right : right_side[static_cast<size_t>(chained[i])]->rect.right; };
        for (size_t i = 0; i < count; ++i)
        {
            const Control* other = right_side[i];
            for (size_t j = 0; j < i; ++j)
            {
                chained[i] = other->rect.top < right_side[j]->rect.bottom && other->rect.bottom > right_side[j]->rect.top ? static_cast<int>(j) : chained[i];
            }
            const LONG previous = previous_right(i);
            const int fit = other->push ? 0 : needed(*other);
            spacing[i] = std::min(static_cast<LONG>(gap), other->rect.left - previous);
            slack[i] = fit > 0 ? std::max(0, width(other->rect) - fit) : 0;
            reach[i] = (chained[i] < 0 ? 0 : reach[static_cast<size_t>(chained[i])]) + other->rect.left - previous - spacing[i] + slack[i];
        }
        int available = count ? INT_MAX : std::max(0, static_cast<int>(end - control.rect.right));
        for (size_t i = 0; i < count; ++i)
        {
            if (std::find(chained.begin() + static_cast<std::ptrdiff_t>(i) + 1, chained.end(), static_cast<int>(i)) == chained.end())
            {
                available = std::min(available, reach[i] + std::max(0, static_cast<int>(end - right_side[i]->rect.right)));
            }
        }
        const int grow = std::clamp(available, 0, missing);
        control.rect.right += grow;
        missing -= grow;
        for (size_t i = 0; i < count; ++i)
        {
            const LONG move = std::max(0L, previous_right(i) + spacing[i] - right_side[i]->rect.left);
            shift(*right_side[i], move);
            right_side[i]->rect.right -= std::min(move, slack[i]);
        }
        if (missing > 0 && next && next->field)
        {
            const LONG column = next->rect.left;
            int take = missing;
            for (const Control& field : controls)
            {
                take = field.field && field.rect.left == column ? std::min(take, shrinkable(field)) : take;
            }
            for (Control& field : controls)
            {
                field.rect.left += field.field && field.rect.left == column ? take : 0;
            }
            control.rect.right += take;
            missing -= take;
        }
        if (missing > 0 && control.push)
        {
            std::vector<Control*> cluster = {&control};
            for (bool added = true; added;)
            {
                added = false;
                for (Control* other : row)
                {
                    if (other->push && std::find(cluster.begin(), cluster.end(), other) == cluster.end() && other->rect.right <= cluster.back()->rect.left &&
                        other->rect.right >= cluster.back()->rect.left - 3 * gap)
                    {
                        cluster.push_back(other);
                        added = true;
                    }
                }
            }
            LONG limit = left_limit(control);
            Control* before = nullptr;
            for (Control* other : row)
            {
                if (std::find(cluster.begin(), cluster.end(), other) == cluster.end() && other->rect.right <= cluster.back()->rect.left && other->rect.right + gap > limit)
                {
                    limit = other->rect.right + gap;
                    before = other;
                }
            }
            int take = std::clamp(static_cast<int>(cluster.back()->rect.left - limit), 0, missing);
            if (before && before->field)
            {
                const int shrink = std::min(missing - take, shrinkable(*before));
                before->rect.right -= shrink;
                take += shrink;
            }
            for (Control* member : cluster)
            {
                if (member == &control)
                {
                    member->rect.left -= take;
                }
                else
                {
                    OffsetRect(&member->rect, -take, 0);
                }
            }
            missing -= take;
        }
        return missing;
    };
    MONITORINFO monitor = {sizeof(monitor)};
    RECT window = {};
    GetMonitorInfoW(MonitorFromWindow(dialog, MONITOR_DEFAULTTONEAREST), &monitor);
    GetWindowRect(dialog, &window);
    int room = std::max(0, width(monitor.rcWork) - width(window));
    for (int pass = 0; pass < 4; ++pass)
    {
        for (Control* control : order)
        {
            const int missing = needed(*control) - width(control->rect);
            control->short_by = missing > 0 && !at_edge(*control) ? widen(*control, missing) : 0;
        }
        int grow = 0;
        for (const Control& control : controls)
        {
            if (!control.container && !at_edge(control))
            {
                grow = std::max({grow, control.short_by, static_cast<int>(control.rect.left + std::max(width(control.rect), needed(control)) - content_right)});
            }
        }
        grow = std::min(grow, room);
        if (grow <= 0)
        {
            break;
        }
        room -= grow;
        std::vector<Control*> moving;
        std::vector<Control*> stretching;
        auto anchored = [&](const Control& control) { return std::find(moving.begin(), moving.end(), &control) != moving.end() || std::find(stretching.begin(), stretching.end(), &control) != stretching.end(); };
        auto stretches = [&](const Control& control) { return control.field || control.group || control.short_by > 0 || control.rect.left <= content_left + gap; };
        for (Control& control : controls)
        {
            if (!control.container && !at_edge(control) && control.rect.right >= content_right - gap)
            {
                (stretches(control) ? stretching : moving).push_back(&control);
            }
        }
        for (size_t i = 0; i < moving.size(); ++i)
        {
            for (Control& other : controls)
            {
                if (same_row(*moving[i], other) && other.rect.right <= moving[i]->rect.left && other.rect.right >= moving[i]->rect.left - 3 * gap && !anchored(other))
                {
                    (stretches(other) ? stretching : moving).push_back(&other);
                }
            }
        }
        for (Control& control : controls)
        {
            if (at_edge(control))
            {
                moving.push_back(&control);
            }
        }
        for (Control* control : stretching)
        {
            control->rect.right += grow;
        }
        for (Control* control : moving)
        {
            shift(*control, grow);
        }
        content_right += grow;
    }
    GrowDialogWidth(dialog, client.right + content_right - designed_right);
    for (Control& control : controls)
    {
        const LONG margin = control.container ? control.container->initial.right - control.initial.right : 0;
        if (control.field && control.container && margin <= 3 * gap)
        {
            control.rect.right = std::max(control.rect.right, control.container->rect.right - margin);
        }
        if (!EqualRect(&control.rect, &control.initial))
        {
            SetWindowPos(control.hwnd, nullptr, control.rect.left, control.rect.top, width(control.rect), control.rect.bottom - control.rect.top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    for (const auto& [hwnd, index] : overlays)
    {
        const Control& group = controls[index];
        if (!EqualRect(&group.rect, &group.initial))
        {
            SetWindowPos(hwnd, nullptr, group.rect.left, group.rect.top, width(group.rect), group.rect.bottom - group.rect.top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
}

void KeepComboHeight(HWND combo, HWND edit)
{
    MatchComboHeight(combo, edit);
    SetWindowSubclass(combo, ComboHeightProc, kComboHeightSubclassId, reinterpret_cast<DWORD_PTR>(edit));
}

void AttachThemedBorder(HWND control)
{
    if (!control || GetWindowSubclass(control, ThemedBorderProc, kThemedBorderSubclassId, nullptr))
    {
        return;
    }
    if (SetWindowSubclass(control, ThemedBorderProc, kThemedBorderSubclassId, 0))
    {
        SetThinBorder(control);
    }
}

void DrawSizeGrip(HWND window, HDC hdc)
{
    const UniqueNative<HTHEME, CloseThemeData> theme(OpenThemeData(window, VSCLASS_STATUS));
    RECT grip = SizeGripRect(window, theme.get());
    if (!theme || FAILED(DrawThemeBackground(theme.get(), hdc, SP_GRIPPER, 0, &grip, nullptr)))
    {
        DrawFrameControl(hdc, &grip, DFC_SCROLL, DFCS_SCROLLSIZEGRIP);
    }
}

void EraseDialogBackground(HWND dialog, HDC hdc, HBRUSH background)
{
    RECT rect = {};
    GetClientRect(dialog, &rect);
    FillRect(hdc, &rect, background);
    if (Resizable(dialog))
    {
        DrawSizeGrip(dialog, hdc);
    }
}

bool IsOnSizeGrip(HWND dialog, LPARAM screen_point)
{
    if (!Resizable(dialog))
    {
        return false;
    }
    const UniqueNative<HTHEME, CloseThemeData> theme(OpenThemeData(dialog, VSCLASS_STATUS));
    const RECT grip = SizeGripRect(dialog, theme.get());
    POINT point = {GET_X_LPARAM(screen_point), GET_Y_LPARAM(screen_point)};
    ScreenToClient(dialog, &point);
    return PtInRect(&grip, point) != FALSE;
}

void CollapseSection(HWND dialog, int control_id)
{
    const auto for_each_child = [dialog](auto&& visit) {
        for (HWND child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
        {
            RECT rect = {};
            if ((GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE) && GetWindowRect(child, &rect))
            {
                visit(child, rect);
            }
        }
    };
    RECT control = {};
    if (!GetWindowRect(GetDlgItem(dialog, control_id), &control))
    {
        return;
    }
    RECT band = control;
    bool grouped = false;
    for_each_child([&](HWND child, const RECT& rect) {
        if (ClassIs(child, WC_BUTTONW) && (GetWindowLongPtrW(child, GWL_STYLE) & BS_TYPEMASK) == BS_GROUPBOX && rect.top <= control.top && rect.bottom >= control.bottom)
        {
            band = rect;
            grouped = true;
        }
    });
    if (!grouped)
    {
        for_each_child([&](HWND, const RECT& rect) {
            if (rect.top < control.bottom && rect.bottom > control.top)
            {
                band.top = std::min(band.top, rect.top);
                band.bottom = std::max(band.bottom, rect.bottom);
            }
        });
    }
    LONG next_top = LONG_MAX;
    for_each_child([&](HWND, const RECT& rect) {
        if (rect.top >= band.bottom)
        {
            next_top = std::min(next_top, rect.top);
        }
    });
    const LONG shift = (next_top == LONG_MAX ? band.bottom : next_top) - band.top;
    for_each_child([&](HWND child, RECT rect) {
        if (rect.top >= band.top && rect.bottom <= band.bottom)
        {
            ShowWindow(child, SW_HIDE);
        }
        else if (rect.top >= band.bottom)
        {
            MapWindowPoints(nullptr, dialog, reinterpret_cast<POINT*>(&rect), 2);
            SetWindowPos(child, nullptr, rect.left, rect.top - shift, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    });
    RECT window = {};
    GetWindowRect(dialog, &window);
    SetWindowPos(dialog, nullptr, 0, 0, window.right - window.left, window.bottom - window.top - shift, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

} // namespace win32ui
