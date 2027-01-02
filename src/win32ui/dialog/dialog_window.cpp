// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/dialog/dialog_window.h"

#include "win32ui/accessible_name.h"
#include "win32ui/dialog/dialog_layout.h"
#include "win32ui/dialog/dialog_layout_internal.h"
#include "win32ui/dialog/dialog_window_internal.h"
#include "win32ui/dialog/edit.h"
#include "win32ui/dialog/message_dialog.h"
#include "win32ui/gdi/fonts_internal.h"
#include "win32ui/handle_owner.h"
#include "win32ui/list_view/list_view_internal.h"
#include "win32ui/system_api.h"
#include "win32ui/text/text.h"
#include "win32ui/text/text_internal.h"
#include "win32ui/theme/palette.h"
#include "win32ui/theme/theme.h"
#include "win32ui/theme/theme_internal.h"
#include "win32ui/window.h"

#include <commctrl.h>
#include <shlwapi.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

namespace win32ui
{

namespace
{

constexpr UINT kDpiChangedMessage = 0x02E0;
constexpr DWORD kDialogDpiDisableAll = 0x0001;
constexpr int kObjectOffset = (DLGWINDOWEXTRA + 7) & ~7;

std::wstring g_class_name;
ATOM g_class_atom = 0;
HINSTANCE g_class_instance = nullptr;
bool g_prepare = false;
bool g_caption_icon = false;
DialogWindow* g_creating = nullptr;

struct ModalCancel
{
    void (*cancel)(void* context);
    void* context;
};

std::vector<ModalCancel> g_modal_scopes;

std::vector<HWND> g_open_dialogs;

void PrepareDialog(HWND dialog)
{
    TranslateWindowTexts(dialog);
    for (HWND child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
    {
        if (ClassIs(child, WC_COMBOBOXW))
        {
            SendMessageW(child, CB_LIMITTEXT, 0, 0);
        }
        else if (ClassIs(child, WC_EDITW))
        {
            SendMessageW(child, EM_SETLIMITTEXT, 0, 0);
            const LONG_PTR style = GetWindowLongPtrW(child, GWL_STYLE);
            if ((style & ES_MULTILINE) && !(style & ES_READONLY))
            {
                KeepSingleLine(child);
            }
        }
    }
}

void ApplyThemeToDialog(HWND dialog)
{
    struct Selection
    {
        HWND edit;
        DWORD start;
        DWORD end;
    };

    std::vector<Selection> selections;
    for (HWND child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
    {
        COMBOBOXINFO info = {sizeof(info)};
        if (ClassIs(child, WC_COMBOBOXW) && GetComboBoxInfo(child, &info) && info.hwndItem && info.hwndItem != child)
        {
            Selection selection = {info.hwndItem, 0, 0};
            SendMessageW(info.hwndItem, EM_GETSEL, reinterpret_cast<WPARAM>(&selection.start), reinterpret_cast<LPARAM>(&selection.end));
            selections.push_back(selection);
        }
    }
    ApplyThemeToWindow(dialog);
    AddSelectAllShortcut(dialog);
    for (const Selection& selection : selections)
    {
        SendMessageW(selection.edit, EM_SETSEL, selection.start, selection.end);
    }
}

bool PressDefaultOnReturn(HWND dialog, const MSG& message)
{
    if (message.message != WM_KEYDOWN || message.wParam != VK_RETURN || GetKeyState(VK_CONTROL) < 0 || !IsChild(dialog, message.hwnd))
    {
        return false;
    }
    const LONG_PTR style = GetWindowLongPtrW(message.hwnd, GWL_STYLE);
    if ((style & (ES_MULTILINE | ES_WANTRETURN)) != ES_MULTILINE || !ClassIs(message.hwnd, WC_EDITW))
    {
        return false;
    }
    const LRESULT default_id = SendMessageW(dialog, DM_GETDEFID, 0, 0);
    if (HIWORD(default_id) != DC_HASDEFID)
    {
        return false;
    }
    const WORD id = LOWORD(default_id);
    const HWND button = GetDlgItem(dialog, id);
    // dialog manager also sends default commands without a matching control
    if (!button || IsWindowEnabled(button))
    {
        SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), reinterpret_cast<LPARAM>(button));
    }
    return true;
}

std::vector<BYTE> LoadDialogTemplate(const wchar_t* name)
{
    const HINSTANCE instance = g_class_instance;
    const HRSRC resource = FindResourceW(instance, name, RT_DIALOG);
    const HGLOBAL loaded = resource ? LoadResource(instance, resource) : nullptr;
    const auto* data = loaded ? static_cast<const BYTE*>(LockResource(loaded)) : nullptr;
    const size_t size = data ? SizeofResource(instance, resource) : 0;
    const auto word = [&](size_t offset) { return offset + 2 <= size ? *reinterpret_cast<const WORD*>(data + offset) : WORD{0}; };
    // DLGTEMPLATEEX, 26 byte header, style at byte 12, item count at byte 16
    if (size < 26 || word(0) != 1 || word(2) != 0xFFFF)
    {
        if (data)
        {
            SetLastError(ERROR_INVALID_DATA);
        }
        return {};
    }
    const auto skip = [&](size_t offset) {
        if (word(offset) == 0xFFFF)
        {
            return offset + 4;
        }
        while (word(offset))
        {
            offset += 2;
        }
        return offset + 2;
    };
    const size_t window_class = skip(26);
    const size_t title = skip(window_class);
    const size_t font = skip(title);
    DWORD style = 0;
    std::memcpy(&style, data + 12, sizeof(style));
    size_t items = font;
    if (style & DS_SETFONT)
    {
        for (items = font + 6; word(items); items += 2)
        {
        }
        items += 2;
    }
    // template without items can end before the padding
    const size_t aligned = (items + 3) & ~size_t{3};
    if (items > size || (aligned > size && word(16) != 0))
    {
        SetLastError(ERROR_INVALID_DATA);
        return {};
    }
    items = std::min(aligned, size);

    std::vector<BYTE> patched(data, data + window_class);
    const DWORD patched_style = (style & ~WS_VISIBLE) | DS_SETFONT;
    std::memcpy(patched.data() + 12, &patched_style, sizeof(patched_style));
    const auto append = [&](const void* bytes, size_t count) {
        patched.insert(patched.end(), static_cast<const BYTE*>(bytes), static_cast<const BYTE*>(bytes) + count);
    };
    append(g_class_name.c_str(), (g_class_name.size() + 1) * sizeof(wchar_t));
    append(data + title, font - title);
    const LOGFONTW ui = UIFontLogFont(USER_DEFAULT_SCREEN_DPI);
    const WORD header[] = {static_cast<WORD>(MulDiv(std::abs(ui.lfHeight), 72, USER_DEFAULT_SCREEN_DPI)), static_cast<WORD>(ui.lfWeight), static_cast<WORD>(ui.lfItalic | (ui.lfCharSet << 8))};
    append(header, sizeof(header));
    append(ui.lfFaceName, (std::wcslen(ui.lfFaceName) + 1) * sizeof(wchar_t));
    patched.resize((patched.size() + 3) & ~size_t{3});
    append(data + items, size - items);
    return patched;
}

class ProcDialog final : public DialogWindow
{
  public:
    ProcDialog(DLGPROC proc, LPARAM param, HWND place_on = nullptr)
        : proc_(proc), param_(param)
    {
        place_on_ = place_on;
    }

