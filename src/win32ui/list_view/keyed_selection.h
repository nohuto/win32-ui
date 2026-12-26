// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/list_view/list_view.h"

#include <optional>
#include <type_traits>
#include <unordered_set>

namespace win32ui
{

template <typename Key>
struct KeyedListSelection
{
    bool all = false;
    std::unordered_set<Key> selected;
    std::optional<Key> focused;
    std::optional<Key> mark;
};

// for rows that move, get filtered or replaced, key_at(row) gives what a row stands for
// all_as_flag is faster with many rows, but when everything was selected rows added later get selected too
template <typename KeyAt>
auto CaptureKeyedSelection(HWND list, KeyAt key_at, bool all_as_flag = false)
{
    const ListSelection rows = CaptureListSelection(list);
    KeyedListSelection<std::invoke_result_t<KeyAt, int>> kept;
    kept.all = rows.all && all_as_flag;
    const size_t count = kept.all ? 0 : rows.all ? static_cast<size_t>(ListView_GetItemCount(list))
                                                 : rows.rows.size();
    kept.selected.reserve(count);
    for (size_t index = 0; index < count; ++index)
    {
        kept.selected.insert(key_at(rows.all ? static_cast<int>(index) : rows.rows[index]));
    }
    if (rows.focused >= 0)
    {
        kept.focused = key_at(rows.focused);
    }
    if (rows.mark >= 0)
    {
        kept.mark = key_at(rows.mark);
    }
    return kept;
}

// gives the focused row
template <typename Key, typename KeyAt>
int RestoreKeyedSelection(HWND list, const KeyedListSelection<Key>& kept, KeyAt key_at)
{
    ListSelection rows;
    rows.all = kept.all;
    const auto pending = [&] { return !kept.selected.empty() || (kept.focused && rows.focused < 0) || (kept.mark && rows.mark < 0); };
    const int count = ListView_GetItemCount(list);
    for (int row = 0; row < count && pending(); ++row)
    {
        const Key key = key_at(row);
        if (kept.selected.contains(key))
        {
            rows.rows.push_back(row);
        }
        rows.focused = rows.focused < 0 && kept.focused == key ? row : rows.focused;
        rows.mark = rows.mark < 0 && kept.mark == key ? row : rows.mark;
    }
    ApplyListSelection(list, rows);
    return rows.focused;
}

} // namespace win32ui
