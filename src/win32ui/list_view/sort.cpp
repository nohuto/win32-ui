// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/list_view/sort.h"

#include "win32ui/handle_owner.h"
#include "win32ui/list_view/list_view.h"
#include "win32ui/list_view/list_view_internal.h"
#include "win32ui/system/strings.h"

#include <commctrl.h>

#include <cerrno>
#include <clocale>
#include <cstdlib>
#include <cwctype>
#include <iterator>
#include <string>
#include <utility>

namespace win32ui
{

namespace
{

struct LocaleCloser
{
    void operator()(_locale_t locale) const noexcept
    {
        _free_locale(locale);
    }
};

// wcstod rounds past 2^53, integers within 64 bits also keep their exact value
struct CellNumber
{
    double value = 0;
    bool exact = false;
    bool negative = false;
    unsigned long long magnitude = 0;
};

bool ReadCellNumber(std::wstring_view text, CellNumber* number)
{
    static const UniqueNullable<_locale_t, LocaleCloser> c_locale(_create_locale(LC_NUMERIC, "C"));
    const size_t start = text.find_first_not_of(L' ');
    if (!c_locale.get() || start == std::wstring_view::npos)
    {
        return false;
    }
    text.remove_prefix(start);
    const auto digit = [](wchar_t character) { return _iswdigit_l(character, c_locale.get()) != 0; };
    const bool leading_digit = digit(text[0]) || ((text[0] == L'-' || text[0] == L'.') && text.size() > 1 && digit(text[1]));
    if (!leading_digit)
    {
        return false;
    }
    // wcstod needs a terminated copy, of the characters a number can hold only
    text = text.substr(0, text.find_first_not_of(L"0123456789abcdefABCDEFpPxX+-."));
    wchar_t short_text[64];
    std::wstring long_text;
    const wchar_t* terminated = short_text;
    if (text.size() < std::size(short_text))
    {
        short_text[text.copy(short_text, text.size())] = L'\0';
    }
    else
    {
        long_text.assign(text);
        terminated = long_text.c_str();
    }
    wchar_t* end = nullptr;
    number->value = _wcstod_l(terminated, &end, c_locale.get());
    if (end == terminated)
    {
        return false;
    }
    // exact only when the integer read covers what wcstod read, 0x prefixes as wcstod reads them
    const wchar_t* digits = terminated[0] == L'-' ? terminated + 1 : terminated;
    const bool hex = digits[0] == L'0' && (digits[1] == L'x' || digits[1] == L'X');
    wchar_t* integer_end = nullptr;
    errno = 0;
    number->magnitude = _wcstoui64_l(digits, &integer_end, hex ? 16 : 10, c_locale.get());
    number->exact = integer_end == end && errno != ERANGE;
    number->negative = digits != terminated && number->magnitude != 0;
    return true;
}

int CompareSigned(bool left_negative, unsigned long long left, bool right_negative, unsigned long long right)
{
    if (left_negative != right_negative)
    {
        return left_negative ? -1 : 1;
    }
    const int order = (left > right) - (left < right);
    return left_negative ? -order : order;
}

// a double that ties with an integer is a whole number, at most 2^64 from zero
int CompareWhole(const CellNumber& exact, double value)
{
    const double magnitude = value < 0 ? -value : value;
    if (magnitude >= 0x1p64)
    {
        return value < 0 ? 1 : -1;
    }
    const auto whole = static_cast<unsigned long long>(magnitude);
    return CompareSigned(exact.negative, exact.magnitude, value < 0 && whole != 0, whole);
}

// rounding keeps the order of different doubles, ties need the exact integers
int CompareNumbers(const CellNumber& left, const CellNumber& right)
{
    if (left.value != right.value)
    {
        return left.value < right.value ? -1 : 1;
    }
    if (left.exact && right.exact)
    {
        return CompareSigned(left.negative, left.magnitude, right.negative, right.magnitude);
    }
    if (left.exact)
    {
        return CompareWhole(left, right.value);
    }
    return right.exact ? -CompareWhole(right, left.value) : 0;
}

struct SortContext
{
    ListItemCompare compare = nullptr;
    void* context = nullptr;
    int column = 0;
    bool ascending = true;
    const SortKeys* earlier = nullptr;
};

int CALLBACK CompareItems(LPARAM left, LPARAM right, LPARAM parameter)
{
    const auto& sort = *reinterpret_cast<const SortContext*>(parameter);
    return CompareSorted(sort.column, sort.ascending, *sort.earlier, [&](int column) { return sort.compare(left, right, column, sort.context); });
}

}

int CompareListText(std::wstring_view left, std::wstring_view right, bool numbers)
{
    if (numbers)
    {
        CellNumber left_value;
        CellNumber right_value;
        const bool left_number = ReadCellNumber(left, &left_value);
        const bool right_number = ReadCellNumber(right, &right_value);
        if (left_number != right_number)
        {
            return left_number ? -1 : 1;
        }
        if (const int order = left_number ? CompareNumbers(left_value, right_value) : 0)
        {
            return order;
        }
    }
    if (left.empty() || right.empty())
    {
        return static_cast<int>(left.empty()) - static_cast<int>(right.empty());
    }
    return CompareInsensitive(left, right);
}

int CALLBACK CompareTextRows(LPARAM left, LPARAM right, int column, void* rows)
{
    const TextRows& table = *static_cast<const TextRows*>(rows);
    const auto cell = [&](LPARAM row) {
        const size_t index = static_cast<size_t>(row);
        return index < table.size() && column >= 0 && static_cast<size_t>(column) < table[index].size() ? std::wstring_view(table[index][static_cast<size_t>(column)]) : std::wstring_view();
    };
    return CompareListText(cell(left), cell(right), true);
}

void UpdateListSortState(int column, bool toggle, int* sort_column, bool* ascending, SortKeys* earlier)
{
    if (!sort_column || !ascending || column < 0)
    {
        return;
    }
    if (toggle && *sort_column == column)
    {
        *ascending = !*ascending;
        return;
    }
    if (earlier && *sort_column != column && *sort_column >= 0)
    {
        std::erase_if(*earlier, [&](const std::pair<int, bool>& key) { return key.first == column || key.first == *sort_column; });
        earlier->insert(earlier->begin(), {*sort_column, *ascending});
    }
    *sort_column = column;
    if (toggle)
    {
        *ascending = true;
    }
}

bool SortListViewItems(HWND list, int column, bool toggle, int* sort_column, bool* ascending, SortKeys* earlier, ListItemCompare compare, void* context)
{
    if (!list || !sort_column || !ascending || !compare || column < 0 || (GetWindowLongPtrW(list, GWL_STYLE) & LVS_OWNERDATA))
    {
        return false;
    }
    // the caller keeps its keys when the list does not sort
    int sorted_column = *sort_column;
    bool sorted_ascending = *ascending;
    SortKeys sorted_earlier = earlier ? *earlier : SortKeys();
    UpdateListSortState(column, toggle, &sorted_column, &sorted_ascending, &sorted_earlier);
    const SortKeys none;
    SortContext sort;
    sort.compare = compare;
    sort.context = context;
    sort.column = sorted_column;
    sort.ascending = sorted_ascending;
    sort.earlier = earlier && !toggle ? &sorted_earlier : &none;
    // selection mark is a row index and must follow the moved item
    LPARAM mark = 0;
    const bool has_mark = ListViewItemData(list, ListView_GetSelectionMark(list), &mark);
    if (!ListView_SortItems(list, CompareItems, reinterpret_cast<LPARAM>(&sort)))
    {
        return false;
    }
    *sort_column = sorted_column;
    *ascending = sorted_ascending;
    if (earlier)
    {
        *earlier = std::move(sorted_earlier);
    }
    if (has_mark)
    {
        ListView_SetSelectionMark(list, FindListViewItemByData(list, mark));
    }
    UpdateListViewSort(list, *sort_column, *ascending);
    InvalidateRect(list, nullptr, TRUE);
    return true;
}

void UpdateListViewSort(HWND list, int column, bool ascending)
{
    HWND header = list ? ListView_GetHeader(list) : nullptr;
    const int count = header ? Header_GetItemCount(header) : 0;
    RecordListSort(list, column, column >= 0 ? (ascending ? HDF_SORTUP : HDF_SORTDOWN) : 0);
    bool changed = false;
    for (int display = 0; display < count; ++display)
    {
        HDITEMW item = {};
        item.mask = HDI_FORMAT;
        if (!Header_GetItem(header, display, &item))
        {
            continue;
        }
        const int current = item.fmt & (HDF_SORTUP | HDF_SORTDOWN);
        const int wanted = column >= 0 && ColumnSubItem(list, display) == column ? (ascending ? HDF_SORTUP : HDF_SORTDOWN) : 0;
        if (current == wanted)
        {
            continue;
        }
        item.fmt = (item.fmt & ~(HDF_SORTUP | HDF_SORTDOWN)) | wanted;
        Header_SetItem(header, display, &item);
        changed = true;
    }
    if (changed)
    {
        InvalidateRect(header, nullptr, TRUE);
    }
}

}