    bool owned = false;
    ProcDialogLayout layout = nullptr;

  protected:
    void OnCreate() override
    {
        SetWindowLongPtrW(hwnd(), DWLP_USER, param_);
        started_ = true;
        if (proc_(hwnd(), WM_INITDIALOG, reinterpret_cast<WPARAM>(GetNextDlgTabItem(hwnd(), nullptr, FALSE)), param_))
        {
            focus_ = GetNextDlgTabItem(hwnd(), nullptr, FALSE);
        }
        else
        {
            HWND focused = GetFocus();
            focus_ = IsChild(hwnd(), focused) ? focused : nullptr;
        }
    }

    void OnLayout(int width, int height) override
    {
        if (layout)
        {
            layout(hwnd(), width, height, fonts());
        }
    }

    bool OnMessage(UINT message, WPARAM wparam, LPARAM lparam, LRESULT* result) override
    {
        if (!started_)
        {
            return false;
        }
        // closing an owned modeless dialog deletes this object
        HWND dialog = hwnd();
        SetWindowLongPtrW(dialog, DWLP_MSGRESULT, 0);
        const INT_PTR handled = proc_(dialog, message, wparam, lparam);
        if (!IsWindow(dialog))
        {
            *result = 0;
            return true;
        }
        if (!handled)
        {
            return false;
        }
        const bool direct = message == WM_CHARTOITEM || message == WM_COMPAREITEM || message == WM_QUERYDRAGICON || message == WM_VKEYTOITEM ||
                            (message >= WM_CTLCOLORMSGBOX && message <= WM_CTLCOLORSTATIC);
        *result = direct ? handled : GetWindowLongPtrW(dialog, DWLP_MSGRESULT);
        return true;
    }

