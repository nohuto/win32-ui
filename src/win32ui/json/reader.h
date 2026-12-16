// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace win32ui
{

class JsonReader
{
  public:
    explicit JsonReader(std::wstring_view text, std::wstring* error = nullptr, int max_depth = 16) noexcept;

    template <typename Member>
    bool Object(Member&& member)
    {
        if (!Open(L'{'))
        {
            return false;
        }
        if (!Empty(L'}'))
        {
            std::wstring key;
            do
            {
                if (!String(&key, 256) || !Expect(L':') || !member(static_cast<const std::wstring&>(key)))
                {
                    return false;
                }
            } while (Comma() && !Empty(L'}'));
        }
        return Close(L'}');
    }

    template <typename Element>
    bool Array(Element&& element)
    {
        if (!Open(L'['))
        {
            return false;
        }
        if (!Empty(L']'))
        {
            do
            {
                if (!element())
                {
                    return false;
                }
            } while (Comma() && !Empty(L']'));
        }
        return Close(L']');
    }

    bool String(std::wstring* out, std::size_t limit = SIZE_MAX);
    bool Unsigned(std::uint64_t* out);
    bool Signed(std::int64_t* out);
    bool Bool(bool* out);
    bool Skip();
    bool End();
    bool Fail(std::wstring_view app_text);
    wchar_t Next();

  private:
    bool Open(wchar_t bracket);
    bool Empty(wchar_t bracket);
    bool Close(wchar_t bracket);
    bool Comma();
    bool Expect(wchar_t character);
    bool Word(std::wstring_view word);
    void SkipSpace();
    bool Reject(const wchar_t* message, wchar_t expected = 0, std::wstring_view custom_text = {});

    std::wstring_view text_;
    std::size_t cursor_ = 0;
    std::wstring* error_ = nullptr;
    int max_depth_ = 16;
    int depth_ = 0;
    bool failed_ = false;
    // reused by Skip
    std::wstring skipped_;
};

}
