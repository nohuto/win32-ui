// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/dialog/file_dialog.h"

#include "win32ui/dialog/dialog_window.h"
#include "win32ui/dialog/file_dialog_internal.h"
#include "win32ui/dialog/message_dialog.h"
#include "win32ui/handle_owner.h"
#include "win32ui/system/error_text.h"
#include "win32ui/system/paths.h"
#include "win32ui/system/process_token.h"
#include "win32ui/text/text.h"

#include <objsel.h>
#include <shlobj.h>

#include <algorithm>
#include <memory>
#include <new>
#include <utility>

namespace win32ui
{

namespace
{

constexpr DWORD kChoiceGroup = 1;
constexpr DWORD kChoiceCombo = 2;

void SetFolder(IFileDialog* dialog, std::wstring_view folder, bool as_default)
{
    UniqueCom<IShellItem> item;
    if (folder.empty() || FAILED(SHCreateItemFromParsingName(std::wstring(folder).c_str(), nullptr, IID_PPV_ARGS(item.put()))))
    {
        return;
    }
    if (as_default)
    {
        dialog->SetDefaultFolder(item.get());
    }
    else
    {
        dialog->SetFolder(item.get());
    }
}

void PrepareForSystem(HWND owner, IFileDialog* dialog)
{
    if (!IsProcessSystem())
    {
        return;
    }
    static bool asked = false;
    const std::wstring own_desktop = asked ? std::wstring() : KnownFolderPath(FOLDERID_Desktop, KF_FLAG_DONT_VERIFY);
    if (!own_desktop.empty() && IsMissing(own_desktop.c_str()))
    {
        asked = true;
        MessageSpec spec;
        spec.title = Text(L"Create Folder");
        spec.message = Text(L"SYSTEM has no Desktop folder, so Windows reports \"Location is not available\" in file dialogs. Create this folder to prevent the error?");
        spec.details = own_desktop;
        spec.buttons = {{IDYES, Text(L"Create")}, {IDCANCEL, Text(L"Cancel")}};
        spec.default_id = IDYES;
        spec.outer_width_dip = 560;
        if (ShowMessage(owner, spec) == IDYES)
        {
            EnsureDirectory(own_desktop.c_str());
        }
    }
    SetFolder(dialog, ShellUserDocuments(), true);
}

// IFileDialog::Close is only for callbacks of the dialog, a cancel can come from anywhere
void CloseFileDialog(void* dialog)
{
    UniqueCom<IOleWindow> window;
    HWND hwnd = nullptr;
    if (SUCCEEDED(static_cast<IFileDialog*>(dialog)->QueryInterface(IID_PPV_ARGS(window.put()))) && SUCCEEDED(window.get()->GetWindow(&hwnd)) && hwnd)
    {
        PostMessageW(hwnd, WM_COMMAND, IDCANCEL, 0);
    }
}

HRESULT AddChoices(IFileDialogCustomize* customize, const FileDialogSpec& spec)
{
    HRESULT hr = customize->StartVisualGroup(kChoiceGroup, spec.choice_label ? Text(spec.choice_label) : L"");
    if (SUCCEEDED(hr))
    {
        hr = customize->AddComboBox(kChoiceCombo);
    }
    for (const FileDialogChoice& choice : spec.choices)
    {
        if (SUCCEEDED(hr))
        {
            hr = customize->AddControlItem(kChoiceCombo, choice.id, Text(choice.text));
        }
    }
    if (SUCCEEDED(hr))
    {
        hr = customize->EndVisualGroup();
    }
    return SUCCEEDED(hr) ? customize->SetSelectedControlItem(kChoiceCombo, *spec.choice) : hr;
}

DWORD ShowFileDialog(HWND owner, FileDialogKind kind, const FileDialogSpec& spec, std::wstring* path)
{
    if (!path || std::ranges::any_of(spec.filters, [](const COMDLG_FILTERSPEC& filter) { return !filter.pszName || !filter.pszSpec; }) ||
        (spec.choice && std::none_of(spec.choices.begin(), spec.choices.end(), [&](const FileDialogChoice& choice) { return choice.id == *spec.choice; })))
    {
        return ERROR_INVALID_PARAMETER;
    }
    std::vector<COMDLG_FILTERSPEC> filters;
    for (const COMDLG_FILTERSPEC& filter : spec.filters)
    {
        filters.push_back({Text(filter.pszName), filter.pszSpec});
    }
    UniqueCom<IFileDialog> dialog;
    HRESULT hr = CoCreateInstance(kind == FileDialogKind::kSave ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.put()));
    if (SUCCEEDED(hr))
    {
        hr = ConfigureFileDialog(dialog.get(), kind, spec, filters);
    }
    if (FAILED(hr))
    {
        return Win32FromHResult(hr);
    }
    PrepareForSystem(owner, dialog.get());
    UniqueCom<IFileDialogCustomize> customize;
    if (spec.choice)
    {
        hr = dialog.get()->QueryInterface(IID_PPV_ARGS(customize.put()));
        if (SUCCEEDED(hr))
        {
            hr = AddChoices(customize.get(), spec);
        }
        if (FAILED(hr))
        {
            return Win32FromHResult(hr);
        }
    }
    try
    {
        const ModalScope modal(CloseFileDialog, dialog.get());
        hr = dialog.get()->Show(owner);
    }
    catch (const std::bad_alloc&)
    {
        hr = E_OUTOFMEMORY;
    }
    DWORD chosen = 0;
    if (SUCCEEDED(hr) && customize)
    {
        hr = customize.get()->GetSelectedControlItem(kChoiceCombo, &chosen);
    }
    UniqueCom<IShellItem> item;
    UniqueCoTask<PWSTR> text;
    if (SUCCEEDED(hr))
    {
        hr = dialog.get()->GetResult(item.put());
    }
    if (SUCCEEDED(hr))
    {
        hr = item.get()->GetDisplayName(SIGDN_FILESYSPATH, text.put());
    }
    if (FAILED(hr))
    {
        return Win32FromHResult(hr);
    }
    path->assign(text.get());
    if (customize)
    {
        *spec.choice = chosen;
    }
    return ERROR_SUCCESS;
}

bool Choose(HWND owner, FileDialogKind kind, const FileDialogSpec& spec, std::wstring* path)
{
    const DWORD error = ShowFileDialog(owner, kind, spec, path);
    if (error != ERROR_SUCCESS && error != ERROR_CANCELLED)
    {
        ShowError(owner, Text(L"The file dialog failed."), error);
    }
    return error == ERROR_SUCCESS;
}

} // namespace

