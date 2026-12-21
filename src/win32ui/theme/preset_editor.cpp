// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/theme/preset_editor.h"

#include "win32ui/dialog/combo_box.h"
#include "win32ui/dialog/dialog_layout.h"
#include "win32ui/dialog/dialog_window.h"
#include "win32ui/list_view/list_view.h"
#include "win32ui/list_view/list_view_internal.h"
#include "win32ui/list_view/sort.h"
#include "win32ui/menu/popup_menu.h"
#include "win32ui/system/strings.h"
#include "win32ui/text/text.h"
#include "win32ui/theme/palette.h"
#include "win32ui/theme/preset_editor_internal.h"
#include "win32ui/theme/theme.h"
#include "win32ui/theme/theme_presets.h"
#include "win32ui/theme/theme_presets_internal.h"
#include "win32ui/window.h"

#include <commctrl.h>
#include <commdlg.h>
#include <windowsx.h>

#include <algorithm>
#include <iterator>
#include <set>

namespace win32ui
{

namespace
{

constexpr int kGroupPresetsId = 2114;
constexpr int kGroupColorsId = 2115;
constexpr int kGroupTemplatesId = 2116;

// name is one line of the preset file and the reader trims it
std::wstring Trimmed(std::wstring text)
{
    std::erase_if(text, [](wchar_t character) { return character < 0x20 || character == 0x7F; });
    return std::wstring(TrimView(text));
}

class PresetEditor final : public DialogWindow
{
  public:
    PresetEditor(const std::vector<ThemePreset>& presets, const std::wstring& active_name, const PresetEditorHooks* hooks)
        : presets_(presets), active_name_(active_name), hooks_(hooks), templates_(BuiltInThemePresets())
    {
    }

  protected:
    HWND initial_focus() const override
    {
        return preset_list_;
    }

    void OnCreate() override
    {
        SetWindowTextW(hwnd(), Text(L"Theme Presets"));
        const std::pair<int, const wchar_t*> texts[] = {
            {kGroupPresetsId, Text(L"Presets")},
            {kGroupColorsId, Text(L"Colors")},
            {kGroupTemplatesId, Text(L"Templates")},
            {kPresetNewId, Text(L"New...")},
            {kPresetDuplicateId, Text(L"Duplicate")},
            {kPresetRenameId, Text(L"Rename...")},
            {kPresetDeleteId, Text(L"Delete")},
            {kPresetImportId, Text(L"Import...")},
            {kPresetExportId, Text(L"Export...")},
            {kPresetEditColorId, Text(L"Edit Color...")},
            {kPresetDarkId, Text(L"Treat as dark theme")},
            {kPresetApplyTemplateId, Text(L"Apply Template")},
            {kPresetApplyId, Text(L"Apply")},
            {IDOK, Text(L"OK")},
            {IDCANCEL, Text(L"Cancel")},
        };
        for (const auto& [id, text] : texts)
        {
            SetDlgItemTextW(hwnd(), id, text);
        }
        FitDialogText(hwnd());

        preset_list_ = GetDlgItem(hwnd(), kPresetListId);
        color_list_ = GetDlgItem(hwnd(), kPresetColorsId);
        dark_check_ = GetDlgItem(hwnd(), kPresetDarkId);
        template_combo_ = GetDlgItem(hwnd(), kPresetTemplateId);
        static const ListViewHooks list_hooks = DialogListHooks([](void*, HWND list, int, POINT screen) {
            auto* editor = static_cast<PresetEditor*>(DialogWindow::FromWindow(GetParent(list)));
            return editor && editor->ShowMenu(list, screen);
        });
        if (!AttachDialogListView(preset_list_, &list_hooks))
        {
            End(-1);
            return;
        }
        if (!SetListColumns(preset_list_, {{L"", 120, 120}}))
        {
            End(-1);
            return;
        }
        if (!AttachDialogListView(color_list_, &list_hooks))
        {
            End(-1);
            return;
        }
        if (!SetListColumns(color_list_, {{Text(L"Color"), 150, 150}, {Text(L"Hex"), 90, 90}}))
        {
            End(-1);
            return;
        }
        ShowListGridButton(color_list_);
        std::vector<std::wstring> names;
        names.reserve(templates_.size());
        for (const ThemePreset& preset : templates_)
        {
            names.push_back(preset.name);
        }
        SetComboItems(template_combo_, names);
        SetComboIndex(template_combo_, 0);
        const ThemePreset* active = FindThemePreset(presets_, active_name_);
        selected_ = active ? static_cast<int>(active - presets_.data()) : -1;
        RefreshPresets();
    }

