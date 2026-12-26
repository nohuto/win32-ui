// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/handle_owner.h"

#include <windows.h>

#include <memory>
#include <vector>

namespace win32ui
{

class MenuBar
{
  public:
    MenuBar();
    ~MenuBar();
    MenuBar(const MenuBar&) = delete;
    MenuBar& operator=(const MenuBar&) = delete;

    // replaces and destroys the previous menu, window owns bar, a refused bar is destroyed
    bool Attach(HWND window, HMENU bar);
    void ApplyTheme();
    bool Measure(MEASUREITEMSTRUCT* info) const;
    bool Draw(const DRAWITEMSTRUCT* info) const;
    // covers the light line DefWindowProc paints under the bar
    void PaintSeparator() const;

  private:
    struct Item;
    const Item* Find(ULONG_PTR data) const;

    HWND window_ = nullptr;
    HMENU menu_ = nullptr;
    UniqueFont font_;
    UniqueBrush background_;
    std::vector<std::unique_ptr<Item>> items_;
};

} // namespace win32ui