std::wstring DefaultExtension(const wchar_t* pattern)
{
    const std::wstring_view patterns = pattern ? pattern : L"";
    const std::wstring_view first = patterns.substr(0, patterns.find(L';'));
    if (!first.starts_with(L"*.") || first == L"*.*")
    {
        return {};
    }
    return std::wstring(first.substr(2));
}

HRESULT ConfigureFileDialog(IFileDialog* dialog, FileDialogKind kind, const FileDialogSpec& spec, const std::vector<COMDLG_FILTERSPEC>& filters)
{
    FILEOPENDIALOGOPTIONS options = 0;
    HRESULT hr = dialog->GetOptions(&options);
    if (FAILED(hr))
    {
        return hr;
    }
    options |= FOS_FORCEFILESYSTEM;
    if (kind == FileDialogKind::kSave)
    {
        options = spec.overwrite_prompt ? options | FOS_OVERWRITEPROMPT : options & ~FOS_OVERWRITEPROMPT;
    }
    else
    {
        options |= kind == FileDialogKind::kOpen ? FOS_FILEMUSTEXIST : FOS_PICKFOLDERS;
    }
    hr = dialog->SetOptions(options);
    if (FAILED(hr))
    {
        return hr;
    }
    if (!filters.empty())
    {
        hr = dialog->SetFileTypes(static_cast<UINT>(filters.size()), filters.data());
        if (FAILED(hr))
        {
            return hr;
        }
        dialog->SetFileTypeIndex(1);
        if (const std::wstring extension = DefaultExtension(filters.front().pszSpec); !extension.empty())
        {
            dialog->SetDefaultExtension(extension.c_str());
        }
    }
    if (spec.title)
    {
        dialog->SetTitle(Text(spec.title));
    }
    const size_t slash = spec.initial_name.find_last_of(L"\\/");
    SetFolder(dialog, slash == std::wstring_view::npos ? spec.folder : spec.initial_name.substr(0, slash + 1), false);
    if (const std::wstring_view name = spec.initial_name.substr(slash == std::wstring_view::npos ? 0 : slash + 1); !name.empty())
    {
        dialog->SetFileName(std::wstring(name).c_str());
    }
    return S_OK;
}

bool ChooseFileToOpen(HWND owner, const FileDialogSpec& spec, std::wstring* path)
{
    return Choose(owner, FileDialogKind::kOpen, spec, path);
}

