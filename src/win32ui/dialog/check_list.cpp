// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/dialog/check_list.h"

#include "win32ui/dialog/dialog_layout.h"
#include "win32ui/dialog/dialog_layout_internal.h"
#include "win32ui/dialog/dialog_metrics.h"
#include "win32ui/dialog/dialog_window.h"
#include "win32ui/dialog/dialog_window_internal.h"
#include "win32ui/text/text.h"
#include "win32ui/window_metrics.h"

#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>
#include <climits>

namespace win32ui
{

namespace
{

constexpr int kSelectAllId = 2401;
constexpr int kClearAllId = 2402;
constexpr int kColumns = 3;
constexpr int kColumnWidthDip = 310;
constexpr int kRowPitch = 22;

class CheckListDialog final : public DialogWindow
{
  public:
    CheckListDialog(const CheckListSpec& spec, std::vector<size_t> checked)
        : spec_(spec), checked_(std::move(checked))
    {
    }

    std::vector<size_t>& checked() noexcept
    {
        return checked_;
    }

  protected:
    HWND initial_focus() const override
    {
        return checks_.empty() ? nullptr : checks_.front();
    }

    void OnCreate() override
    {
        SetWindowTextW(hwnd(), std::wstring(spec_.title).c_str());
        select_all_ = GetDlgItem(hwnd(), kSelectAllId);
        clear_all_ = GetDlgItem(hwnd(), kClearAllId);
        ok_button_ = GetDlgItem(hwnd(), IDOK);
        cancel_button_ = GetDlgItem(hwnd(), IDCANCEL);
        SetWindowTextW(select_all_, Text(L"Select All"));
        SetWindowTextW(clear_all_, Text(L"Clear All"));
        SetWindowTextW(ok_button_, Text(L"OK"));
        SetWindowTextW(cancel_button_, Text(L"Cancel"));
        // check boxes precede template buttons in tab order
        HWND previous = HWND_TOP;
        for (size_t index = 0; index < spec_.labels.size(); ++index)
        {
            HWND check = CreateWindowExW(0, L"BUTTON", spec_.labels[index].c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 0, 0, 0, hwnd(), nullptr, nullptr, nullptr);
            if (!check)
            {
                End(-1);
                return;
            }
            SetWindowSubclass(check, CheckProc, 0, reinterpret_cast<DWORD_PTR>(this));
            SetWindowPos(check, previous, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            previous = check;
            const bool checked = std::find(checked_.begin(), checked_.end(), index) != checked_.end();
            Button_SetCheck(check, checked ? BST_CHECKED : BST_UNCHECKED);
            // set font for measurement, dialog reapplies it after OnCreate
            SendMessageW(check, WM_SETFONT, reinterpret_cast<WPARAM>(fonts().ui()), FALSE);
            checks_.push_back(check);
        }
        // made for every list, a DPI change can make the rows outgrow the work area
        scroll_ = CreateControl(hwnd(), WC_SCROLLBARW, L"", SBS_VERT, 0);
        if (!scroll_)
        {
            End(-1);
            return;
        }
        FitToWorkArea();
    }

    void OnLayout(int width, int height) override
    {
        if (fit_dpi_ != dpi())
        {
            FitToWorkArea();
            Relayout();
            return;
        }
        const int padding = Px(metrics::kDialogContentMargin);
        const int column_gap = Px(metrics::kBlockGap);
        const int row_step = TextPx(kRowPitch);
        const int button_height = TextPx(metrics::kButtonHeight);
        const int button_gap = Px(metrics::kButtonGap);
        const int select_all_width = std::max(Px(100), TextFitWidth(select_all_));
        const int clear_all_width = std::max(Px(90), TextFitWidth(clear_all_));
        const int button_y = height - Px(metrics::kDialogButtonBottomMargin) - button_height;
        PlaceButtonRow({ok_button_, cancel_button_}, width - Px(metrics::kDialogButtonRightMargin), button_y, Px(metrics::kButtonMinWidth), button_height, button_gap);
        if (GrowDialogWidth(hwnd(), ContentWidth(columns_)))
        {
            return;
        }
        int x = padding;
        for (int column = 0; column < columns_; ++column)
        {
            const int column_width = ColumnWidth(column, columns_);
            for (int row = 0; row < rows_per_column_ && column * rows_per_column_ + row < static_cast<int>(checks_.size()); ++row)
            {
                // rows outside the viewport wait above the client, tab and arrow keys still reach them
                const bool shown = row >= top_row_ && row < top_row_ + visible_rows_;
                Place(checks_[static_cast<size_t>(column * rows_per_column_ + row)], x, shown ? padding + (row - top_row_) * row_step : -row_step, column_width, TextPx(metrics::kCheckHeight));
            }
            x += column_width + column_gap;
        }
        Place(scroll_, x, padding, SystemMetricForDpi(SM_CXVSCROLL, dpi()), std::min(rows_per_column_, visible_rows_) * row_step);
        Place(select_all_, padding, button_y, select_all_width, button_height);
        Place(clear_all_, padding + select_all_width + button_gap, button_y, clear_all_width, button_height);
    }

    bool OnCommand(int id, int, HWND) override
    {
        switch (id)
        {
        case kSelectAllId:
        case kClearAllId:
            for (HWND check : checks_)
            {
                Button_SetCheck(check, id == kSelectAllId ? BST_CHECKED : BST_UNCHECKED);
            }
            return true;
        case IDOK:
            {
                std::vector<size_t> checked;
                for (size_t index = 0; index < checks_.size(); ++index)
                {
                    if (Button_GetCheck(checks_[index]) == BST_CHECKED)
                    {
                        checked.push_back(index);
                    }
                }
                if (spec_.accept && !spec_.accept(spec_.context, hwnd(), checked))
                {
                    return true;
                }
                checked_ = std::move(checked);
                End(IDOK);
                return true;
            }
        default:
            return false;
        }
    }

    bool OnMessage(UINT message, WPARAM wparam, LPARAM lparam, LRESULT* result) override
    {
        if (message == WM_MOUSEWHEEL)
        {
            UINT lines = 3;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
            wheel_ += GET_WHEEL_DELTA_WPARAM(wparam);
            const int notches = wheel_ / WHEEL_DELTA;
            wheel_ -= notches * WHEEL_DELTA;
            ScrollTo(top_row_ - notches * static_cast<int>(std::min<UINT>(lines, static_cast<UINT>(visible_rows_))));
        }
        else if (message == WM_VSCROLL && scroll_ && reinterpret_cast<HWND>(lparam) == scroll_)
        {
            SCROLLINFO info = {sizeof(info), SIF_TRACKPOS};
            GetScrollInfo(scroll_, SB_CTL, &info);
            switch (LOWORD(wparam))
            {
            case SB_LINEUP:
                ScrollTo(top_row_ - 1);
                break;
            case SB_LINEDOWN:
                ScrollTo(top_row_ + 1);
                break;
            case SB_PAGEUP:
                ScrollTo(top_row_ - visible_rows_);
                break;
            case SB_PAGEDOWN:
                ScrollTo(top_row_ + visible_rows_);
                break;
            case SB_THUMBTRACK:
            case SB_THUMBPOSITION:
                ScrollTo(info.nTrackPos);
                break;
            case SB_TOP:
                ScrollTo(0);
                break;
            case SB_BOTTOM:
                ScrollTo(rows_per_column_);
                break;
            default:
                break;
            }
        }
        else
        {
            return false;
        }
        *result = 0;
        return true;
    }

  private:
    static LRESULT CALLBACK CheckProc(HWND check, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR dialog)
    {
        if (message == WM_SETFOCUS)
        {
            auto* self = reinterpret_cast<CheckListDialog*>(dialog);
            self->ScrollTo(self->TopRowShowing(check));
        }
        else if (message == WM_NCDESTROY)
        {
            RemoveWindowSubclass(check, CheckProc, id);
        }
        return DefSubclassProc(check, message, wparam, lparam);
    }

    void FitToWorkArea()
    {
        const HMONITOR target = fit_dpi_ ? MonitorFromWindow(hwnd(), MONITOR_DEFAULTTONEAREST) : OpeningMonitor(hwnd());
        fit_dpi_ = dpi();
        columns_ = kColumns;
        const int buttons_height = Px(metrics::kDialogContentMargin) + Px(metrics::kButtonGap) + TextPx(metrics::kButtonHeight) + Px(metrics::kDialogButtonBottomMargin);
        MONITORINFO monitor = {sizeof(monitor)};
        RECT window = {};
        RECT client = {};
        if (GetMonitorInfoW(target, &monitor) && GetWindowRect(hwnd(), &window) && GetClientRect(hwnd(), &client))
        {
            const int frame = window.right - window.left - client.right;
            const int room = monitor.rcWork.right - monitor.rcWork.left - frame;
            const int rows_room = monitor.rcWork.bottom - monitor.rcWork.top - (window.bottom - window.top - client.bottom) - buttons_height;
            visible_rows_ = std::max(1, rows_room / TextPx(kRowPitch));
            while (columns_ > 1 && ContentWidth(columns_) > room)
            {
                --columns_;
            }
            if (client.right > room)
            {
                SetWindowPos(hwnd(), nullptr, 0, 0, ContentWidth(columns_) + frame, window.bottom - window.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
        rows_per_column_ = Rows(columns_);
        top_row_ = std::clamp(TopRowShowing(GetFocus()), 0, std::max(0, rows_per_column_ - visible_rows_));
        const SCROLLINFO info = {sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS, 0, rows_per_column_ - 1, static_cast<UINT>(visible_rows_), top_row_};
        SetScrollInfo(scroll_, SB_CTL, &info, FALSE);
        ShowWindow(scroll_, rows_per_column_ > visible_rows_ ? SW_SHOWNA : SW_HIDE);
        FitDialogHeight(hwnd(), std::min(rows_per_column_, visible_rows_) * TextPx(kRowPitch) + buttons_height);
    }

    void ScrollTo(int row)
    {
        row = std::clamp(row, 0, std::max(0, rows_per_column_ - visible_rows_));
        if (row != top_row_)
        {
            top_row_ = row;
            SetScrollPos(scroll_, SB_CTL, row, TRUE);
            Relayout();
        }
    }

    int TopRowShowing(HWND check) const
    {
        const auto found = std::find(checks_.begin(), checks_.end(), check);
        if (found == checks_.end())
        {
            return top_row_;
        }
        const int row = static_cast<int>(found - checks_.begin()) % rows_per_column_;
        return std::clamp(top_row_, row - visible_rows_ + 1, row);
    }

    int Rows(int columns) const
    {
        return std::max(1, (static_cast<int>(checks_.size()) + columns - 1) / columns);
    }

    int ColumnWidth(int column, int columns) const
    {
        const int count = static_cast<int>(checks_.size());
        const int rows = Rows(columns);
        int width = Px(kColumnWidthDip);
        for (int index = column * rows; index < std::min(count, (column + 1) * rows); ++index)
        {
            width = std::max(width, TextFitWidth(checks_[static_cast<size_t>(index)]));
        }
        return width;
    }

    int ContentWidth(int columns) const
    {
        const int gap = Px(metrics::kBlockGap);
        const int button_gap = Px(metrics::kButtonGap);
        int checks_width = 0;
        for (int column = 0; column < columns; ++column)
        {
            checks_width += ColumnWidth(column, columns) + (column ? gap : 0);
        }
        const int buttons_width = std::max(Px(100), TextFitWidth(select_all_)) + std::max(Px(90), TextFitWidth(clear_all_)) +
                                  2 * std::max(Px(metrics::kButtonMinWidth), std::max(TextFitWidth(ok_button_), TextFitWidth(cancel_button_))) + 3 * button_gap;
        const int scroll_width = Rows(columns) > visible_rows_ ? gap + SystemMetricForDpi(SM_CXVSCROLL, dpi()) : 0;
        return Px(metrics::kDialogContentMargin) + std::max(checks_width + scroll_width, buttons_width) + Px(metrics::kDialogButtonRightMargin);
    }

    const CheckListSpec& spec_;
    std::vector<size_t> checked_;
    std::vector<HWND> checks_;
    HWND select_all_ = nullptr;
    HWND clear_all_ = nullptr;
    HWND ok_button_ = nullptr;
    HWND cancel_button_ = nullptr;
    HWND scroll_ = nullptr;
    int columns_ = kColumns;
    int rows_per_column_ = 1;
    int visible_rows_ = INT_MAX;
    int top_row_ = 0;
    int wheel_ = 0;
    UINT fit_dpi_ = 0;
};

}

DWORD PickChecks(HWND owner, const CheckListSpec& spec, std::vector<size_t>* checked)
{
    if (!checked)
    {
        return ERROR_INVALID_PARAMETER;
    }
    CheckListDialog dialog(spec, *checked);
    if (const INT_PTR result = dialog.RunModal(owner, L"WIN32UI_CHECK_LIST"); result != IDOK)
    {
        return result == -1 && GetLastError() ? GetLastError() : ERROR_CANCELLED;
    }
    *checked = std::move(dialog.checked());
    return 0;
}

}
