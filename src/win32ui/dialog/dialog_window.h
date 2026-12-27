// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/dialog/dialog_resizer.h"
#include "win32ui/gdi/fonts.h"
#include "win32ui/window_metrics.h"

#include <windows.h>

#include <initializer_list>
#include <vector>

namespace win32ui
{

// prepare translates template texts, lifts text limits and keeps editable template fields to one line
bool RegisterDialogClass(HINSTANCE instance, const wchar_t* class_name, bool prepare, int icon);

// ui thread only, cancellation must not pump messages
class ModalScope
{
  public:
    ModalScope(void (*cancel)(void* context) = nullptr, void* context = nullptr);
    ~ModalScope();
    ModalScope(const ModalScope&) = delete;
    ModalScope& operator=(const ModalScope&) = delete;
};

int ModalDepth();
// modeless dialogs stay open
void CancelOpenDialogs();

// drop-down lists get the height of the first single-line edit
class DialogWindow
{
  public:
    virtual ~DialogWindow() = default;
    // both show the error of a dialog that can't open or ends with -1
    INT_PTR RunModal(HWND owner, const wchar_t* template_name);
    // the owner must route keyboard messages for modeless dialogs
    bool OpenModeless(HWND owner, const wchar_t* template_name);
    void End(INT_PTR result);

    HWND hwnd() const noexcept
    {
        return hwnd_;
    }

  protected:
    virtual void OnCreate() = 0;

    virtual void OnLayout(int, int)
    {
    }

    virtual bool OnCommand(int id, int code, HWND control);
    virtual LRESULT OnNotify(NMHDR* header, bool* handled);
    virtual bool OnMessage(UINT message, WPARAM wparam, LPARAM lparam, LRESULT* result);

    virtual HWND initial_focus() const
    {
        return nullptr;
    }

    // the object may delete itself here
    virtual void OnDestroyed()
    {
    }

    static DialogWindow* FromWindow(HWND window) noexcept;

    const FontSet& fonts() const noexcept
    {
        return fonts_;
    }

    UINT dpi() const noexcept
    {
        return fonts_.dpi();
    }

    int Px(int dip) const
    {
        return Scale(dip, dpi());
    }

    int TextPx(int dip) const
    {
        return Px(fonts_.Grow(dip));
    }

    void Relayout();
    friend void AnchorDialogControls(HWND dialog, std::initializer_list<AnchorRule> rules);

    INT_PTR RunUnreported(HWND owner, const wchar_t* template_name);

    int min_width_dip_ = 320;
    int min_height_dip_ = 160;
    HWND place_on_ = nullptr;

  private:
    friend bool RegisterDialogClass(HINSTANCE instance, const wchar_t* class_name, bool prepare, int icon);
    friend void EndDialogWindow(HWND dialog, INT_PTR result);
    friend void CancelOpenDialogs();
    friend HWND ModalOwner(HWND owner);
    friend bool TranslateModelessDialog(MSG* message);
    friend void ReapplyFontsToDialogs();
    friend HMONITOR OpeningMonitor(HWND dialog, RECT* target);
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam);
    void ApplyFonts(HFONT previous);
    void ChangeFonts(FontSet& next, int from, int to, const RECT* rect);
    void ReapplyFont();
    void FinishControls(const std::vector<HWND>& from_template);
    bool CreateTemplateWindow(HWND root_owner, const wchar_t* template_name);
    void InitTemplate();
    void ScaleControls(UINT from_dpi, UINT to_dpi);
    void CenterOnOwner();
    void FocusInitial();

    HWND hwnd_ = nullptr;
    FontSet fonts_;
    HFONT template_font_ = nullptr;
    std::vector<AnchorRule> anchors_;
    DialogResizer resizer_;
    bool created_ = false;
    bool done_ = false;
    bool modeless_ = false;
    INT_PTR result_ = IDCANCEL;
    DWORD error_ = ERROR_SUCCESS;
};

using ProcDialogLayout = void (*)(HWND dialog, int width, int height, const FontSet& fonts);
// proc gets nothing before WM_INITDIALOG, param is in DWLP_USER by then
INT_PTR RunProcDialog(HWND owner, const wchar_t* template_name, DLGPROC proc, LPARAM param, ProcDialogLayout layout = nullptr);
HWND OpenProcDialog(const wchar_t* template_name, DLGPROC proc, LPARAM param, HWND place_on);
void EndDialogWindow(HWND dialog, INT_PTR result);
// IDOK and IDCANCEL stay at the bottom right without a rule
void AnchorDialogControls(HWND dialog, std::initializer_list<AnchorRule> rules);

} // namespace win32ui
