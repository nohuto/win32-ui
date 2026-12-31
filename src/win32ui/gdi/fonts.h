// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/handle_owner.h"

#include <windows.h>

#include <initializer_list>

namespace win32ui
{

void SetCustomFont(const LOGFONTW* font);

LOGFONTW MessageFontLogFont(UINT dpi);
LOGFONTW UIFontLogFont(UINT dpi);

int FontPointSize(const LOGFONTW& font, int zero_height_fallback = 0);
int FontHeight(int point_size, UINT dpi = 0);

// calls add controls sharing one dialog-owned font that follows the dialogs font size
void SetMonoFont(HWND dialog, std::initializer_list<int> controls);
TEXTMETRICW FontMetrics(HFONT font, HWND window = nullptr);

class FontSet
{
  public:
    void Create(UINT dpi);

    HFONT ui() const noexcept
    {
        return ui_.get();
    }

    UINT dpi() const noexcept
    {
        return dpi_;
    }

    int line_height() const noexcept
    {
        return line_height_;
    }

    int Grow(int dip) const noexcept
    {
        return MulDiv(dip, grow_percent_, 100);
    }

    int TextWidth(const wchar_t* text) const;

  private:
    UniqueFont ui_;
    UINT dpi_ = 96;
    int line_height_ = 16;
    int grow_percent_ = 100;
    int average_char_width_ = 7;
};

} // namespace win32ui