    HWND initial_focus() const override
    {
        return focus_ && IsWindow(focus_) ? focus_ : nullptr;
    }

    void OnDestroyed() override
    {
        if (owned)
        {
            delete this;
        }
    }

  private:
    DLGPROC proc_ = nullptr;
    LPARAM param_ = 0;
    HWND focus_ = nullptr;
    bool started_ = false;
};

// windows takes the name of a field only from a label or group box before it
void NameControls(const std::vector<HWND>& controls)
{
    for (HWND control : controls)
    {
        HWND source = ClassIs(control, WC_LISTVIEWW) ? control : nullptr;
        if (ClassIs(control, WC_EDITW) || ClassIs(control, WC_COMBOBOXW))
        {
            const HWND option = GetWindow(control, GW_HWNDPREV);
            const LRESULT code = option ? SendMessageW(option, WM_GETDLGCODE, 0, 0) : 0;
            source = (code & DLGC_BUTTON) && !(code & (DLGC_DEFPUSHBUTTON | DLGC_UNDEFPUSHBUTTON)) ? option : nullptr;
        }
        std::wstring name = source ? WindowText(source) : std::wstring();
        if (!name.empty())
        {
            SHStripMneumonicW(name.data());
            SetAccessibleName(control, name.c_str());
        }
    }
}

void ShowOpenFailure(HWND owner)
{
    const DWORD error = GetLastError();
    ShowError(owner, Text(L"The dialog couldn't be opened."), error);
}

} // namespace

bool RegisterDialogClass(HINSTANCE instance, const wchar_t* class_name, bool prepare, int icon)
{
    if (g_class_atom)
    {
        return true;
    }
    // class atom identifies our dialogs, a name collision has to fail
    WNDCLASSEXW window_class = {sizeof(window_class)};
    window_class.lpfnWndProc = &DialogWindow::WindowProc;
    window_class.style = CS_HREDRAW | CS_VREDRAW;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    UniqueIcon small_icon;
    if (icon)
    {
        window_class.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(icon));
        small_icon.reset(static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(icon), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR)));
        window_class.hIconSm = small_icon.get();
    }
    window_class.lpszClassName = class_name;
    window_class.cbWndExtra = kObjectOffset + sizeof(void*);
    const ATOM atom = RegisterClassExW(&window_class);
    if (!atom)
    {
        return false;
    }
    small_icon.release();
    g_caption_icon = window_class.hIconSm != nullptr || window_class.hIcon != nullptr;
    g_class_name = class_name;
    g_class_atom = atom;
    g_class_instance = instance;
    g_prepare = prepare;
    return true;
}

ModalScope::ModalScope(void (*cancel)(void* context), void* context)
{
    g_modal_scopes.push_back({cancel, context});
}

ModalScope::~ModalScope()
{
    g_modal_scopes.pop_back();
}

int ModalDepth()
{
    return static_cast<int>(g_modal_scopes.size());
}

void CancelOpenDialogs()
{
    for (HWND dialog : g_open_dialogs)
    {
        if (!DialogWindow::FromWindow(dialog)->modeless_)
        {
            PostMessageW(dialog, WM_CLOSE, 0, 0);
        }
    }
    // innermost first, a cancel can end several scopes at once
    for (size_t index = g_modal_scopes.size(); index-- > 0;)
    {
        if (index < g_modal_scopes.size() && g_modal_scopes[index].cancel)
        {
            const ModalCancel scope = g_modal_scopes[index];
            scope.cancel(scope.context);
        }
    }
}