    bool OnCommand(int id, int, HWND control) override
    {
        if (id == IDOK && control && GetFocus() == color_list_ && ListView_GetSelectedCount(color_list_) > 0)
        {
            EditColor();
            return true;
        }
        switch (id)
        {
        case kPresetNewId:
            NewPreset();
            return true;
        case kPresetDuplicateId:
            if (const ThemePreset* preset = Selected())
            {
                ThemePreset copy = *preset;
                copy.name = Unique(Trimmed(preset->name + Text(L" Copy")));
                Add(std::move(copy));
            }
            return true;
        case kPresetRenameId:
            Rename();
            return true;
        case kPresetDeleteId:
            Delete();
            return true;
        case kPresetImportId:
            Import();
            return true;
        case kPresetExportId:
            if (hooks_->export_presets)
            {
                hooks_->export_presets(hwnd(), presets_);
            }
            return true;
        case kPresetEditColorId:
            EditColor();
            return true;
        case kPresetDarkId:
            {
                const bool dark = Button_GetCheck(dark_check_) == BST_CHECKED;
                Change([dark](ThemePreset& preset) {
                    preset.colors.dark = dark;
                    // file has no error color, choose the built in color for the preset dark flag
                    preset.colors.error = BuiltInThemeColors(dark).error;
                });
                return true;
            }
        case kPresetApplyTemplateId:
            {
                const int chosen = static_cast<int>(SendMessageW(template_combo_, CB_GETCURSEL, 0, 0));
                const ThemeColors colors = templates_[chosen >= 0 && static_cast<size_t>(chosen) < templates_.size() ? static_cast<size_t>(chosen) : 0].colors;
                Change([&colors](ThemePreset& preset) { preset.colors = colors; });
                return true;
            }
        case kPresetApplyId:
        case IDOK:
            if (Apply(id == kPresetApplyId) && id == IDOK)
            {
                End(IDOK);
            }
            return true;
        default:
            return RunListRowCommand(GetFocus() == color_list_ ? color_list_ : preset_list_, id);
        }
    }

    LRESULT OnNotify(NMHDR* header, bool*) override
    {
        if (header->hwndFrom == preset_list_ && header->code == LVN_ITEMCHANGED)
        {
            const auto* change = reinterpret_cast<NMLISTVIEW*>(header);
            LPARAM data = -1;
            const bool selected = (change->uNewState & LVIS_SELECTED) != 0;
            if ((selected && ListViewItemData(preset_list_, change->iItem, &data)) ||
                (!selected && (change->uOldState & LVIS_SELECTED) && ListView_GetSelectedCount(preset_list_) == 0))
            {
                selected_ = static_cast<int>(data);
                SyncSelection();
            }
        }
        else if (header->hwndFrom == preset_list_ && header->code == LVN_KEYDOWN && GetFocus() == preset_list_)
        {
            const WORD key = reinterpret_cast<NMLVKEYDOWN*>(header)->wVKey;
            if (key == VK_F2 || key == VK_DELETE)
            {
                OnCommand(key == VK_F2 ? kPresetRenameId : kPresetDeleteId, 0, nullptr);
            }
        }
        else if (header->hwndFrom == color_list_ && header->code == LVN_ITEMCHANGED)
        {
            EnableWindow(GetDlgItem(hwnd(), kPresetEditColorId), CanEditColor());
        }
        else if (header->hwndFrom == color_list_ && header->code == LVN_ITEMACTIVATE)
        {
            EditColor();
        }
        else if (header->hwndFrom == color_list_ && header->code == LVN_COLUMNCLICK)
        {
            SortListViewItems(color_list_, reinterpret_cast<NMLISTVIEW*>(header)->iSubItem, true, &sort_column_, &sort_ascending_, &sort_earlier_, CompareColors, this);
        }
        return 0;
    }

