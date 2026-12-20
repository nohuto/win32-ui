// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/handle_owner.h"

#include <windows.h>
#include <commctrl.h>

#include <functional>

namespace win32ui
{

inline constexpr int kIconDip = 16;

HICON LoadIconResource(int resource_id, UINT dpi);
HICON LoadIconFromFile(PCWSTR path, UINT dpi);
// reads this file only, group in the thread ui language else its first language, images in that language else neutral, no mui fallback
UniqueIcon LoadIconLocation(PCWSTR path, int selector, int pixels);
// null requests a blank cell, other icons are consumed even on failure
UniqueImageList CreateIconStrip(int size, int count, const std::function<HICON(int index)>& load);

} // namespace win32ui