HWND ModalOwner(HWND owner)
{
    HWND root_owner = owner ? GetAncestor(owner, GA_ROOT) : nullptr;
    if (!root_owner || IsWindowEnabled(root_owner))
    {
        return root_owner;
    }
    for (auto open = g_open_dialogs.rbegin(); open != g_open_dialogs.rend(); ++open)
    {
        HWND chain = DialogWindow::FromWindow(*open)->modeless_ ? nullptr : GetWindow(*open, GW_OWNER);
        for (; chain && chain != root_owner; chain = GetWindow(chain, GW_OWNER))
        {
        }
        if (chain)
        {
            return *open;
        }
    }
    return GetLastActivePopup(root_owner);
}

HMONITOR OpeningMonitor(HWND dialog, RECT* target)
{
    HWND around = GetWindow(dialog, GW_OWNER);
    if (const DialogWindow* window = around ? nullptr : DialogWindow::FromWindow(dialog))
    {
        around = window->place_on_;
    }
    RECT rect = {};
    if (!around || !GetWindowRect(around, &rect))
    {
        POINT cursor = {};
        GetCursorPos(&cursor);
        MONITORINFO monitor = {sizeof(monitor)};
        GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &monitor);
        rect = monitor.rcWork;
    }
    if (target)
    {
        *target = rect;
    }
    return MonitorFromPoint({rect.left + (rect.right - rect.left) / 2, rect.top + (rect.bottom - rect.top) / 2}, MONITOR_DEFAULTTONEAREST);
}