  private:
    ThemePreset* Selected()
    {
        return selected_ >= 0 && static_cast<size_t>(selected_) < presets_.size() ? &presets_[static_cast<size_t>(selected_)] : nullptr;
    }

    bool CanDelete()
    {
        return Selected() && presets_.size() > 1;
    }

    bool CanEditColor()
    {
        return Selected() && ListView_GetSelectedCount(color_list_) == 1;
    }

    static std::wstring AvailableName(const std::wstring& base, const auto& taken)
    {
        if (!taken(base))
        {
            return base;
        }
        for (int number = 2;; ++number)
        {
            std::wstring candidate = base + L" " + std::to_wstring(number);
            if (!taken(candidate))
            {
                return candidate;
            }
        }
    }

    std::wstring Unique(const std::wstring& base, const ThemePreset* ignored = nullptr) const
    {
        return AvailableName(base, [&](const std::wstring& name) {
            return std::any_of(presets_.begin(), presets_.end(), [&](const ThemePreset& preset) { return &preset != ignored && EqualsInsensitive(preset.name, name); });
        });
    }

    bool Prompt(const wchar_t* title, const std::wstring& initial, std::wstring* name)
    {
        std::wstring answer;
        if (!hooks_->prompt_name || !hooks_->prompt_name(hwnd(), title, initial, &answer))
        {
            return false;
        }
        *name = Trimmed(std::move(answer));
        return !name->empty();
    }

    void Add(ThemePreset preset)
    {
        presets_.push_back(std::move(preset));
        selected_ = static_cast<int>(presets_.size()) - 1;
        RefreshPresets();
    }

    template <typename Edit>
    void Change(const Edit& change)
    {
        if (ThemePreset* preset = Selected())
        {
            change(*preset);
        }
        SyncSelection();
    }

    void NewPreset()
    {
        std::wstring name;
        if (!Prompt(Text(L"New Preset"), L"", &name))
        {
            return;
        }
        const int chosen = static_cast<int>(SendMessageW(template_combo_, CB_GETCURSEL, 0, 0));
        ThemePreset preset = templates_[chosen >= 0 && static_cast<size_t>(chosen) < templates_.size() ? static_cast<size_t>(chosen) : 0];
        preset.name = Unique(name);
        Add(std::move(preset));
    }

    void Rename()
    {
        ThemePreset* preset = Selected();
        std::wstring name;
        if (!preset || !Prompt(Text(L"Rename Preset"), preset->name, &name))
        {
            return;
        }
        std::wstring renamed = Unique(name, preset);
        if (EqualsInsensitive(preset->name, active_name_))
        {
            active_name_ = renamed;
        }
        preset->name = std::move(renamed);
        RefreshPresets();
    }

    void Delete()
    {
        const ThemePreset* preset = Selected();
        if (!CanDelete() || (hooks_->confirm_delete && !hooks_->confirm_delete(hwnd(), preset->name)))
        {
            return;
        }
        presets_.erase(presets_.begin() + selected_);
        selected_ = std::min(selected_, static_cast<int>(presets_.size()) - 1);
        RefreshPresets();
    }

    void Import()
    {
        std::vector<ThemePreset> imported;
        if (!hooks_->import_presets || !hooks_->import_presets(hwnd(), &imported) || imported.empty())
        {
            return;
        }
        const auto less = [](const std::wstring& left, const std::wstring& right) { return CompareInsensitive(left, right) < 0; };
        std::set<std::wstring, decltype(less)> names(less);
        for (const ThemePreset& preset : presets_)
        {
            names.insert(preset.name);
        }
        for (ThemePreset& preset : imported)
        {
            const std::wstring name = Trimmed(preset.name);
            if (name.empty())
            {
                continue;
            }
            preset.name = AvailableName(name, [&](const std::wstring& candidate) { return !names.insert(candidate).second; });
            presets_.push_back(std::move(preset));
        }
        selected_ = static_cast<int>(presets_.size()) - 1;
        RefreshPresets();
    }

