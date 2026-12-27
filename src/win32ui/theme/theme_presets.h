// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/theme/palette.h"

#include <string>

namespace win32ui
{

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

// error in the file gives the built in presets and keeps preset_name, else it gets the preset found
ThemePresetResult SetThemeMode(ThemeMode mode, const std::wstring& preset_path, std::wstring* preset_name, bool write_missing = true);

} // namespace win32ui
