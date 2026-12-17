// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/menu/shortcuts.h"

#include <vector>

namespace win32ui
{

const wchar_t* ShortcutText(std::span<const Shortcut> shortcuts, int command)
{
    for (const Shortcut& shortcut : shortcuts)
    {
        if (shortcut.command == command && shortcut.text)
        {
            return shortcut.text;
        }
    }
    return nullptr;
}

ShortcutTable::~ShortcutTable()
{
    if (accelerators_)
    {
        DestroyAcceleratorTable(accelerators_);
    }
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
        // at most 32767 entries for CreateAcceleratorTableW, checked before the count is narrowed to int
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
    if (accelerators_)
    {
        DestroyAcceleratorTable(accelerators_);
    }
    accelerators_ = created;
    return ERROR_SUCCESS;
}

bool TranslateShortcuts(HWND main, const ShortcutTable& table, MSG* message, bool (*keep)(const MSG& message))
{
    if (!table.accelerators_ || GetAncestor(message->hwnd, GA_ROOT) != main || (keep && keep(*message)))
    {
        return false;
    }
    return TranslateAcceleratorW(main, table.accelerators_, message) != FALSE;
}

}
