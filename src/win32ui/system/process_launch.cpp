// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/system/process_launch.h"

#include "win32ui/handle_owner.h"
#include "win32ui/system/date_time.h"
#include "win32ui/system/process_launch_internal.h"
#include "win32ui/system/process_token.h"
#include "win32ui/system/process_token_internal.h"
#include "win32ui/system/service_control.h"
#include "win32ui/system/service_control_internal.h"
#include "win32ui/system/strings.h"

#include <shellapi.h>
#include <userenv.h>
#include <wtsapi32.h>

#include <exception>

namespace win32ui
{

namespace
{

struct DestroyEnvironment
{
    void operator()(LPVOID block) const noexcept
    {
        DestroyEnvironmentBlock(block);
    }
};
using UniqueEnvironment = UniqueNullable<LPVOID, DestroyEnvironment>;

struct FreeWts
{
    void operator()(PWTS_PROCESS_INFOW processes) const noexcept
    {
        WTSFreeMemory(processes);
    }
};

std::wstring QuoteArgument(std::wstring_view argument)
{
    if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring_view::npos)
    {
        return std::wstring(argument);
    }
    std::wstring quoted = L"\"";
    size_t backslashes = 0;
    for (const wchar_t character : argument)
    {
        if (character == L'"')
        {
            quoted.append(backslashes + 1, L'\\');
        }
        backslashes = character == L'\\' ? backslashes + 1 : 0;
        quoted.push_back(character);
    }
    quoted.append(backslashes, L'\\');
    quoted.push_back(L'"');
    return quoted;
}

std::wstring CommandLine(const wchar_t* exe, const wchar_t* arguments)
{
    std::wstring command = QuoteArgument(exe);
    if (arguments && *arguments)
    {
        command.append(L" ").append(arguments);
    }
    return command;
}

ULONGLONG CreationTime(HANDLE process)
{
    FILETIME created = {};
    FILETIME exited = {};
    FILETIME kernel = {};
    FILETIME user = {};
    return GetProcessTimes(process, &created, &exited, &kernel, &user) ? FileTimeTicks(created) : 0;
}

DWORD OpenSystemToken(DWORD session_id, UniqueHandle* token)
{
    DWORD lsass_pid = 0;
    DWORD winlogon_pid = 0;
    DWORD process_count = 0;
    PWTS_PROCESS_INFOW processes = nullptr;
    if (!WTSEnumerateProcessesW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &processes, &process_count))
    {
        return LastError();
    }
    const UniqueNullable<PWTS_PROCESS_INFOW, FreeWts> owned(processes);
    for (DWORD i = 0; i < process_count; ++i)
    {
        const auto& process = processes[i];
        if (!process.pProcessName || !process.pUserSid || !IsWellKnownSid(process.pUserSid, WELL_KNOWN_SID_TYPE::WinLocalSystemSid))
        {
            continue;
        }
        if (lsass_pid == 0 && process.SessionId == 0 && EqualsInsensitive(process.pProcessName, L"lsass.exe"))
        {
            lsass_pid = process.ProcessId;
        }
        else if (winlogon_pid == 0 && process.SessionId == session_id && EqualsInsensitive(process.pProcessName, L"winlogon.exe"))
        {
            winlogon_pid = process.ProcessId;
        }
    }
    // winlogon backs up a protected lsass that can refuse its token, the sid check catches a pid reused since the snapshot
    DWORD error = ERROR_NOT_FOUND;
    for (const DWORD process_id : {lsass_pid, winlogon_pid})
    {
        if (process_id == 0)
        {
            continue;
        }
        const UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id));
        bool match = false;
        if (!process || !OpenProcessToken(process.get(), TOKEN_DUPLICATE | TOKEN_QUERY, token->put()))
        {
            error = LastError();
        }
        else if (const DWORD check = CheckSystemToken(token->get(), &match); check != ERROR_SUCCESS)
        {
            error = check;
        }
        else if (match)
        {
            return ERROR_SUCCESS;
        }
    }
    token->reset();
    return error;
}

