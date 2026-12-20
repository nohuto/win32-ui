// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <atomic>
#include <functional>
#include <string>
#include <string_view>

namespace win32ui
{

using HttpHostCheck = std::function<bool(std::wstring_view host, bool secure)>;

// cancel is polled every 100 ms while a request operation runs, setup steps and closing the request can take longer
DWORD HttpGet(std::wstring_view url, const wchar_t* user_agent, const HttpHostCheck& allow, size_t max_bytes, const std::atomic_bool& cancel, std::string* body);
DWORD HttpGet(std::wstring_view url, const wchar_t* user_agent, const HttpHostCheck& allow, size_t max_bytes, const std::atomic_bool& cancel, const std::function<DWORD(std::string_view)>& consume);

} // namespace win32ui