    void EditColor()
    {
        ThemePreset* preset = Selected();
        LPARAM field = -1;
        if (!CanEditColor() || !SelectedListViewData(color_list_, &field) || field < 0 || static_cast<size_t>(field) >= std::size(kColorFields))
        {
            return;
        }
        const auto member = kColorFields[static_cast<size_t>(field)].member;
        CHOOSECOLORW choose = {sizeof(choose)};
        choose.hwndOwner = hwnd();
        choose.rgbResult = preset->colors.*member;
        choose.lpCustColors = custom_colors_;
        choose.Flags = CC_FULLOPEN | CC_RGBINIT;
        ModalScope modal;
        if (ChooseColorW(&choose))
        {
            const COLORREF color = choose.rgbResult;
            Change([member, color](ThemePreset& changed) { changed.colors.*member = color; });
        }
    }

    bool Apply(bool selected)
    {
        const auto active = [this](const ThemePreset& preset) { return EqualsInsensitive(preset.name, active_name_); };
        if (const ThemePreset* preset = Selected(); preset && (selected || std::ranges::none_of(presets_, active)))
        {
            active_name_ = preset->name;
        }
        const bool applied = !hooks_->apply || hooks_->apply(hooks_->context, presets_, active_name_);
        InvalidateRect(hwnd(), nullptr, TRUE);
        return applied;
    }

    void RefreshPresets()
    {
        const RedrawScope redraw(preset_list_, RDW_INVALIDATE | RDW_ERASE);
        ListView_DeleteAllItems(preset_list_);
        for (size_t index = 0; index < presets_.size(); ++index)
        {
            LVITEMW item = {};
            item.mask = LVIF_TEXT | LVIF_PARAM;
            item.iItem = static_cast<int>(index);
            item.pszText = const_cast<wchar_t*>(presets_[index].name.c_str());
            item.lParam = static_cast<LPARAM>(index);
            ListView_InsertItem(preset_list_, &item);
        }
        if (selected_ < 0 || static_cast<size_t>(selected_) >= presets_.size())
        {
            selected_ = presets_.empty() ? -1 : 0;
        }
        SelectOnlyListRow(preset_list_, selected_);
        ListView_SetColumnWidth(preset_list_, 0, LVSCW_AUTOSIZE_USEHEADER);
        SyncSelection();
    }

    void SyncSelection()
    {
        const ThemePreset* preset = Selected();
        if (!preset)
        {
            ListView_DeleteAllItems(color_list_);
        }
        else
        {
            for (size_t index = 0; index < std::size(kColorFields); ++index)
            {
                const std::wstring hex = FormatThemeColor(preset->colors.*kColorFields[index].member);
                int row = FindListViewItemByData(color_list_, static_cast<LPARAM>(index));
                if (row < 0)
                {
                    LVITEMW item = {};
                    item.mask = LVIF_TEXT | LVIF_PARAM;
                    item.iItem = static_cast<int>(index);
                    item.pszText = const_cast<wchar_t*>(Text(kColorFields[index].label));
                    item.lParam = static_cast<LPARAM>(index);
                    row = ListView_InsertItem(color_list_, &item);
                }
                ListView_SetItemText(color_list_, row, 1, const_cast<wchar_t*>(hex.c_str()));
            }
            if (sort_column_ >= 0)
            {
                SortListViewItems(color_list_, sort_column_, false, &sort_column_, &sort_ascending_, &sort_earlier_, CompareColors, this);
            }
        }
        Button_SetCheck(dark_check_, preset && preset->colors.dark ? BST_CHECKED : BST_UNCHECKED);
        EnableWindow(GetDlgItem(hwnd(), kPresetEditColorId), CanEditColor());
        for (const int id : {kPresetDuplicateId, kPresetRenameId, kPresetDarkId, kPresetApplyTemplateId})
        {
            EnableWindow(GetDlgItem(hwnd(), id), preset != nullptr);
        }
        const HWND delete_button = GetDlgItem(hwnd(), kPresetDeleteId);
        if (!CanDelete() && GetFocus() == delete_button)
        {
            SendMessageW(hwnd(), WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(preset_list_), TRUE);
        }
        EnableWindow(delete_button, CanDelete());
    }

