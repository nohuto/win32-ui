// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/system/http.h"

#include "win32ui/handle_owner.h"
#include "win32ui/system/error_text.h"
#include "win32ui/system_api.h"

#include <shlwapi.h>
#include <winhttp.h>

#include <climits>
#include <memory>

namespace win32ui
{

namespace
{

constexpr DWORD kPieceBytes = 64 * 1024;

constexpr DWORD HttpStatusError(DWORD status) noexcept
{
    return static_cast<DWORD>(MAKE_HRESULT(SEVERITY_ERROR, FACILITY_HTTP, status));
}

using UniqueInternet = UniqueNative<HINTERNET, WinHttpCloseHandle>;

// one operation at a time, only the calling thread closes the handle, WinHTTP reuses closed handle values
struct AsyncRequest
{
    HINTERNET handle = nullptr;
    UniqueHandle done;
    UniqueHandle closed;
    bool callbacks = false;
    DWORD error = ERROR_SUCCESS;
    DWORD bytes = 0;
    // pending read writes here until the handle is closed
    char piece[kPieceBytes];

    AsyncRequest() = default;
    AsyncRequest(const AsyncRequest&) = delete;
    AsyncRequest& operator=(const AsyncRequest&) = delete;

    // cancel leaves the pending operation to the close
    DWORD Wait(const std::atomic_bool& cancel) const
    {
        for (;;)
        {
            if (cancel.load())
            {
                return ERROR_CANCELLED;
            }
            const DWORD wait = WaitForSingleObject(done.get(), 100);
            if (wait == WAIT_OBJECT_0)
            {
                return error;
            }
            if (wait != WAIT_TIMEOUT)
            {
                return GetLastError();
            }
        }
    }
};

// with callbacks installed it deletes once HANDLE_CLOSING signals, a failed close or wait leaks the state since callbacks can still come
struct RequestCloser
{
    void operator()(AsyncRequest* request) const noexcept
    {
        if (request->handle)
        {
            const bool closed = WinHttpCloseHandle(request->handle) != FALSE;
            if (request->callbacks && (!closed || WaitForSingleObject(request->closed.get(), INFINITE) != WAIT_OBJECT_0))
            {
                return;
            }
        }
        delete request;
    }
};

using RequestOwner = std::unique_ptr<AsyncRequest, RequestCloser>;

void CALLBACK RequestCallback(HINTERNET, DWORD_PTR context, DWORD status, void* info, DWORD length)
{
    auto* request = reinterpret_cast<AsyncRequest*>(context);
    if (!request)
    {
        return;
    }
    switch (status)
    {
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
        request->error = ERROR_SUCCESS;
        request->bytes = length;
        SetEvent(request->done.get());
        break;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
        request->error = static_cast<const WINHTTP_ASYNC_RESULT*>(info)->dwError;
        SetEvent(request->done.get());
        break;
    case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
        SetEvent(request->closed.get());
        break;
    default:
        break;
    }
}

struct UrlParts
{
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = 0;
    bool secure = false;
};

DWORD CrackUrl(const wchar_t* url, UrlParts* parts)
{
    URL_COMPONENTS components = {sizeof(components)};
    components.dwHostNameLength = static_cast<DWORD>(-1);
    components.dwUrlPathLength = static_cast<DWORD>(-1);
    components.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url, 0, 0, &components))
    {
        return GetLastError();
    }
    // it also cracks ftp and others, which would go out as http to their ports
    if (components.nScheme != INTERNET_SCHEME_HTTP && components.nScheme != INTERNET_SCHEME_HTTPS)
    {
        return ERROR_WINHTTP_UNRECOGNIZED_SCHEME;
    }
    parts->host.assign(components.lpszHostName, components.dwHostNameLength);
    parts->path.assign(components.lpszUrlPath, components.dwUrlPathLength);
    parts->path.append(components.lpszExtraInfo, components.dwExtraInfoLength);
    parts->port = components.nPort;
    parts->secure = components.nScheme == INTERNET_SCHEME_HTTPS;
    return ERROR_SUCCESS;
}

