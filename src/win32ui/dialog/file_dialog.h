// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>
#include <shtypes.h>

#include <span>
#include <string>
#include <string_view>

namespace win32ui
{

struct FileDialogChoice
{
    DWORD id = 0;
    const wchar_t* text = nullptr;
    // shown only for file types whose filter lists this pattern or *.*
    const wchar_t* file_pattern = nullptr;
};

struct FileDialogSpec
{
    std::span<const COMDLG_FILTERSPEC> filters;
    const wchar_t* title = nullptr;
    std::wstring_view initial_name;
    std::wstring_view folder;
    const wchar_t* choice_label = nullptr;
    std::span<const FileDialogChoice> choices;
    DWORD* choice = nullptr;
    bool overwrite_prompt = true;
};

// STA thread only, as SYSTEM the default folder is the Documents of the shell user
DWORD ChooseFileToOpen(HWND owner, const FileDialogSpec& spec, std::wstring* path);
DWORD ChooseFileToSave(HWND owner, const FileDialogSpec& spec, std::wstring* path);
DWORD ChooseFolder(HWND owner, std::wstring* path);
DWORD ChooseComputer(HWND owner, std::wstring* name);
// asked once per process as SYSTEM without a Desktop folder, else file dialogs show Location is not available
void SetMissingDesktopPrompt(bool (*prompt)(HWND owner, const wchar_t* path));

} // namespace win32ui
