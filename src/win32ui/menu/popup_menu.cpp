// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/menu/popup_menu.h"

#include "win32ui/dialog/dialog_window.h"
#include "win32ui/handle_owner.h"

#include <algorithm>
#include <string_view>

namespace win32ui
{

namespace
{

std::wstring Label(const wchar_t* text, const wchar_t* shortcut)
{
    return shortcut && *shortcut ? std::wstring(text) + L'\t' + shortcut : std::wstring(text);
}

bool ReadMenuItem(HMENU menu, int position, MENUITEMINFOW* item)
{
    item->cbSize = sizeof(*item);
    item->fMask = MIIM_FTYPE | MIIM_SUBMENU | MIIM_ID;
    return GetMenuItemInfoW(menu, static_cast<UINT>(position), TRUE, item) != FALSE;
}

bool IsCommand(const MENUITEMINFOW& item)
{
    return !item.hSubMenu && !(item.fType & MFT_SEPARATOR);
}

bool IsMenuSeparator(HMENU menu, int position)
{
    MENUITEMINFOW item = {};
    return ReadMenuItem(menu, position, &item) && (item.fType & MFT_SEPARATOR) && !item.hSubMenu;
}

} // namespace

bool UpdateMenuPopup(HMENU popup, const MenuHooks& hooks)
{
    bool any_enabled = false;
    const int count = GetMenuItemCount(popup);
    for (int index = 0; index < count; ++index)
    {
        MENUITEMINFOW item = {};
        if (!ReadMenuItem(popup, index, &item) || (item.fType & MFT_SEPARATOR))
        {
            continue;
        }
        const int command = static_cast<int>(item.wID);
        bool enabled = true;
        if (item.hSubMenu)
        {
            enabled = UpdateMenuPopup(item.hSubMenu, hooks);
        }
        else if (hooks.enabled)
        {
            enabled = hooks.enabled(hooks.context, command);
        }
        const UINT position = static_cast<UINT>(index);
        if (hooks.enabled)
        {
            // command lookup could stop at a duplicate in an earlier submenu
            EnableMenuItem(popup, position, MF_BYPOSITION | (enabled ? MF_ENABLED : MF_GRAYED));
        }
        any_enabled = any_enabled || enabled;
        if (item.hSubMenu)
        {
            continue;
        }
        if (hooks.checked)
        {
            CheckMenuItem(popup, position, MF_BYPOSITION | (hooks.checked(hooks.context, command) ? MF_CHECKED : MF_UNCHECKED));
        }
        std::wstring text;
        if (hooks.text && hooks.text(hooks.context, command, &text))
        {
            item.fMask = MIIM_STRING;
            item.dwTypeData = text.data();
            SetMenuItemInfoW(popup, position, TRUE, &item);
        }
    }
    return any_enabled;
}

std::wstring MenuName(std::wstring text, size_t max_chars)
{
    constexpr std::wstring_view kEllipsis = L"...";
    if (max_chars && text.size() > max_chars)
    {
        const size_t dots = std::min(max_chars, kEllipsis.size());
        size_t keep = max_chars - dots;
        keep -= keep && IS_HIGH_SURROGATE(text[keep - 1]) ? 1 : 0;
        text.resize(keep);
        text += kEllipsis.substr(0, dots);
    }
    const size_t first = text.find(L'&');
    if (first == std::wstring::npos)
    {
        return text;
    }
    std::wstring escaped;
    escaped.reserve(text.size());
    escaped.append(text, 0, first);
    for (wchar_t ch : std::wstring_view(text).substr(first))
    {
        if (ch == L'&')
        {
            escaped += L'&';
        }
        escaped += ch;
    }
    return escaped;
}

void RemoveMenuCommands(HMENU menu, std::span<const int> commands)
{
    for (int position = GetMenuItemCount(menu) - 1; position >= 0; --position)
    {
        MENUITEMINFOW item = {};
        if (!ReadMenuItem(menu, position, &item))
        {
            continue;
        }
        HMENU sub = item.hSubMenu;
        const int sub_count = sub ? GetMenuItemCount(sub) : 0;
        if (sub)
        {
            RemoveMenuCommands(sub, commands);
        }
        const bool emptied = sub && sub_count > 0 && GetMenuItemCount(sub) == 0;
        const bool listed = IsCommand(item) && std::ranges::find(commands, static_cast<int>(item.wID)) != commands.end();
        if (emptied || listed)
        {
            DeleteMenu(menu, static_cast<UINT>(position), MF_BYPOSITION);
        }
    }
    for (int position = GetMenuItemCount(menu) - 1; position >= 0; --position)
    {
        if (IsMenuSeparator(menu, position) && (position == 0 || position == GetMenuItemCount(menu) - 1 || IsMenuSeparator(menu, position - 1)))
        {
            DeleteMenu(menu, static_cast<UINT>(position), MF_BYPOSITION);
        }
    }
}

int SubMenuWithCommand(HMENU menu, UINT command)
{
    const int count = menu ? GetMenuItemCount(menu) : 0;
    for (int position = 0; position < count; ++position)
    {
        HMENU sub = GetSubMenu(menu, position);
        const int sub_count = sub ? GetMenuItemCount(sub) : 0;
        for (int index = 0; index < sub_count; ++index)
        {
            MENUITEMINFOW item = {};
            if (ReadMenuItem(sub, index, &item) && IsCommand(item) && item.wID == command)
            {
                return position;
            }
        }
    }
    return -1;
}

bool MenuContains(HMENU root, HMENU menu)
{
    const int count = root && menu ? GetMenuItemCount(root) : 0;
    for (int position = 0; position < count; ++position)
    {
        HMENU child = GetSubMenu(root, position);
        if (child && (child == menu || MenuContains(child, menu)))
        {
            return true;
        }
    }
    return false;
}

void AppendMenuItem(HMENU menu, UINT flags, UINT_PTR id, const wchar_t* text, const wchar_t* shortcut)
{
    AppendMenuW(menu, flags, id, Label(text, shortcut).c_str());
}

void AppendRadioItem(HMENU menu, UINT_PTR id, const wchar_t* text, const wchar_t* shortcut)
{
    const std::wstring label = Label(text, shortcut);
    MENUITEMINFOW item = {sizeof(item)};
    item.fMask = MIIM_FTYPE | MIIM_ID | MIIM_STRING;
    item.fType = MFT_STRING | MFT_RADIOCHECK;
    item.wID = static_cast<UINT>(id);
    item.dwTypeData = const_cast<wchar_t*>(label.c_str());
    InsertMenuItemW(menu, static_cast<UINT>(GetMenuItemCount(menu)), TRUE, &item);
}

int TrackContextMenu(HMENU menu, POINT screen, HWND owner)
{
    const UniqueNative<HMENU, DestroyMenu> popup(menu);
    const ModalScope modal;
    return TrackPopupMenu(popup.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, owner, nullptr);
}

int TrackDropdownMenu(HMENU menu, const RECT& button, HWND owner)
{
    const ModalScope modal;
    return TrackPopupMenu(menu, TPM_RETURNCMD, button.left, button.bottom, 0, owner, nullptr);
}

void ReplaceMenuRange(HMENU popup, UINT first, UINT last, UINT before, std::span<const std::wstring> labels)
{
    if (first > last)
    {
        return;
    }
    int lowest = -1;
    for (int position = GetMenuItemCount(popup) - 1; position >= 0; --position)
    {
        MENUITEMINFOW item = {};
        if (ReadMenuItem(popup, position, &item) && IsCommand(item) && item.wID >= first && item.wID <= last)
        {
            DeleteMenu(popup, static_cast<UINT>(position), MF_BYPOSITION);
            lowest = position;
        }
    }
    if (lowest > 0 && IsMenuSeparator(popup, lowest - 1))
    {
        DeleteMenu(popup, static_cast<UINT>(lowest - 1), MF_BYPOSITION);
    }

    const auto count = static_cast<size_t>(std::min<ULONGLONG>(labels.size(), ULONGLONG{last} - first + 1));
    if (std::none_of(labels.begin(), labels.begin() + static_cast<ptrdiff_t>(count), [](const std::wstring& label) { return !label.empty(); }))
    {
        return;
    }
    int position = GetMenuItemCount(popup);
    for (int index = 0; before != 0 && index < position; ++index)
    {
        MENUITEMINFOW item = {};
        if (ReadMenuItem(popup, index, &item) && IsCommand(item) && item.wID == before)
        {
            position = index > 0 && IsMenuSeparator(popup, index - 1) ? index - 1 : index;
            break;
        }
    }
    if (position > 0)
    {
        InsertMenuW(popup, static_cast<UINT>(position++), MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
    }
    for (size_t index = 0; index < count; ++index)
    {
        if (!labels[index].empty())
        {
            InsertMenuW(popup, static_cast<UINT>(position++), MF_BYPOSITION | MF_STRING, first + index, labels[index].c_str());
        }
    }
}

} // namespace win32ui