bool EnableAllPrivileges(HANDLE token)
{
    DWORD error = ERROR_SUCCESS;
    {
        std::vector<BYTE> buffer = TokenInformation(token, TokenPrivileges);
        if (buffer.empty())
        {
            error = LastError();
        }
        else
        {
            auto* privileges = reinterpret_cast<TOKEN_PRIVILEGES*>(buffer.data());
            for (DWORD i = 0; i < privileges->PrivilegeCount; ++i)
            {
                privileges->Privileges[i].Attributes = SE_PRIVILEGE_ENABLED;
            }
            AdjustTokenPrivileges(token, FALSE, privileges, static_cast<DWORD>(buffer.size()), nullptr, nullptr);
            error = GetLastError();
        }
    }
    SetLastError(error);
    return error == ERROR_SUCCESS;
}

DWORD OpenTrustedInstallerToken(UniqueHandle* token)
{
    const UniqueService scm(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    const UniqueService service(scm ? OpenServiceW(scm.get(), L"TrustedInstaller", SERVICE_QUERY_STATUS | SERVICE_START) : nullptr);
    if (!service)
    {
        return LastError();
    }
    SERVICE_STATUS_PROCESS status = {};
    DWORD error = QueryServiceProcess(service.get(), &status);
    error = error == ERROR_SUCCESS ? WaitWhileServicePending(service.get(), SERVICE_STOP_PENDING, &status) : error;
    // running or starting service only reports ERROR_SERVICE_ALREADY_RUNNING to the start
    error = error == ERROR_SUCCESS ? StartServiceAndWait(service.get(), &status) : error;
    if (error != ERROR_SUCCESS)
    {
        return error;
    }
    if (status.dwProcessId == 0)
    {
        return ERROR_SERVICE_NOT_ACTIVE;
    }
    const UniqueHandle process(OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, status.dwProcessId));
    if (!process || !OpenProcessToken(process.get(), MAXIMUM_ALLOWED, token->put()))
    {
        return LastError();
    }
    // service can stop and its pid be reused after the status was read
    bool match = false;
    error = CheckTrustedInstallerToken(token->get(), true, &match);
    if (error != ERROR_SUCCESS)
    {
        return error;
    }
    return match ? ERROR_SUCCESS : ERROR_SERVICE_NOT_ACTIVE;
}

DWORD LaunchWithToken(HANDLE token, const wchar_t* exe, const wchar_t* arguments, bool as_user)
{
    UniqueEnvironment environment;
    if (!CreateEnvironmentBlock(environment.put(), token, FALSE))
    {
        return LastError();
    }
    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    startup.lpDesktop = const_cast<LPWSTR>(L"winsta0\\default");
    PROCESS_INFORMATION process = {};
    std::wstring command = CommandLine(exe, arguments);
    const BOOL launched =
        as_user ? CreateProcessAsUserW(token, exe, command.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT, environment.get(), nullptr, &startup, &process)
                : CreateProcessWithTokenW(token, 0, exe, command.data(), CREATE_UNICODE_ENVIRONMENT, environment.get(), nullptr, &startup, &process);
    if (!launched)
    {
        return LastError();
    }
    const UniqueHandle thread(process.hThread);
    const UniqueHandle child(process.hProcess);
    return ERROR_SUCCESS;
}

// debug privilege on a thread token copy, then system impersonation to reach the service, source is the system or service token
DWORD OpenSourceToken(DWORD session_id, bool trusted_installer, UniqueHandle* source_token)
{
    UniqueHandle current_token;
    UniqueHandle current_impersonation;
    UniqueHandle system_impersonation;
    if (!OpenProcessToken(GetCurrentProcess(), MAXIMUM_ALLOWED, current_token.put()) ||
        !DuplicateTokenEx(current_token.get(), MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenImpersonation, current_impersonation.put()) ||
        !EnablePrivilege(current_impersonation.get(), SE_DEBUG_NAME) || !SetThreadToken(nullptr, current_impersonation.get()))
    {
        return LastError();
    }
    if (const DWORD error = OpenSystemToken(session_id, source_token); error != ERROR_SUCCESS)
    {
        return error;
    }
    if (!DuplicateTokenEx(source_token->get(), MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenImpersonation, system_impersonation.put()) ||
        !EnableAllPrivileges(system_impersonation.get()) || !SetThreadToken(nullptr, system_impersonation.get()))
    {
        return LastError();
    }
    return trusted_installer ? OpenTrustedInstallerToken(source_token) : ERROR_SUCCESS;
}

