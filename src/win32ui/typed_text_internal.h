// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <cwctype>
#include <string>

namespace win32ui
{

struct TypedText
{
    std::wstring text;
    DWORD at = 0;

    // message clock as in the native list, a slow scan does not age a queued key, an out of order message can step it back
    bool Alive() const noexcept
    {
        return !text.empty() && static_cast<LONG>(static_cast<DWORD>(GetMessageTime()) - at) <= 1000;
    }

    bool Feed(wchar_t character)
    {
        if (character != L'\b' && (!std::iswprint(character) || character == L'\t'))
        {
            return false;
        }
        if (!Alive())
        {
            text.clear();
        }
        if (character == L' ' && text.empty())
        {
            return true;
        }
        at = static_cast<DWORD>(GetMessageTime());
        if (character != L'\b')
        {
            text.push_back(character);
        }
        else if (!text.empty())
        {
            text.pop_back();
        }
        return true;
    }
};

}
