// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

namespace win32ui
{

using TextHook = const wchar_t* (*)(const wchar_t* english);

void SetTextHook(TextHook hook) noexcept;
const wchar_t* Text(const wchar_t* english) noexcept;

constexpr const wchar_t* TextNoop(const wchar_t* english) noexcept
{
    return english;
}

} // namespace win32ui
