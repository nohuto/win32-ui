// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/gdi/gdi_cache.h"

#include "win32ui/handle_owner.h"

#include <array>
#include <type_traits>

namespace win32ui
{
namespace
{

template <typename Handle, size_t Capacity>
class ObjectCache
{
  public:
    Handle Brush(COLORREF color)
        requires std::is_same_v<Handle, HBRUSH>
    {
        return FindOrCreate(color, 0, [color] { return CreateSolidBrush(color); });
    }

    Handle Pen(COLORREF color, int width)
        requires std::is_same_v<Handle, HPEN>
    {
        return FindOrCreate(color, width, [color, width] { return CreatePen(PS_SOLID, width, color); });
    }

  private:
    struct Entry
    {
        COLORREF color = CLR_INVALID;
        int width = 0;
        UniqueGdiObject<Handle> handle;
    };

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
        next_ = (next_ + 1) % Capacity;
        return entry.handle.get();
    }

    std::array<Entry, Capacity> entries_{};
    size_t next_ = 0;
};

ObjectCache<HBRUSH, 16> g_brushes;
ObjectCache<HPEN, 16> g_pens;

}

HBRUSH CachedBrush(COLORREF color)
{
    return g_brushes.Brush(color);
}

HPEN CachedPen(COLORREF color, int width)
{
    return g_pens.Pen(color, width);
}

}
