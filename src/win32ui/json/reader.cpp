// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/json/reader.h"

#include "win32ui/system/strings.h"
#include "win32ui/text/text.h"

#include <cwchar>

namespace win32ui
{

namespace
{

bool Digit(wchar_t character)
{
    return character >= L'0' && character <= L'9';
}

bool Hex4(std::wstring_view text, std::size_t* cursor, unsigned* value)
{
    if (text.size() - *cursor < 4)
    {
        return false;
    }
    unsigned result = 0;
    for (std::size_t index = 0; index < 4; ++index)
    {
        const int digit = HexDigitValue(text[*cursor + index]);
        if (digit < 0)
        {
            return false;
        }
        result = (result << 4) | static_cast<unsigned>(digit);
    }
    *cursor += 4;
    *value = result;
    return true;
}

}

JsonReader::JsonReader(std::wstring_view text, std::wstring* error, int max_depth) noexcept
    : text_(text), error_(error), max_depth_(max_depth)
{
}

bool JsonReader::Fail(std::wstring_view app_text)
{
    return Reject(TextNoop(L"The file isn't valid JSON."), 0, app_text);
}

bool JsonReader::Reject(const wchar_t* message, wchar_t expected, std::wstring_view custom_text)
{
    if (!failed_ && error_ && error_->empty())
    {
        std::size_t line = 1;
        std::size_t column = 1;
        for (std::size_t scan = 0; scan < cursor_; ++scan)
        {
            // CR, LF and CRLF each end one line
            if (text_[scan] == L'\n' || (text_[scan] == L'\r' && (scan + 1 == text_.size() || text_[scan + 1] != L'\n')))
            {
                ++line;
                column = 1;
            }
            else
            {
                ++column;
            }
        }
        if (!custom_text.empty())
        {
            error_->assign(custom_text);
        }
        else
        {
            error_->assign(Text(message));
            // replaced by hand, a translated format must not reach printf
            if (const size_t mark = error_->find(L"%c"); expected && mark != std::wstring::npos)
            {
                error_->replace(mark, 2, 1, expected);
            }
        }
        error_->append(L" (")
            .append(Text(L"Line"))
            .append(L": ")
            .append(std::to_wstring(line))
            .append(L", ")
            .append(Text(L"Column"))
            .append(L": ")
            .append(std::to_wstring(column))
            .append(L")");
    }
    cursor_ = text_.size();
    failed_ = true;
    return false;
}

void JsonReader::SkipSpace()
{
    while (cursor_ < text_.size())
    {
        if (text_[cursor_] == L' ' || text_[cursor_] == L'\t' || text_[cursor_] == L'\r' || text_[cursor_] == L'\n')
        {
            ++cursor_;
            continue;
        }
        if (text_[cursor_] != L'/' || text_.size() - cursor_ < 2)
        {
            return;
        }
        if (text_[cursor_ + 1] == L'/')
        {
            cursor_ += 2;
            while (cursor_ < text_.size() && text_[cursor_] != L'\n' && text_[cursor_] != L'\r')
            {
                ++cursor_;
            }
            continue;
        }
        if (text_[cursor_ + 1] != L'*')
        {
            return;
        }
        cursor_ += 2;
        while (text_.size() - cursor_ >= 2 && (text_[cursor_] != L'*' || text_[cursor_ + 1] != L'/'))
        {
            ++cursor_;
        }
        if (text_.size() - cursor_ < 2)
        {
            Reject(TextNoop(L"An unterminated block comment is not allowed."));
            return;
        }
        cursor_ += 2;
    }
}

wchar_t JsonReader::Next()
{
    SkipSpace();
    return cursor_ < text_.size() ? text_[cursor_] : L'\0';
}

bool JsonReader::Expect(wchar_t character)
{
    if (Next() != character)
    {
        return Reject(TextNoop(L"Expected '%c'."), character);
    }
    ++cursor_;
    return true;
}

bool JsonReader::Open(wchar_t bracket)
{
    if (++depth_ > max_depth_)
    {
        return Reject(TextNoop(L"The file is nested too deeply."));
    }
    return Expect(bracket);
}

bool JsonReader::Empty(wchar_t bracket)
{
    return Next() == bracket;
}

bool JsonReader::Close(wchar_t bracket)
{
    --depth_;
    return Expect(bracket);
}

bool JsonReader::Comma()
{
    if (Next() != L',')
    {
        return false;
    }
    ++cursor_;
    return true;
}

bool JsonReader::Word(std::wstring_view word)
{
    if (text_.substr(cursor_, word.size()) != word)
    {
        return Reject(TextNoop(L"Unexpected token."));
    }
    cursor_ += word.size();
    return true;
}

bool JsonReader::String(std::wstring* out, std::size_t limit)
{
    if (!Expect(L'"'))
    {
        return false;
    }
    out->clear();
    for (;;)
    {
        const std::size_t run = cursor_;
        while (cursor_ < text_.size() && text_[cursor_] != L'"' && text_[cursor_] != L'\\' && text_[cursor_] >= 0x20)
        {
            ++cursor_;
        }
        // checked before appending, so the limit also bounds the allocation
        if (out->size() + (cursor_ - run) > limit)
        {
            return Reject(TextNoop(L"A text member is longer than the format allows."));
        }
        out->append(text_.substr(run, cursor_ - run));
        if (cursor_ == text_.size())
        {
            return Reject(TextNoop(L"The file ends inside a string."));
        }
        const wchar_t character = text_[cursor_++];
        if (character == L'"')
        {
            return true;
        }
        if (character != L'\\')
        {
            --cursor_;
            return Reject(TextNoop(L"A string contains an unescaped control character."));
        }
        if (cursor_ == text_.size())
        {
            return Reject(TextNoop(L"The file ends inside a string."));
        }
        const wchar_t escape = text_[cursor_++];
        switch (escape)
        {
        case L'"':
        case L'\\':
        case L'/':
            out->push_back(escape);
            break;
        case L'b':
            out->push_back(L'\b');
            break;
        case L'f':
            out->push_back(L'\f');
            break;
        case L'n':
            out->push_back(L'\n');
            break;
        case L'r':
            out->push_back(L'\r');
            break;
        case L't':
            out->push_back(L'\t');
            break;
        case L'u':
            {
                unsigned unit = 0;
                if (!Hex4(text_, &cursor_, &unit))
                {
                    return Reject(TextNoop(L"A string contains a malformed escape."));
                }
                // one escape produces one UTF-16 unit
                out->push_back(static_cast<wchar_t>(unit));
                break;
            }
        default:
            return Reject(TextNoop(L"A string contains an unsupported escape."));
        }
    }
}

bool JsonReader::Unsigned(std::uint64_t* out)
{
    if (!Digit(Next()))
    {
        return Reject(TextNoop(L"An unsigned number was expected."));
    }
    if (text_[cursor_] == L'0' && text_.size() - cursor_ >= 2 && Digit(text_[cursor_ + 1]))
    {
        return Reject(TextNoop(L"A number has a leading zero."));
    }
    std::uint64_t value = 0;
    for (; cursor_ < text_.size() && Digit(text_[cursor_]); ++cursor_)
    {
        const std::uint64_t digit = static_cast<std::uint64_t>(text_[cursor_] - L'0');
        if (value > (UINT64_MAX - digit) / 10)
        {
            return Reject(TextNoop(L"A number is out of range."));
        }
        value = value * 10 + digit;
    }
    if (cursor_ < text_.size() && std::wcschr(L".eE-+", text_[cursor_]))
    {
        return Reject(TextNoop(L"Only integers are supported."));
    }
    *out = value;
    return true;
}

bool JsonReader::Signed(std::int64_t* out)
{
    const bool negative = Next() == L'-';
    // Unsigned skips space and comments, none may follow the minus
    if (negative && (++cursor_ == text_.size() || !Digit(text_[cursor_])))
    {
        return Reject(TextNoop(L"An unsigned number was expected."));
    }
    std::uint64_t magnitude = 0;
    if (!Unsigned(&magnitude))
    {
        return false;
    }
    const std::uint64_t limit = negative ? static_cast<std::uint64_t>(INT64_MAX) + 1 : static_cast<std::uint64_t>(INT64_MAX);
    if (magnitude > limit)
    {
        return Reject(TextNoop(L"A number is out of range."));
    }
    *out = negative ? (magnitude == limit ? INT64_MIN : -static_cast<std::int64_t>(magnitude)) : static_cast<std::int64_t>(magnitude);
    return true;
}

bool JsonReader::Bool(bool* out)
{
    const wchar_t next = Next();
    if (next != L't' && next != L'f')
    {
        return Reject(TextNoop(L"A boolean was expected."));
    }
    const bool value = next == L't';
    if (!Word(value ? L"true" : L"false"))
    {
        return false;
    }
    *out = value;
    return true;
}

bool JsonReader::Skip()
{
    switch (Next())
    {
    case L'{':
        return Object([this](const std::wstring&) { return Skip(); });
    case L'[':
        return Array([this] { return Skip(); });
    case L'"':
        return String(&skipped_);
    case L't':
        return Word(L"true");
    case L'f':
        return Word(L"false");
    case L'n':
        return Word(L"null");
    default:
        break;
    }
    if (cursor_ < text_.size() && text_[cursor_] == L'-')
    {
        ++cursor_;
    }
    const std::size_t digits = cursor_;
    while (cursor_ < text_.size() && Digit(text_[cursor_]))
    {
        ++cursor_;
    }
    if (cursor_ == digits || (text_[digits] == L'0' && cursor_ - digits > 1))
    {
        return Reject(TextNoop(L"Unexpected token."));
    }
    if (cursor_ < text_.size() && text_[cursor_] == L'.')
    {
        const std::size_t fraction = ++cursor_;
        while (cursor_ < text_.size() && Digit(text_[cursor_]))
        {
            ++cursor_;
        }
        if (cursor_ == fraction)
        {
            return Reject(TextNoop(L"A number has an empty fraction."));
        }
    }
    if (cursor_ < text_.size() && (text_[cursor_] == L'e' || text_[cursor_] == L'E'))
    {
        ++cursor_;
        if (cursor_ < text_.size() && (text_[cursor_] == L'+' || text_[cursor_] == L'-'))
        {
            ++cursor_;
        }
        const std::size_t exponent = cursor_;
        while (cursor_ < text_.size() && Digit(text_[cursor_]))
        {
            ++cursor_;
        }
        if (cursor_ == exponent)
        {
            return Reject(TextNoop(L"A number has an empty exponent."));
        }
    }
    return true;
}

bool JsonReader::End()
{
    SkipSpace();
    return !failed_ && (cursor_ == text_.size() || Reject(TextNoop(L"The file contains trailing content.")));
}

}
