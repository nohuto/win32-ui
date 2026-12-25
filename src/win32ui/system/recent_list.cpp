// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/system/recent_list.h"

#include "win32ui/system/strings.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace win32ui
{

void RecentList::Add(std::wstring_view item)
{
    // item can view an entry, it is copied before the entries move
    std::vector<std::wstring> items = {std::wstring(item)};
    items.insert(items.end(), std::make_move_iterator(items_.begin()), std::make_move_iterator(items_.end()));
    Assign(std::move(items));
}

void RecentList::Assign(std::vector<std::wstring> items)
{
    size_t kept = 0;
    for (size_t index = 0; index < items.size() && kept < maximum_; ++index)
    {
        const std::wstring& item = items[index];
        if (item.empty() || std::any_of(items.begin(), items.begin() + kept, [&](const std::wstring& entry) { return EqualsInsensitive(entry, item); }))
        {
            continue;
        }
        if (kept != index)
        {
            items[kept] = std::move(items[index]);
        }
        ++kept;
    }
    items.resize(kept);
    items_ = std::move(items);
}

} // namespace win32ui