bool Allowed(const HttpHostCheck& allow, const UrlParts& parts)
{
    return allow ? allow(parts.host, parts.secure) : parts.secure;
}

DWORD RedirectUrl(HINTERNET request, std::wstring* url)
{
    DWORD size = 0;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER, &size, WINHTTP_NO_HEADER_INDEX);
    std::wstring location(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, location.data(), &size, WINHTTP_NO_HEADER_INDEX))
    {
        return GetLastError();
    }
    location.resize(size / sizeof(wchar_t));
    std::wstring combined(url->size() + location.size() + 2, L'\0');
    for (;;)
    {
        DWORD chars = static_cast<DWORD>(combined.size());
        const HRESULT result = UrlCombineW(url->c_str(), location.c_str(), combined.data(), &chars, 0);
        if (SUCCEEDED(result))
        {
            combined.resize(chars);
            *url = std::move(combined);
            return ERROR_SUCCESS;
        }
        if (result != E_POINTER || chars <= combined.size())
        {
            return Win32FromHResult(result);
        }
        combined.resize(chars);
    }
}

bool IsRedirect(DWORD status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

DWORD ContentLength(HINTERNET request, unsigned long long* length)
{
    wchar_t text[24] = {};
    DWORD size = sizeof(text);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, text, &size, WINHTTP_NO_HEADER_INDEX))
    {
        const DWORD error = GetLastError();
        return error == ERROR_WINHTTP_HEADER_NOT_FOUND ? ERROR_SUCCESS : error;
    }
    if (size == 0)
    {
        return ERROR_INVALID_DATA;
    }
    unsigned long long value = 0;
    for (const wchar_t c : std::wstring_view(text, size / sizeof(wchar_t)))
    {
        if (c < L'0' || c > L'9')
        {
            return ERROR_INVALID_DATA;
        }
        const unsigned digit = static_cast<unsigned>(c - L'0');
        if (value > (ULLONG_MAX - digit) / 10)
        {
            return ERROR_INVALID_DATA;
        }
        value = value * 10 + digit;
    }
    *length = value;
    return ERROR_SUCCESS;
}

// tls 1.2 is off by default on windows 7 and 8.0, windows 7 has it with KB3140245, other systems keep their defaults
void EnableTls12(HINTERNET session)
{
    const RTL_OSVERSIONINFOW& os = OsVersion();
    if (os.dwMajorVersion == 6 && (os.dwMinorVersion == 1 || os.dwMinorVersion == 2))
    {
        DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_1 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
    }
}

