// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/text/language_pack.h"

#include "win32ui/system/file_io.h"
#include "win32ui/system/paths.h"
#include "win32ui/system/strings.h"
#include "win32ui/text/language_pack_internal.h"

#include <atomic>
#include <cwchar>
#include <memory>
#include <optional>
#include <ranges>
#include <utility>

namespace win32ui
{
namespace
{

constexpr uint64_t kMaxPackBytes = 64ull * 1024 * 1024;
// LOCALE_SNATIVEDISPLAYNAME, vista lacks it
constexpr LCTYPE kNativeDisplayName = 0x00000073;

// never freed, so translations stay valid through static destruction
std::atomic<const LanguageCatalog*> g_catalog{nullptr};

std::wstring Unquote(std::wstring_view line)
{
    std::wstring text;
    const size_t first = line.find(L'"');
    const size_t last = line.rfind(L'"');
    if (first == std::wstring_view::npos || last <= first)
    {
        return text;
    }
    text.reserve(last - first - 1);
    constexpr std::wstring_view kEscapes = L"a\ab\bf\fn\nr\rt\tv\v";
    for (size_t i = first + 1; i < last; ++i)
    {
        wchar_t ch = line[i];
        if (ch == L'\\' && i + 1 < last)
        {
            ch = line[++i];
            const size_t escape = kEscapes.find(ch);
            if (escape != std::wstring_view::npos && escape % 2 == 0)
            {
                ch = kEscapes[escape + 1];
            }
        }
        text.push_back(ch);
    }
    return text;
}

std::optional<std::wstring> Directives(std::wstring_view text)
{
    constexpr std::wstring_view kConversions = L"cCdiouxXeEfFgGaApsSZ";
    std::wstring out;
    for (size_t i = text.find(L'%'); i != std::wstring_view::npos; i = text.find(L'%', i))
    {
        if (i + 1 < text.size() && text[i + 1] == L'%')
        {
            i += 2;
            continue;
        }
        const size_t end = text.find_first_not_of(L"-+#0123456789.*hlLjztIw", i + 1);
        if (end == std::wstring_view::npos || kConversions.find(text[end]) == std::wstring_view::npos)
        {
            return std::nullopt;
        }
        out.append(text.substr(i, end + 1 - i));
        i = end + 1;
    }
    return out;
}

} // namespace

DWORD ParseLanguageCatalog(std::wstring_view content, LanguageCatalog* catalog)
{
    std::wstring id;
    std::wstring str;
    std::wstring* target = nullptr;
    bool fuzzy = false;
    bool contextual = false;
    bool plural = false;
    bool rejected = false;
    auto flush = [&] {
        if (!plural && !contextual && !fuzzy && !id.empty() && !str.empty())
        {
            // packs can omit format flags even for printf strings
            const auto directives = Directives(id);
            if (id.find(L'\0') == std::wstring::npos && str.find(L'\0') == std::wstring::npos && (id.find(L'%') == std::wstring::npos || !directives || directives == Directives(str)))
            {
                catalog->insert_or_assign(std::move(id), std::move(str));
            }
            else
            {
                rejected = true;
            }
        }
        id.clear();
        str.clear();
        target = nullptr;
        fuzzy = false;
        contextual = false;
        plural = false;
    };
    for (const auto part : std::views::split(content, L'\n'))
    {
        std::wstring_view line(part.begin(), part.end());
        if (!line.empty() && line.back() == L'\r')
        {
            line.remove_suffix(1);
        }
        const bool message_id = line.starts_with(L"msgid ");
        if ((target == &str || plural) && (line.empty() || line.front() == L'#' || line.starts_with(L"msgctxt ") || message_id))
        {
            flush();
        }
        if (line.starts_with(L"#,"))
        {
            fuzzy = fuzzy || line.find(L"fuzzy") != std::wstring_view::npos;
        }
        else if (line.starts_with(L"msgctxt "))
        {
            contextual = true;
            target = nullptr;
        }
        else if (message_id || line.starts_with(L"msgstr "))
        {
            target = message_id ? &id : &str;
            *target = Unquote(line);
        }
        else if (line.starts_with(L"msgid_plural") || line.starts_with(L"msgstr["))
        {
            plural = true;
            target = nullptr;
        }
        else if (!line.empty() && line.front() == L'"' && target)
        {
            *target += Unquote(line);
        }
    }
    flush();
    return rejected && catalog->empty() ? ERROR_INVALID_DATA : ERROR_SUCCESS;
}

DWORD LoadLanguage(const wchar_t* folder, std::wstring_view code)
{
    if (g_catalog.load(std::memory_order_acquire))
    {
        return ERROR_ALREADY_INITIALIZED;
    }
    if (code.size() >= MAX_PATH)
    {
        return ERROR_INVALID_NAME;
    }
    std::wstring languages(code);
    languages.push_back(L'\0');
    if (code.empty())
    {
        ULONG count = 0;
        ULONG size = 0;
        if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &size))
        {
            return GetLastError();
        }
        languages.resize(size);
        if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, languages.data(), &size))
        {
            return GetLastError();
        }
    }
    DWORD error = ERROR_FILE_NOT_FOUND;
    for (const wchar_t* language = languages.c_str(); *language; language += wcslen(language) + 1)
    {
        std::wstring candidate = language;
        while (!candidate.empty())
        {
            if (EqualsInsensitive(candidate, L"en"))
            {
                return error;
            }
            std::wstring content;
            DWORD result = ReadTextFile(JoinPath(folder, candidate + L".po").c_str(), &content, kMaxPackBytes);
            if (result == ERROR_SUCCESS)
            {
                auto catalog = std::make_unique<LanguageCatalog>();
                result = ParseLanguageCatalog(content, catalog.get());
                if (!catalog->empty())
                {
                    const LanguageCatalog* expected = nullptr;
                    if (!g_catalog.compare_exchange_strong(expected, catalog.get(), std::memory_order_acq_rel))
                    {
                        return ERROR_ALREADY_INITIALIZED;
                    }
                    catalog.release();
                    return ERROR_SUCCESS;
                }
            }
            if (error == ERROR_FILE_NOT_FOUND && result != ERROR_SUCCESS && result != ERROR_PATH_NOT_FOUND)
            {
                error = result;
            }
            const size_t dash = candidate.find_last_of(L'-');
            candidate.resize(dash == std::wstring::npos ? 0 : dash);
        }
    }
    return error;
}

std::vector<LanguagePack> InstalledLanguages(const wchar_t* folder)
{
    std::vector<LanguagePack> packs;
    ForEachFile(JoinPath(folder, L"*.po").c_str(), [&](const WIN32_FIND_DATAW& data) {
        // pattern also matches short names
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && HasFileExtension(data.cFileName, L".po") && wcslen(data.cFileName) > 3)
        {
            std::wstring code(data.cFileName, wcslen(data.cFileName) - 3);
            wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
            packs.push_back({code, GetLocaleInfoEx(code.c_str(), kNativeDisplayName, name, LOCALE_NAME_MAX_LENGTH) ? name : code});
            CharUpperBuffW(packs.back().name.data(), 1);
        }
        return true;
    });
    return packs;
}

const wchar_t* Translate(const wchar_t* english) noexcept
{
    const LanguageCatalog* catalog = g_catalog.load(std::memory_order_acquire);
    if (!catalog || !english)
    {
        return english;
    }
    const auto it = catalog->find(std::wstring_view(english));
    return it == catalog->end() ? english : it->second.c_str();
}

} // namespace win32ui
