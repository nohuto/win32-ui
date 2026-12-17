// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/theme/palette.h"

#include <string>
#include <string_view>
#include <vector>

namespace win32ui
{

struct ThemePreset
{
    std::wstring name;
    ThemeColors colors;
};

enum class ThemePresetError
{
    kNone,
    kReadFailed,
    kTooLarge,
    kBadEncoding,
    kMissingName,
    kDuplicateName,
    kBadLine,
    kWriteFailed,
};

struct ThemePresetResult
{
    ThemePresetError error = ThemePresetError::kNone;
    int line = 0;
    DWORD code = 0;
    std::wstring line_text;
};

std::wstring ThemePresetErrorText(const ThemePresetResult& result);

struct ThemePresetLoad
{
    ThemePresetResult result;
    bool save_needed = false;
};

ThemePresetLoad LoadThemePresetFile(const std::wstring& path, std::vector<ThemePreset>* presets, std::wstring* active_name);

const std::vector<ThemePreset>& BuiltInThemePresets();

ThemePresetResult ParseThemePresets(std::wstring_view content, std::vector<ThemePreset>* presets);
ThemePresetResult ReadThemePresets(const std::wstring& path, std::vector<ThemePreset>* presets);
ThemePresetResult WriteThemePresets(const std::wstring& path, const std::vector<ThemePreset>& presets);

const ThemePreset* FindThemePreset(const std::vector<ThemePreset>& presets, std::wstring_view name);

}