DWORD Download(std::wstring_view url, const wchar_t* user_agent, const HttpHostCheck& allow, size_t max_bytes, const std::atomic_bool& cancel, std::string* body, const std::function<DWORD(std::string_view)>& consume)
{
    std::wstring current(url);
    UrlParts parts;
    if (const DWORD error = CrackUrl(current.c_str(), &parts))
    {
        return error;
    }
    if (!Allowed(allow, parts))
    {
        return ERROR_ACCESS_DENIED;
    }
    if (cancel.load())
    {
        return ERROR_CANCELLED;
    }
    const auto failure = [&] {
        const DWORD error = GetLastError();
        return cancel.load() ? static_cast<DWORD>(ERROR_CANCELLED) : error;
    };
    UniqueInternet session(WinHttpOpen(user_agent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
    if (!session && !cancel.load())
    {
        // automatic proxy needs windows 8.1
        session.reset(WinHttpOpen(user_agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
    }
    if (!session)
    {
        return failure();
    }
    EnableTls12(session.get());
    // redirects are followed here so the host check runs before each hop is contacted
    for (int redirects = 0;; ++redirects)
    {
        if (cancel.load())
        {
            return ERROR_CANCELLED;
        }
        const UniqueInternet connect(WinHttpConnect(session.get(), parts.host.c_str(), parts.port, 0));
        if (!connect)
        {
            return failure();
        }
        const RequestOwner owner(new AsyncRequest);
        AsyncRequest& request = *owner;
        request.done.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (request.done)
        {
            request.closed.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        }
        if (!request.done || !request.closed)
        {
            return failure();
        }
        request.handle = WinHttpOpenRequest(connect.get(), L"GET", parts.path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, parts.secure ? WINHTTP_FLAG_SECURE : 0);
        if (!request.handle)
        {
            return failure();
        }
        DWORD_PTR context = reinterpret_cast<DWORD_PTR>(&request);
        DWORD no_redirects = WINHTTP_DISABLE_REDIRECTS;
        if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) || !WinHttpSetOption(request.handle, WINHTTP_OPTION_DISABLE_FEATURE, &no_redirects, sizeof(no_redirects)) ||
            !WinHttpSetTimeouts(request.handle, 5000, 10000, 10000, 30000) ||
            WinHttpSetStatusCallback(request.handle, RequestCallback, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0) == WINHTTP_INVALID_STATUS_CALLBACK)
        {
            return failure();
        }
        request.callbacks = true;
        // a reset connection can wake the wait early
        const auto run = [&](auto start) {
            if (cancel.load())
            {
                return static_cast<DWORD>(ERROR_CANCELLED);
            }
            const DWORD error = start() ? request.Wait(cancel) : GetLastError();
            return error && cancel.load() ? static_cast<DWORD>(ERROR_CANCELLED) : error;
        };

        if (const DWORD error = run([&] { return WinHttpSendRequest(request.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, context); }))
        {
            return error;
        }
        if (const DWORD error = run([&] { return WinHttpReceiveResponse(request.handle, nullptr); }))
        {
            return error;
        }
        DWORD status = 0;
        DWORD size = sizeof(status);
        if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
        {
            return GetLastError();
        }
        if (IsRedirect(status))
        {
            if (redirects == 10)
            {
                return ERROR_WINHTTP_REDIRECT_FAILED;
            }
            if (const DWORD error = RedirectUrl(request.handle, &current))
            {
                return error;
            }
            UrlParts next;
            if (const DWORD error = CrackUrl(current.c_str(), &next))
            {
                return error;
            }
            if (parts.secure && !next.secure)
            {
                return ERROR_WINHTTP_REDIRECT_FAILED;
            }
            if (!Allowed(allow, next))
            {
                return ERROR_ACCESS_DENIED;
            }
            parts = std::move(next);
            continue;
        }
        if (status != HTTP_STATUS_OK)
        {
            return HttpStatusError(status);
        }
        unsigned long long length = 0;
        if (const DWORD error = ContentLength(request.handle, &length))
        {
            return error;
        }
        if (length > max_bytes || (body && length > body->max_size()))
        {
            return ERROR_FILE_TOO_LARGE;
        }
        if (body)
        {
            body->reserve(static_cast<size_t>(length));
        }
        size_t total = 0;
        for (;;)
        {
            if (const DWORD error = run([&] { return WinHttpReadData(request.handle, request.piece, kPieceBytes, nullptr); }))
            {
                return error;
            }
            if (!body && cancel.load())
            {
                return ERROR_CANCELLED;
            }
            if (request.bytes == 0)
            {
                break;
            }
            if (request.bytes > max_bytes - total)
            {
                return ERROR_FILE_TOO_LARGE;
            }
            if (body)
            {
                body->append(request.piece, request.bytes);
            }
            else if (const DWORD error = consume({request.piece, request.bytes}))
            {
                return error;
            }
            total += request.bytes;
        }
        return total < length ? ERROR_HANDLE_EOF : ERROR_SUCCESS;
    }
}

} // namespace

DWORD HttpGet(std::wstring_view url, const wchar_t* user_agent, const HttpHostCheck& allow, size_t max_bytes, const std::atomic_bool& cancel, std::string* body)
{
    body->clear();
    return Download(url, user_agent, allow, max_bytes, cancel, body, {});
}

DWORD HttpGet(std::wstring_view url, const wchar_t* user_agent, const HttpHostCheck& allow, size_t max_bytes, const std::atomic_bool& cancel, const std::function<DWORD(std::string_view)>& consume)
{
    if (!consume)
    {
        return ERROR_INVALID_PARAMETER;
    }
    return Download(url, user_agent, allow, max_bytes, cancel, nullptr, consume);
}

} // namespace win32ui
