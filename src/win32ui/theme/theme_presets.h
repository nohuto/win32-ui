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

// a missing or empty file is written with the built in presets, they can be used even when that fails
// a file that cant be read or has a bad line leaves presets empty and active_name unchanged
ThemePresetResult LoadThemePresetFile(const std::wstring& path, std::vector<ThemePreset>* presets, std::wstring* active_name);

const std::vector<ThemePreset>& BuiltInThemePresets();

ThemePresetResult ReadThemePresets(const std::wstring& path, std::vector<ThemePreset>* presets);
ThemePresetResult WriteThemePresets(const std::wstring& path, const std::vector<ThemePreset>& presets);

const ThemePreset* FindThemePreset(const std::vector<ThemePreset>& presets, std::wstring_view name);

} // namespace win32ui
