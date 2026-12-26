// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/menu/shortcuts.h"

#include "win32ui/dialog/dialog_window_internal.h"

#include <algorithm>
#include <vector>

namespace win32ui
{

const wchar_t* ShortcutText(std::span<const Shortcut> shortcuts, int command)
{
    const auto match = std::ranges::find_if(shortcuts, [command](const Shortcut& shortcut) { return shortcut.command == command && shortcut.text; });
    return match == shortcuts.end() ? nullptr : match->text;
}

DWORD ShortcutTable::Create(std::span<const Shortcut> shortcuts)
{
    std::vector<ACCEL> table;
    table.reserve(shortcuts.size());
    for (const Shortcut& shortcut : shortcuts)
    {
        if (!shortcut.key)
        {
            continue;
        }
        // native accelerator tables hold at most 32767 entries
        if (shortcut.command != static_cast<WORD>(shortcut.command) || table.size() == 32767)
        {
            return ERROR_INVALID_PARAMETER;
        }
        table.push_back({static_cast<BYTE>(FVIRTKEY | shortcut.modifiers), shortcut.key, static_cast<WORD>(shortcut.command)});
    }
    HACCEL created = nullptr;
    if (!table.empty())
    {
        created = CreateAcceleratorTableW(table.data(), static_cast<int>(table.size()));
        if (!created)
        {
            return GetLastError();
        }
    }
    accelerators_.reset(created);
    return ERROR_SUCCESS;
}

bool TranslateShortcuts(HWND main, const ShortcutTable& table, MSG* message, bool (*keep)(const MSG& message))
{
    if (TranslateModelessDialog(message))
    {
        return true;
    }
    if (!table.accelerators_ || GetAncestor(message->hwnd, GA_ROOT) != main || (keep && keep(*message)))
    {
        return false;
    }
    return TranslateAcceleratorW(main, table.accelerators_.get(), message) != FALSE;
}

} // namespace win32ui
