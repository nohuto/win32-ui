// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/gdi/gdi_cache.h"

#include "win32ui/handle_owner.h"

#include <array>

namespace win32ui
{
namespace
{

template <typename Handle>
class ObjectCache
{
    struct Entry
    {
        COLORREF color = CLR_INVALID;
        int width = 0;
        UniqueGdiObject<Handle> handle;
    };

  public:
    template <typename Factory>
    Handle FindOrCreate(COLORREF color, int width, Factory&& factory)
    {
        for (const Entry& entry : entries_)
        {
            if (entry.handle && entry.color == color && entry.width == width)
            {
                return entry.handle.get();
            }
        }

        for (Entry& entry : entries_)
        {
            if (!entry.handle)
            {
                entry = {color, width, UniqueGdiObject<Handle>(factory())};
                return entry.handle.get();
            }
        }

        Entry& entry = entries_[next_];
        entry.handle.reset();
        entry = {color, width, UniqueGdiObject<Handle>(factory())};
        next_ = (next_ + 1) % entries_.size();
        return entry.handle.get();
    }

  private:
    std::array<Entry, 16> entries_{};
    size_t next_ = 0;
};

ObjectCache<HBRUSH> g_brushes;
ObjectCache<HPEN> g_pens;

} // namespace

HBRUSH CachedBrush(COLORREF color)
{
    return g_brushes.FindOrCreate(color, 0, [color] { return CreateSolidBrush(color); });
}

HPEN CachedPen(COLORREF color, int width)
{
    return g_pens.FindOrCreate(color, width, [color, width] { return CreatePen(PS_SOLID, width, color); });
}

} // namespace win32ui