    bool ShowMenu(HWND list, POINT screen)
    {
        HMENU menu = CreatePopupMenu();
        if (!menu)
        {
            return true;
        }
        if (list == preset_list_)
        {
            const UINT row_flags = MF_STRING | (Selected() ? 0 : MF_GRAYED);
            AppendMenuItem(menu, MF_STRING, kPresetNewId, Text(L"New..."));
            AppendMenuItem(menu, row_flags, kPresetDuplicateId, Text(L"Duplicate"));
            AppendMenuItem(menu, row_flags, kPresetRenameId, Text(L"Rename..."), L"F2");
            AppendMenuItem(menu, MF_STRING | (CanDelete() ? 0 : MF_GRAYED), kPresetDeleteId, Text(L"Delete"), L"Del");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuItem(menu, MF_STRING, kPresetImportId, Text(L"Import..."));
            AppendMenuItem(menu, MF_STRING, kPresetExportId, Text(L"Export..."));
        }
        else
        {
            AppendMenuItem(menu, MF_STRING | (CanEditColor() ? 0 : MF_GRAYED), kPresetEditColorId, Text(L"Edit Color..."), L"Enter");
        }

        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendListRowCommands(menu, list);
        SetFocus(list);
        const int chosen = TrackContextMenu(menu, screen, hwnd());
        if (chosen != 0)
        {
            SendMessageW(hwnd(), WM_COMMAND, MAKEWPARAM(chosen, 0), 0);
        }
        return true;
    }

    static int CALLBACK CompareColors(LPARAM left, LPARAM right, int column, void* context)
    {
        auto* editor = static_cast<PresetEditor*>(context);
        const ThemePreset* preset = editor->Selected();
        if (!preset || left < 0 || right < 0 || static_cast<size_t>(left) >= std::size(kColorFields) || static_cast<size_t>(right) >= std::size(kColorFields))
        {
            return 0;
        }
        if (column == 0)
        {
            return CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE, Text(kColorFields[static_cast<size_t>(left)].label), -1, Text(kColorFields[static_cast<size_t>(right)].label), -1, nullptr, nullptr, 0) - CSTR_EQUAL;
        }
        // displayed hex starts with red, native colors store blue in the high byte
        const auto shown = [preset](LPARAM field) {
            const COLORREF color = preset->colors.*kColorFields[static_cast<size_t>(field)].member;
            return (static_cast<DWORD>(GetRValue(color)) << 16) | (static_cast<DWORD>(GetGValue(color)) << 8) | GetBValue(color);
        };
        const DWORD a = shown(left);
        const DWORD b = shown(right);
        return (a > b) - (a < b);
    }

    std::vector<ThemePreset> presets_;
    std::wstring active_name_;
    const PresetEditorHooks* hooks_;
    const std::vector<ThemePreset>& templates_;
    HWND preset_list_ = nullptr;
    HWND color_list_ = nullptr;
    HWND dark_check_ = nullptr;
    HWND template_combo_ = nullptr;
    int selected_ = -1;
    int sort_column_ = -1;
    bool sort_ascending_ = true;
    SortKeys sort_earlier_;
    COLORREF custom_colors_[16] = {};
};

} // namespace

DWORD ShowThemePresetEditor(HWND owner, const std::vector<ThemePreset>& presets, const std::wstring& active_name, const PresetEditorHooks* hooks)
{
    if (!hooks)
    {
        return ERROR_INVALID_PARAMETER;
    }
    PresetEditor editor(presets, active_name, hooks);
    const INT_PTR result = editor.RunModal(owner, L"WIN32UI_THEME_PRESETS");
    return result == -1 && GetLastError() ? GetLastError() : 0;
}

} // namespace win32ui
