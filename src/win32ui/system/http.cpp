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

struct InternetCloser
{
    void operator()(HINTERNET handle) const noexcept
    {
        WinHttpCloseHandle(handle);
    }
};
using UniqueInternet = UniqueNullable<HINTERNET, InternetCloser>;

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

// frees the state on HANDLE_CLOSING, after a failed close or wait callbacks can still come, so it leaks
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

bool Allowed(HttpHostCheck allow, const UrlParts& parts)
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

bool ContentLength(HINTERNET request, unsigned long long* length)
{
    wchar_t text[24] = {};
    DWORD size = sizeof(text);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, text, &size, WINHTTP_NO_HEADER_INDEX) || size == 0)
    {
        return false;
    }
    unsigned long long value = 0;
    for (const wchar_t c : std::wstring_view(text, size / sizeof(wchar_t)))
    {
        if (c < L'0' || c > L'9')
        {
            return false;
        }
        value = value > (ULLONG_MAX - 9) / 10 ? ULLONG_MAX : value * 10 + static_cast<unsigned>(c - L'0');
    }
    *length = value;
    return true;
}

// tls 1.2 is off by default before windows 8.1, windows 7 has it with KB3140245, newer systems keep their defaults
bool HasTls12(HINTERNET session)
{
    const RTL_OSVERSIONINFOW& os = OsVersion();
    if (os.dwMajorVersion != 6 || os.dwMinorVersion >= 3)
    {
        return true;
    }
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_1 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    return WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols)) != FALSE;
}

}

DWORD HttpGet(std::wstring_view url, const wchar_t* user_agent, HttpHostCheck allow, size_t max_bytes, const std::atomic_bool& cancel, std::string* body)
{
    body->clear();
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
    UniqueInternet session(WinHttpOpen(user_agent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
    if (!session)
    {
        // automatic proxy needs windows 8.1
        session.reset(WinHttpOpen(user_agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
    }
    if (!session)
    {
        return GetLastError();
    }
    const bool tls12 = HasTls12(session.get());
    // redirects are followed here so the host check runs before each hop is contacted
    for (int redirects = 0;; ++redirects)
    {
        const UniqueInternet connect(WinHttpConnect(session.get(), parts.host.c_str(), parts.port, 0));
        if (!connect)
        {
            return GetLastError();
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
            return GetLastError();
        }
        request.handle = WinHttpOpenRequest(connect.get(), L"GET", parts.path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, parts.secure ? WINHTTP_FLAG_SECURE : 0);
        if (!request.handle)
        {
            return GetLastError();
        }
        DWORD_PTR context = reinterpret_cast<DWORD_PTR>(&request);
        DWORD no_redirects = WINHTTP_DISABLE_REDIRECTS;
        if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) || !WinHttpSetOption(request.handle, WINHTTP_OPTION_DISABLE_FEATURE, &no_redirects, sizeof(no_redirects)) ||
            WinHttpSetStatusCallback(request.handle, RequestCallback, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0) == WINHTTP_INVALID_STATUS_CALLBACK)
        {
            return GetLastError();
        }
        request.callbacks = true;
        // no operation starts after cancel, a failure after cancel counts as the cancel, a reset connection can wake the wait early
        const auto run = [&](auto start) {
            if (cancel.load())
            {
                return static_cast<DWORD>(ERROR_CANCELLED);
            }
            const DWORD error = start() ? request.Wait(cancel) : GetLastError();
            return error && cancel.load() ? static_cast<DWORD>(ERROR_CANCELLED) : error;
        };

        if (const DWORD error = run([&] {
                return WinHttpSetTimeouts(request.handle, 5000, 10000, 10000, 30000) && WinHttpSendRequest(request.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, context);
            }))
        {
            // handshake failure on a system without tls 1.2
            const bool no_protocol = !tls12 && parts.secure && (error == ERROR_WINHTTP_SECURE_FAILURE || error == ERROR_WINHTTP_CONNECTION_ERROR);
            return no_protocol ? static_cast<DWORD>(SEC_E_ALGORITHM_MISMATCH) : error;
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
        const bool announced = ContentLength(request.handle, &length);
        if (announced && length > max_bytes)
        {
            return ERROR_FILE_TOO_LARGE;
        }
        if (announced)
        {
            body->reserve(static_cast<size_t>(length));
        }
        for (;;)
        {
            if (const DWORD error = run([&] { return WinHttpReadData(request.handle, request.piece, kPieceBytes, nullptr); }))
            {
                return error;
            }
            if (request.bytes == 0)
            {
                break;
            }
            if (request.bytes > max_bytes - body->size())
            {
                return ERROR_FILE_TOO_LARGE;
            }
            body->append(request.piece, request.bytes);
        }
        return announced && body->size() < length ? ERROR_HANDLE_EOF : ERROR_SUCCESS;
    }
}

}