DWORD LaunchElevatedToken(const wchar_t* exe, const wchar_t* arguments, bool trusted_installer)
{
    UniqueHandle source_token;
    UniqueHandle target_token;
    DWORD session_id = 0;
    const DWORD error = ProcessIdToSessionId(GetCurrentProcessId(), &session_id) ? OpenSourceToken(session_id, trusted_installer, &source_token) : LastError();
    if (error != ERROR_SUCCESS)
    {
        return error;
    }
    if (!DuplicateTokenEx(source_token.get(), MAXIMUM_ALLOWED, nullptr, SecurityIdentification, TokenPrimary, target_token.put()) ||
        !SetTokenInformation(target_token.get(), TokenSessionId, &session_id, sizeof(session_id)) || !EnableAllPrivileges(target_token.get()))
    {
        return LastError();
    }
    return LaunchWithToken(target_token.get(), exe, arguments, true);
}

DWORD SaveThreadToken(UniqueHandle* token)
{
    return OpenThreadToken(GetCurrentThread(), TOKEN_IMPERSONATE | TOKEN_QUERY, TRUE, token->put()) || GetLastError() == ERROR_NO_TOKEN ? ERROR_SUCCESS : LastError();
}

// no temporary identity may stay, the process token is the fallback, the process ends when reverting fails too
DWORD RestoreThreadToken(const UniqueHandle& token)
{
    if (token ? SetThreadToken(nullptr, token.get()) : RevertToSelf())
    {
        return ERROR_SUCCESS;
    }
    const DWORD error = LastError();
    if (!RevertToSelf())
    {
        TerminateProcess(GetCurrentProcess(), error);
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
    return error;
}

DWORD Impersonate(bool trusted_installer)
{
    UniqueHandle previous_token;
    DWORD error = SaveThreadToken(&previous_token);
    if (error != ERROR_SUCCESS)
    {
        return error;
    }
    try
    {
        UniqueHandle source_token;
        UniqueHandle impersonation;
        DWORD session_id = 0;
        error = ProcessIdToSessionId(GetCurrentProcessId(), &session_id) ? OpenSourceToken(session_id, trusted_installer, &source_token) : LastError();
        if (error == ERROR_SUCCESS &&
            (!DuplicateTokenEx(source_token.get(), MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenImpersonation, impersonation.put()) ||
             !EnableAllPrivileges(impersonation.get()) || !SetThreadToken(nullptr, impersonation.get())))
        {
            error = LastError();
        }
    }
    catch (const std::exception&)
    {
        error = ERROR_NOT_ENOUGH_MEMORY;
    }
    if (error != ERROR_SUCCESS)
    {
        RestoreThreadToken(previous_token);
    }
    return error;
}

DWORD LaunchImpersonated(const wchar_t* exe, const wchar_t* arguments, bool trusted_installer, DWORD* restore_error)
{
    *restore_error = ERROR_SUCCESS;
    if (!exe || !*exe)
    {
        return ERROR_INVALID_PARAMETER;
    }
    UniqueHandle previous_token;
    if (const DWORD error = SaveThreadToken(&previous_token); error != ERROR_SUCCESS)
    {
        return error;
    }
    DWORD error = ERROR_SUCCESS;
    try
    {
        error = LaunchElevatedToken(exe, arguments, trusted_installer);
    }
    catch (const std::exception&)
    {
        error = ERROR_NOT_ENOUGH_MEMORY;
    }
    *restore_error = RestoreThreadToken(previous_token);
    return error;
}

}

