// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <span>

namespace win32ui
{

bool EnabledUpTo(HWND window, HWND top);
bool IsTextInput(HWND window) noexcept;
bool TextInputOwnsKey(const MSG& message) noexcept;
HWND CyclePane(HWND window, std::span<const HWND> panes, bool forward) noexcept;
HWND ActivationFocus(HWND window, WPARAM wparam, HWND* last) noexcept;

} // namespace win32ui
