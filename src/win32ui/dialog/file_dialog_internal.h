// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <shobjidl.h>

#include <string>
#include <vector>

namespace win32ui
{

struct FileDialogSpec;

enum class FileDialogKind
{
    kOpen,
    kSave,
    kFolder,
};

std::wstring DefaultExtension(const wchar_t* pattern);
// filters must outlive the dialog
HRESULT ConfigureFileDialog(IFileDialog* dialog, FileDialogKind kind, const FileDialogSpec& spec, const std::vector<COMDLG_FILTERSPEC>& filters);

} // namespace win32ui