bool ChooseFileToSave(HWND owner, const FileDialogSpec& spec, std::wstring* path)
{
    return Choose(owner, FileDialogKind::kSave, spec, path);
}

bool ChooseFolder(HWND owner, std::wstring* path)
{
    return Choose(owner, FileDialogKind::kFolder, {}, path);
}

DWORD ChooseComputer(HWND owner, std::wstring* name)
{
    if (!name)
    {
        return ERROR_INVALID_PARAMETER;
    }
    name->clear();
    UniqueCom<IDsObjectPicker> picker;
    HRESULT hr = CoCreateInstance(CLSID_DsObjectPicker, nullptr, CLSCTX_INPROC_SERVER, IID_IDsObjectPicker, reinterpret_cast<void**>(picker.put()));
    if (FAILED(hr))
    {
        return Win32FromHResult(hr);
    }
    DSOP_SCOPE_INIT_INFO scope = {};
    scope.cbSize = sizeof(scope);
    scope.flType = DSOP_SCOPE_TYPE_UPLEVEL_JOINED_DOMAIN | DSOP_SCOPE_TYPE_DOWNLEVEL_JOINED_DOMAIN | DSOP_SCOPE_TYPE_ENTERPRISE_DOMAIN |
                   DSOP_SCOPE_TYPE_GLOBAL_CATALOG | DSOP_SCOPE_TYPE_EXTERNAL_UPLEVEL_DOMAIN | DSOP_SCOPE_TYPE_EXTERNAL_DOWNLEVEL_DOMAIN |
                   DSOP_SCOPE_TYPE_WORKGROUP | DSOP_SCOPE_TYPE_USER_ENTERED_UPLEVEL_SCOPE | DSOP_SCOPE_TYPE_USER_ENTERED_DOWNLEVEL_SCOPE;
    scope.flScope = DSOP_SCOPE_FLAG_STARTING_SCOPE | DSOP_SCOPE_FLAG_DEFAULT_FILTER_COMPUTERS;
    scope.FilterFlags.Uplevel.flBothModes = DSOP_FILTER_COMPUTERS;
    scope.FilterFlags.flDownlevel = DSOP_DOWNLEVEL_FILTER_COMPUTERS;
    DSOP_INIT_INFO init = {};
    init.cbSize = sizeof(init);
    init.cDsScopeInfos = 1;
    init.aDsScopeInfos = &scope;
    hr = picker.get()->Initialize(&init);
    if (FAILED(hr))
    {
        return Win32FromHResult(hr);
    }
    UniqueCom<IDataObject> selection;
    {
        // no cancel callback, IDsObjectPicker never gives its window
        const ModalScope modal;
        hr = picker.get()->InvokeDialog(owner, selection.put());
    }
    if (FAILED(hr))
    {
        return Win32FromHResult(hr);
    }
    if (hr == S_FALSE || !selection)
    {
        return ERROR_CANCELLED;
    }
    FORMATETC format = {};
    format.cfFormat = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_DSOP_DS_SELECTION_LIST));
    if (!format.cfFormat)
    {
        return GetLastError();
    }
    format.dwAspect = DVASPECT_CONTENT;
    format.lindex = -1;
    format.tymed = TYMED_HGLOBAL;
    STGMEDIUM medium = {};
    hr = selection.get()->GetData(&format, &medium);
    if (FAILED(hr))
    {
        return Win32FromHResult(hr);
    }
    const std::unique_ptr<STGMEDIUM, decltype(&ReleaseStgMedium)> release(&medium, ReleaseStgMedium);
    const auto* list = static_cast<const DS_SELECTION_LIST*>(GlobalLock(medium.hGlobal));
    if (!list)
    {
        return GetLastError();
    }
    DWORD error = ERROR_SUCCESS;
    try
    {
        if (list->cItems > 0 && list->aDsSelection[0].pwzName)
        {
            name->assign(list->aDsSelection[0].pwzName);
        }
    }
    catch (const std::bad_alloc&)
    {
        error = ERROR_NOT_ENOUGH_MEMORY;
    }
    GlobalUnlock(medium.hGlobal);
    if (error != ERROR_SUCCESS)
    {
        return error;
    }
    if (!name->empty() && name->back() == L'$')
    {
        name->pop_back();
    }
    return name->empty() ? ERROR_CANCELLED : ERROR_SUCCESS;
}

} // namespace win32ui