DWORD ShellLaunch(HWND owner, const wchar_t* verb, const wchar_t* file, const wchar_t* parameters, const wchar_t* file_class)
{
    if (!file || !*file)
    {
        return ERROR_INVALID_PARAMETER;
    }
    SHELLEXECUTEINFOW info = {};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI | (file_class ? SEE_MASK_CLASSNAME : 0);
    info.hwnd = owner;
    info.lpVerb = verb;
    info.lpFile = file;
    info.lpParameters = parameters && *parameters ? parameters : nullptr;
    info.lpClass = file_class;
    info.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&info) ? ERROR_SUCCESS : LastError();
}

std::vector<std::wstring> CommandLineArgs(DWORD* error)
{
    int count = 0;
    const UniqueLocal<LPWSTR*> argv(CommandLineToArgvW(GetCommandLineW(), &count));
    if (error)
    {
        *error = argv ? ERROR_SUCCESS : LastError();
    }
    return argv ? std::vector<std::wstring>(argv.get() + (count > 0 ? 1 : 0), argv.get() + count) : std::vector<std::wstring>();
}

void AppendArgument(std::wstring* arguments, std::wstring_view argument)
{
    if (!arguments->empty())
    {
        arguments->push_back(L' ');
    }
    arguments->append(QuoteArgument(argument));
}

DWORD LaunchProcess(HWND owner, const wchar_t* exe, const wchar_t* arguments)
{
    return ShellLaunch(owner, L"open", exe, arguments, nullptr);
}

DWORD LaunchElevated(HWND owner, const wchar_t* exe, const wchar_t* arguments)
{
    return ShellLaunch(owner, L"runas", exe, arguments, nullptr);
}

DWORD LaunchAsSystem(const wchar_t* exe, const wchar_t* arguments, DWORD* restore_error)
{
    return LaunchImpersonated(exe, arguments, false, restore_error);
}

DWORD LaunchAsTrustedInstaller(const wchar_t* exe, const wchar_t* arguments, DWORD* restore_error)
{
    return LaunchImpersonated(exe, arguments, true, restore_error);
}

DWORD ImpersonateSystem()
{
    return Impersonate(false);
}

DWORD ImpersonateTrustedInstaller()
{
    return Impersonate(true);
}

DWORD LaunchAsShellUser(const wchar_t* exe, const wchar_t* arguments, DWORD* restore_error)
{
    *restore_error = ERROR_SUCCESS;
    if (!exe || !*exe)
    {
        return ERROR_INVALID_PARAMETER;
    }
    const UniqueHandle shell_token = OpenShellToken(TOKEN_DUPLICATE);
    UniqueHandle target_token;
    if (!shell_token || !DuplicateTokenEx(shell_token.get(), MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary, target_token.put()))
    {
        return LastError();
    }
    return LaunchWithToken(target_token.get(), exe, arguments, false);
}

ULONGLONG ProcessCreationTime(DWORD process_id)
{
    const UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id));
    return process ? CreationTime(process.get()) : 0;
}

DWORD WaitForProcessExit(DWORD process_id, ULONGLONG creation_time, DWORD timeout_ms)
{
    if (process_id == 0 || process_id == GetCurrentProcessId())
    {
        return ERROR_SUCCESS;
    }
    const UniqueHandle process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id));
    if (!process)
    {
        const DWORD error = GetLastError();
        // no process has the id any more
        return error == ERROR_INVALID_PARAMETER ? ERROR_SUCCESS : error;
    }
    const ULONGLONG created = CreationTime(process.get());
    if (created == 0)
    {
        return LastError();
    }
    if (created != creation_time)
    {
        return ERROR_SUCCESS;
    }
    const DWORD wait = WaitForSingleObject(process.get(), timeout_ms);
    if (wait == WAIT_FAILED)
    {
        return LastError();
    }
    return wait == WAIT_TIMEOUT ? WAIT_TIMEOUT : ERROR_SUCCESS;
}

}
