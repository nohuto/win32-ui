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

// kCustom takes the colors of a preset in the file, a missing or empty file is written with the built in presets
// the built in presets stand in for a file with an error and for an empty path
// preset_name gets the name of the preset found, a file with an error keeps it
ThemePresetResult SetThemeMode(ThemeMode mode, const std::wstring& preset_path, std::wstring* preset_name, bool write_missing = true);

} // namespace win32ui