void ReapplyThemeToDialogs()
{
    // copy, dialogs can close or open others during theme changes
    const std::vector<HWND> dialogs = g_open_dialogs;
    for (HWND dialog : dialogs)
    {
        if (!IsWindow(dialog))
        {
            continue;
        }
        ApplyThemeToDialog(dialog);
        // lists can have a toolbar and tooltip outside their subtree
        for (HWND child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
        {
            RefreshLibraryControl(child, 0);
        }
        RedrawWindow(dialog, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
    }
}

void ReapplyFontsToDialogs()
{
    const std::vector<HWND> dialogs = g_open_dialogs;
    for (HWND dialog : dialogs)
    {
        if (DialogWindow* window = DialogWindow::FromWindow(dialog))
        {
            window->ReapplyFont();
        }
    }
}

bool TranslateModelessDialog(MSG* message)
{
    const HWND root = GetAncestor(message->hwnd, GA_ROOT);
    const DialogWindow* dialog = DialogWindow::FromWindow(root);
    return dialog && dialog->modeless_ && IsWindowEnabled(root) && (PressDefaultOnReturn(root, *message) || IsDialogMessageW(root, message));
}

INT_PTR RunProcDialog(HWND owner, const wchar_t* template_name, DLGPROC proc, LPARAM param, ProcDialogLayout layout)
{
    ProcDialog dialog(proc, param);
    dialog.layout = layout;
    return dialog.RunModal(owner, template_name);
}

HWND OpenProcDialog(const wchar_t* template_name, DLGPROC proc, LPARAM param, HWND place_on)
{
    auto* dialog = new ProcDialog(proc, param, place_on);
    if (!dialog->OpenModeless(nullptr, template_name))
    {
        delete dialog;
        return nullptr;
    }
    dialog->owned = true;
    return dialog->hwnd();
}

void EndDialogWindow(HWND dialog, INT_PTR result)
{
    if (DialogWindow* window = DialogWindow::FromWindow(dialog))
    {
        window->End(result);
    }
}

void AnchorDialogControls(HWND dialog, std::initializer_list<AnchorRule> rules)
{
    if (DialogWindow* window = DialogWindow::FromWindow(dialog))
    {
        window->anchors_.assign(rules.begin(), rules.end());
        for (const int id : {IDOK, IDCANCEL})
        {
            if (std::ranges::find(rules, id, &AnchorRule::id) == rules.end())
            {
                window->anchors_.push_back({id, kAnchorRight | kAnchorBottom});
            }
        }
    }
}

DialogWindow* DialogWindow::FromWindow(HWND window) noexcept
{
    if (!g_class_atom || !window || GetClassWord(window, GCW_ATOM) != g_class_atom)
    {
        return nullptr;
    }
    return reinterpret_cast<DialogWindow*>(GetWindowLongPtrW(window, kObjectOffset));
}

void DialogWindow::FinishControls(const std::vector<HWND>& from_template)
{
    struct Pass
    {
        HFONT font;
        const std::vector<HWND>* from_template;
    } pass = {fonts_.ui(), &from_template};

    EnumChildWindows(
        hwnd_,
        [](HWND child, LPARAM parameter) -> BOOL {
            const auto* fonts = reinterpret_cast<const Pass*>(parameter);
            if (std::find(fonts->from_template->begin(), fonts->from_template->end(), child) == fonts->from_template->end())
            {
                SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(fonts->font), FALSE);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&pass)
    );

    HWND line = nullptr;
    for (HWND child = GetWindow(hwnd_, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
    {
        if (ClassIs(child, WC_EDITW))
        {
            AttachThemedBorder(child);
            if (!line && !(GetWindowLongPtrW(child, GWL_STYLE) & ES_MULTILINE))
            {
                line = child;
            }
        }
    }
    for (HWND child = line ? GetWindow(hwnd_, GW_CHILD) : nullptr; child; child = GetWindow(child, GW_HWNDNEXT))
    {
        if (ClassIs(child, WC_COMBOBOXW))
        {
            KeepComboHeight(child, line);
        }
    }
}

bool DialogWindow::CreateTemplateWindow(HWND root_owner, const wchar_t* template_name)
{
    if (!g_class_atom)
    {
        SetLastError(ERROR_CLASS_DOES_NOT_EXIST);
        return false;
    }
    const std::vector<BYTE> dialog = LoadDialogTemplate(template_name);
    if (dialog.empty())
    {
        return false;
    }
    min_width_dip_ = 0;
    min_height_dip_ = 0;
    created_ = false;
    done_ = false;
    result_ = IDCANCEL;
    fonts_.Create(WindowDpi(root_owner));
    // no WM_INITDIALOG without a dialog procedure
    g_creating = this;
    const HWND created = CreateDialogIndirectParamW(g_class_instance, reinterpret_cast<const DLGTEMPLATE*>(dialog.data()), root_owner, [](HWND, UINT, WPARAM, LPARAM) -> INT_PTR { return FALSE; }, 0);
    g_creating = nullptr;
    if (modeless_ && done_ && result_ == -1)
    {
        SetLastError(error_);
    }
    return created && hwnd_;
}

void DialogWindow::InitTemplate()
{
    g_open_dialogs.push_back(hwnd_);
    if (const LONG_PTR ex_style = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE); g_caption_icon && (ex_style & WS_EX_DLGMODALFRAME))
    {
        SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex_style & ~static_cast<LONG_PTR>(WS_EX_DLGMODALFRAME));
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    static const auto dpi_behavior = ImportProc<BOOL(WINAPI*)(HWND, DWORD, DWORD)>(L"user32.dll", "SetDialogDpiChangeBehavior");
    if (dpi_behavior)
    {
        dpi_behavior(hwnd_, kDialogDpiDisableAll, kDialogDpiDisableAll);
    }
    // dialog manager uses the monitor dpi even with a layout override
    if (WindowDpi(hwnd_) != fonts_.dpi())
    {
        fonts_.Create(WindowDpi(hwnd_));
    }
    ScaleControls(DpiForWindow(hwnd_), fonts_.dpi());
    template_font_ = reinterpret_cast<HFONT>(SendMessageW(hwnd_, WM_GETFONT, 0, 0));
    ApplyFonts(nullptr);
    if (g_prepare)
    {
        PrepareDialog(hwnd_);
    }
    // before OnCreate, it can hide template controls
    FitDialogText(hwnd_);
    std::vector<HWND> from_template;
    EnumChildWindows(
        hwnd_,
        [](HWND child, LPARAM list) -> BOOL {
            reinterpret_cast<std::vector<HWND>*>(list)->push_back(child);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&from_template)
    );
    NameControls(from_template);
    const bool resizable = (GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_THICKFRAME) != 0;
    OnCreate();
    if (done_ && result_ == -1)
    {
        return;
    }
    created_ = true;
    if (!resizable && (GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_THICKFRAME))
    {
        GetSystemMenu(hwnd_, FALSE);
        GetSystemMenu(hwnd_, TRUE);
    }
    FinishControls(from_template);
    ApplyThemeToDialog(hwnd_);
    Relayout();
    if ((GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_THICKFRAME) && min_width_dip_ == 0 && min_height_dip_ == 0)
    {
        RECT client = {};
        GetClientRect(hwnd_, &client);
        min_width_dip_ = Unscale(client.right, dpi());
        min_height_dip_ = Unscale(client.bottom, dpi());
    }
    resizer_.Attach(hwnd_, anchors_);
    CenterOnOwner();
}

void DialogWindow::ScaleControls(UINT from_dpi, UINT to_dpi)
{
    if (from_dpi == to_dpi)
    {
        return;
    }
    const HWND window = hwnd_;
    const bool opening = !created_;
    const auto scale = [&](LONG value) { return MulDiv(value, static_cast<int>(to_dpi), static_cast<int>(from_dpi)); };
    for (HWND child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
    {
        RECT rect = {};
        ChildRect(window, child, &rect);
        // height of a drop down combo includes the list
        RECT dropped = {};
        if (ClassIs(child, WC_COMBOBOXW) && SendMessageW(child, CB_GETDROPPEDCONTROLRECT, 0, reinterpret_cast<LPARAM>(&dropped)))
        {
            rect.bottom = rect.top + (dropped.bottom - dropped.top);
        }
        SetWindowPos(child, nullptr, scale(rect.left), scale(rect.top), scale(rect.right - rect.left), scale(rect.bottom - rect.top), SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (opening)
    {
        RECT client = {};
        GetClientRect(window, &client);
        SetClientSize(window, scale(client.right), scale(client.bottom), to_dpi);
    }
}

void DialogWindow::CenterOnOwner()
{
    // only after the layout, it can resize the window
    RECT window = {};
    if (!GetWindowRect(hwnd_, &window))
    {
        return;
    }
    LONG width = window.right - window.left;
    LONG height = window.bottom - window.top;
    RECT target = {};
    MONITORINFO monitor = {sizeof(monitor)};
    const bool known = GetMonitorInfoW(OpeningMonitor(hwnd_, &target), &monitor) != FALSE;
    if (!known && !SystemParametersInfoW(SPI_GETWORKAREA, 0, &monitor.rcWork, 0))
    {
        return;
    }
    const RECT& work = monitor.rcWork;
    if (GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_THICKFRAME)
    {
        width = std::min(width, work.right - work.left);
        height = std::min(height, work.bottom - work.top);
    }
    LONG left = target.left + (target.right - target.left - width) / 2;
    LONG top = target.top + (target.bottom - target.top - height) / 2;
    left = std::clamp(left, work.left, std::max(work.left, work.right - width));
    top = std::clamp(top, work.top, std::max(work.top, work.bottom - height));
    SetWindowPos(hwnd_, nullptr, left, top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

void DialogWindow::FocusInitial()
{
    SendMessageW(hwnd_, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS | UISF_HIDEACCEL), 0);
    HWND focus = initial_focus();
    if (!focus || !IsWindowEnabled(focus))
    {
        focus = GetNextDlgTabItem(hwnd_, nullptr, FALSE);
    }
    SetFocus(focus ? focus : hwnd_);
}

bool DialogWindow::OpenModeless(HWND owner, const wchar_t* template_name)
{
    modeless_ = true;
    if (!CreateTemplateWindow(owner ? GetAncestor(owner, GA_ROOT) : nullptr, template_name))
    {
        ShowOpenFailure(owner ? owner : place_on_);
        return false;
    }
    ShowWindow(hwnd_, SW_SHOW);
    FocusInitial();
    return true;
}

INT_PTR DialogWindow::RunModal(HWND owner, const wchar_t* template_name)
{
    const INT_PTR result = RunUnreported(owner, template_name);
    if (result == -1)
    {
        ShowOpenFailure(owner);
    }
    return result;
}

INT_PTR DialogWindow::RunUnreported(HWND owner, const wchar_t* template_name)
{
    const ModalScope modal;
    modeless_ = false;
    HWND root_owner = ModalOwner(owner);
    if (!CreateTemplateWindow(root_owner, template_name))
    {
        return -1;
    }

    const bool owner_was_enabled = !done_ && root_owner && IsWindowEnabled(root_owner);
    if (owner_was_enabled)
    {
        EnableWindow(root_owner, FALSE);
    }
    if (!done_)
    {
        ShowWindow(hwnd_, SW_SHOW);
        FocusInitial();
    }

    MSG message = {};
    while (!done_ && IsWindow(hwnd_))
    {
        const BOOL got = GetMessageW(&message, nullptr, 0, 0);
        if (got == 0)
        {
            break;
        }
        if (got == -1)
        {
            error_ = GetLastError();
            result_ = -1;
            break;
        }
        if (PressDefaultOnReturn(hwnd_, message))
        {
            continue;
        }
        // keys of an enabled modeless dialog stay with it
        HWND dialog = hwnd_;
        const HWND root = GetAncestor(message.hwnd, GA_ROOT);
        if (const DialogWindow* other = FromWindow(root); other && other->modeless_ && IsWindowEnabled(root))
        {
            dialog = root;
        }
        if (!IsDialogMessageW(dialog, &message))
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    if (owner_was_enabled)
    {
        EnableWindow(root_owner, TRUE);
        SetActiveWindow(root_owner);
    }
    if (IsWindow(hwnd_))
    {
        DestroyWindow(hwnd_);
    }
    // after DestroyWindow, a dialog that empties its queue on close would take it
    if (message.message == WM_QUIT)
    {
        PostQuitMessage(static_cast<int>(message.wParam));
    }
    if (result_ == -1)
    {
        SetLastError(error_);
    }
    return result_;
}

void DialogWindow::End(INT_PTR result)
{
    error_ = GetLastError();
    result_ = result;
    done_ = true;
    if (!hwnd_)
    {
        return;
    }
    GUITHREADINFO info = {sizeof(info)};
    if (GetGUIThreadInfo(GetCurrentThreadId(), &info) && info.hwndMenuOwner && GetAncestor(info.hwndMenuOwner, GA_ROOT) == hwnd_)
    {
        EndMenu();
    }
    if (modeless_)
    {
        DestroyWindow(hwnd_);
        return;
    }
    PostMessageW(hwnd_, WM_NULL, 0, 0);
}

bool DialogWindow::OnCommand(int, int, HWND)
{
    return false;
}

LRESULT DialogWindow::OnNotify(NMHDR*, bool*)
{
    return 0;
}

bool DialogWindow::OnMessage(UINT, WPARAM, LPARAM, LRESULT*)
{
    return false;
}

void DialogWindow::ApplyFonts(HFONT previous)
{
    const HWND window = hwnd_;
    SendMessageW(window, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_.ui()), FALSE);
    if (FromWindow(window) != this)
    {
        return;
    }

    struct Pass
    {
        HFONT font;
        HFONT previous;
        HFONT template_font;
    } pass = {fonts_.ui(), previous, template_font_};

    EnumChildWindows(
        hwnd_,
        [](HWND child, LPARAM parameter) -> BOOL {
            const auto* fonts = reinterpret_cast<const Pass*>(parameter);
            const HFONT current = reinterpret_cast<HFONT>(SendMessageW(child, WM_GETFONT, 0, 0));
            if (!current || current == fonts->previous || current == fonts->template_font)
            {
                SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(fonts->font), FALSE);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&pass)
    );
}

void DialogWindow::ChangeFonts(FontSet& next, int from, int to, const RECT* rect)
{
    const HWND window = hwnd_;
    // before the new fonts, combo boxes measure their height again with them
    ScaleControls(from, to);
    if (FromWindow(window) != this)
    {
        return;
    }
    resizer_.Rescale(from, to);
    if (next.ui())
    {
        std::swap(fonts_, next);
        ApplyFonts(next.ui());
        if (FromWindow(window) != this)
        {
            return;
        }
    }
    // SetWindowPos normally sends WM_SIZE before it returns
    layout_pending_ = created_;
    ApplySuggestedRect(window, rect);
    if (FromWindow(window) == this && layout_pending_)
    {
        LayOutAgain(window);
    }
}

void LayOutAgain(HWND window)
{
    if (!IsIconic(window))
    {
        RECT client = {};
        GetClientRect(window, &client);
        SendMessageW(window, WM_SIZE, SIZE_RESTORED, MAKELPARAM(client.right, client.bottom));
    }
}

void DialogWindow::ReapplyFont()
{
    if (IsUIFont(fonts_.ui(), fonts_.dpi()))
    {
        return;
    }
    FontSet next;
    next.Create(fonts_.dpi());
    const int from = fonts_.line_height();
    const int to = next.ui() ? next.line_height() : from;
    RECT rect = {};
    RECT client = {};
    const HWND window = hwnd_;
    GetWindowRect(window, &rect);
    GetClientRect(window, &client);
    rect.right += MulDiv(client.right, to, from) - client.right;
    rect.bottom += MulDiv(client.bottom, to, from) - client.bottom;
    ChangeFonts(next, from, to, &rect);
    if (FromWindow(window) == this)
    {
        FitDialogText(window);
    }
}

void DialogWindow::Relayout()
{
    if (!created_)
    {
        return;
    }
    RECT client = {};
    const HWND window = hwnd_;
    GetClientRect(window, &client);
    OnLayout(client.right - client.left, client.bottom - client.top);
    InvalidateRect(window, nullptr, TRUE);
}

LRESULT CALLBACK DialogWindow::WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    auto* self = reinterpret_cast<DialogWindow*>(GetWindowLongPtrW(hwnd, kObjectOffset));
    if (!self)
    {
        self = g_creating;
        if (!self)
        {
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
        g_creating = nullptr;
        SetWindowLongPtrW(hwnd, kObjectOffset, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    }
    if (message == WM_NCDESTROY)
    {
        LRESULT ignored = 0;
        self->OnMessage(message, wparam, lparam, &ignored);
        std::erase(g_open_dialogs, hwnd);
        const LRESULT result = DefDlgProcW(hwnd, message, wparam, lparam);
        SetWindowLongPtrW(hwnd, kObjectOffset, 0);
        self->hwnd_ = nullptr;
        // wakes the modal pump, messages to the window die with it
        if (!self->modeless_)
        {
            PostMessageW(nullptr, WM_NULL, 0, 0);
        }
        self->OnDestroyed();
        return result;
    }
    return self->Handle(message, wparam, lparam);
}

LRESULT DialogWindow::Handle(UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_INITDIALOG)
    {
        InitTemplate();
        return FALSE;
    }
    if (message == WM_SIZE)
    {
        layout_pending_ = false;
    }
    LRESULT handled_result = 0;
    if (OnMessage(message, wparam, lparam, &handled_result))
    {
        return handled_result;
    }
    switch (message)
    {
    case WM_COMMAND:
        {
            const int id = LOWORD(wparam);
            if (OnCommand(id, HIWORD(wparam), reinterpret_cast<HWND>(lparam)))
            {
                return 0;
            }
            if (id == IDCANCEL || id == IDOK)
            {
                End(id);
                return 0;
            }
            break;
        }
    case WM_NOTIFY:
        {
            bool handled = false;
            auto* header = reinterpret_cast<NMHDR*>(lparam);
            LRESULT result = OnNotify(header, &handled);
            if (handled || ThemeCustomDraw(header, &result) || DrawDialogListView(header, &result))
            {
                return result;
            }
            break;
        }
    case WM_CLOSE:
        SendMessageW(hwnd_, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        return 0;
    case WM_ERASEBKGND:
        EraseDialogBackground(hwnd_, reinterpret_cast<HDC>(wparam), ThemeBrush(ThemeFill::kBackground));
        return 1;
    case WM_NCHITTEST:
        if (IsOnSizeGrip(hwnd_, lparam))
        {
            return HTBOTTOMRIGHT;
        }
        break;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORDLG:
        return reinterpret_cast<LRESULT>(ThemeControlColor(message, reinterpret_cast<HDC>(wparam), reinterpret_cast<HWND>(lparam)));
    case WM_SIZE:
        if (created_)
        {
            const HWND window = hwnd_;
            resizer_.Apply(window);
            if (FromWindow(window) == this)
            {
                Relayout();
            }
        }
        return 0;
    case WM_GETMINMAXINFO:
        RaiseMinTrackSize(hwnd_, reinterpret_cast<MINMAXINFO*>(lparam), {min_width_dip_, min_height_dip_}, dpi(), true);
        return 0;
    case kDpiChangedMessage:
        {
            if (DpiOverride())
            {
                return 0;
            }
            const UINT previous = fonts_.dpi();
            FontSet next;
            next.Create(HIWORD(wparam));
            ChangeFonts(next, previous, next.ui() ? next.dpi() : previous, reinterpret_cast<const RECT*>(lparam));
            return 0;
        }
    default:
        break;
    }
    return DefDlgProcW(hwnd_, message, wparam, lparam);
}

} // namespace win32ui
