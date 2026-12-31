// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/system/update_checker.h"

#include "win32ui/dialog/message_dialog.h"
#include "win32ui/json/reader.h"
#include "win32ui/system/error_text.h"
#include "win32ui/system/file_io.h"
#include "win32ui/system/hash.h"
#include "win32ui/system/http.h"
#include "win32ui/system/paths.h"
#include "win32ui/system/process_launch.h"
#include "win32ui/system/registry_value.h"
#include "win32ui/system/shell_open.h"
#include "win32ui/system/strings.h"
#include "win32ui/text/text.h"

#include <knownfolders.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cwchar>
#include <limits>
#include <new>
#include <optional>
#include <utility>

namespace win32ui
{

namespace
{

constexpr const wchar_t* kSetupSuffix = sizeof(void*) == 8 ? L"-x64.exe" : L"-x86.exe";
constexpr const wchar_t* kPortableSuffix = sizeof(void*) == 8 ? L"-x64.zip" : L"-x86.zip";
constexpr DWORD kSetupCancelledBeforeInstall = 2;
constexpr size_t kMaxReleaseJsonBytes = 4ull * 1024ull * 1024ull;
constexpr size_t kMaxSetupBytes = 192ull * 1024ull * 1024ull;

void DeleteSetup(std::wstring& path) noexcept
{
    DeleteFileW(path.c_str());
    const size_t separator = path.find_last_of(L'\\');
    if (separator != std::wstring::npos)
    {
        path.resize(separator);
        RemoveDirectoryW(path.c_str());
    }
}

// setup still runs when the app it closed tries to delete the download
void DeleteOldSetups(const UpdateSpec& spec)
{
    std::wstring temp;
    if (TempDirectory(&temp) != ERROR_SUCCESS)
    {
        return;
    }
    const std::wstring prefix = std::wstring(spec.app) + L"-";
    const size_t length = prefix.size() + RandomFileSuffix(L"").size() - 1;
    ForEachFile(JoinPath(temp, prefix + L"*").c_str(), [&](const WIN32_FIND_DATAW& folder) {
        if ((folder.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == FILE_ATTRIBUTE_DIRECTORY && std::wcslen(folder.cFileName) == length)
        {
            const std::wstring path = JoinPath(temp, folder.cFileName);
            ForEachFile(JoinPath(path, prefix + L"Setup-*.exe").c_str(), [&](const WIN32_FIND_DATAW& file) {
                std::wstring setup = JoinPath(path, file.cFileName);
                DeleteSetup(setup);
                return true;
            });
        }
        return true;
    });
}

} // namespace

struct UpdatePayload final : PostedPayload
{
    ~UpdatePayload() override
    {
        if (installed && !download_path.empty())
        {
            verified.reset();
            DeleteSetup(download_path);
        }
    }

    uint64_t generation = 0;
    bool silent = false;
    bool failed = false;
    bool installed = false;
    bool setup_exited = false;
    DWORD exit_code = 0;
    std::wstring version;
    std::wstring download_url;
    std::wstring file_name;
    std::string sha256;
    UniqueFile verified;
    std::wstring download_path;
    std::wstring error;
};

namespace
{

const wchar_t* InstallScope(const wchar_t* uninstall_key)
{
    const std::wstring directory = ModuleDirectory();
    for (const auto& [root, scope] : {std::pair{HKEY_LOCAL_MACHINE, L"/ALLUSERS"}, std::pair{HKEY_CURRENT_USER, L"/CURRENTUSER"}})
    {
        std::wstring location;
        if (ReadRegistryString(root, uninstall_key, L"InstallLocation", &location) != ERROR_SUCCESS)
        {
            continue;
        }
        if (location.size() > 3)
        {
            location.resize(std::max<size_t>(3, location.find_last_not_of(L'\\') + 1));
        }
        if (EqualsInsensitive(location, directory))
        {
            return scope;
        }
    }
    return nullptr;
}

} // namespace

std::wstring PortableDataDirectory(const wchar_t* uninstall_key)
{
    const std::wstring directory = ModuleDirectory();
    bool installed = directory.empty() || InstallScope(uninstall_key);
    // entry of a setup for one user is missing for others, its uninstaller isnt
    ForEachFile(JoinPath(directory, L"unins???.exe").c_str(), [&](const WIN32_FIND_DATAW&) {
        installed = true;
        return false;
    });
    return installed ? std::wstring() : JoinPath(directory, L"data");
}

namespace
{

std::wstring ReleasePage(const UpdateSpec& spec, const std::wstring& tag)
{
    std::wstring page = std::wstring(L"https://github.com/") + spec.repository + L"/releases";
    const bool plain = !tag.empty() && tag.find_first_not_of(L"0123456789.-_abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") == std::wstring::npos;
    return plain ? page + L"/tag/" + tag : page;
}

std::wstring FetchRelease(const UpdateSpec& spec, std::wstring_view url, size_t max_bytes, const std::atomic_bool& cancel, const auto& output)
{
    bool rejected = false;
    const auto allow = [&](std::wstring_view host, bool secure) {
        constexpr const wchar_t* kHosts[] = {L"github.com", L"api.github.com", L"objects.githubusercontent.com", L"release-assets.githubusercontent.com"};
        rejected = !secure || std::ranges::none_of(kHosts, [&](const wchar_t* allowed) { return EqualsInsensitive(host, allowed); });
        return !rejected;
    };
    const DWORD error = HttpGet(url, spec.app, allow, max_bytes, cancel, output);
    if (rejected)
    {
        return Text(L"The release location isn't a trusted download address.");
    }
    if (error == ERROR_FILE_TOO_LARGE)
    {
        return Text(L"The download is too large.");
    }
    if (HRESULT_FACILITY(error) == FACILITY_HTTP)
    {
        return L"HTTP " + std::to_wstring(HRESULT_CODE(error));
    }
    return FormatWin32Error(error);
}

bool ReadRelease(const UpdateSpec& spec, const std::string& body, UpdatePayload* release, std::wstring* digest)
{
    const std::wstring text = Utf8ToWide(body).value_or(std::wstring());
    JsonReader tag(text);
    if (!tag.Object([&](const std::wstring& member) { return member == L"tag_name" ? tag.String(&release->version, 64) : tag.Skip(); }) || !tag.End())
    {
        return false;
    }
    std::wstring_view version = release->version;
    if (version.starts_with(L'v') || version.starts_with(L'V'))
    {
        version.remove_prefix(1);
    }
    const std::wstring_view repository = spec.repository;
    std::wstring expected(repository.substr(repository.find(L'/') + 1));
    expected.append(release->installed ? L"-Setup-" : L"-Portable-").append(version).append(release->installed ? kSetupSuffix : kPortableSuffix);
    JsonReader reader(text);
    return reader.Object([&](const std::wstring& member) {
        if (member != L"assets")
        {
            return reader.Skip();
        }
        return reader.Array([&] {
            std::wstring name;
            std::wstring link;
            std::wstring hash;
            const bool read = reader.Object([&](const std::wstring& field) {
                std::wstring* out = field == L"name"                   ? &name
                                    : field == L"browser_download_url" ? &link
                                    : field == L"digest"               ? &hash
                                                                       : nullptr;
                return out && reader.Next() == L'"' ? reader.String(out) : reader.Skip();
            });
            if (read && release->download_url.empty() && EqualsInsensitive(name, expected))
            {
                release->download_url = std::move(link);
                release->file_name = std::move(name);
                *digest = std::move(hash);
            }
            return read;
        });
    }) && reader.End();
}

std::optional<std::array<unsigned, 3>> VersionParts(std::wstring_view text)
{
    if (text.starts_with(L'v') || text.starts_with(L'V'))
    {
        text.remove_prefix(1);
    }
    std::array<unsigned, 3> parts = {};
    for (size_t i = 0; i < parts.size(); ++i)
    {
        const size_t end = text.find(L'.');
        const std::wstring_view field = text.substr(0, end);
        if ((end == text.npos) != (i == parts.size() - 1) || field.find_first_not_of(L"0123456789") != field.npos)
        {
            return std::nullopt;
        }
        const auto value = ParseUnsigned(field);
        if (!value || *value > std::numeric_limits<unsigned>::max())
        {
            return std::nullopt;
        }
        parts[i] = static_cast<unsigned>(*value);
        text.remove_prefix(field.size() + (end != text.npos));
    }
    return parts;
}

UniqueFile OpenVerifiedSetup(const std::wstring& path, size_t remaining, const Sha256Digest& expected, Sha256Hash& hash, const std::atomic_bool& cancel)
{
    UniqueFile file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    LARGE_INTEGER size = {};
    if (!file || !GetFileSizeEx(file.get(), &size) || static_cast<uint64_t>(size.QuadPart) != remaining)
    {
        return {};
    }
    char buffer[65536];
    while (remaining)
    {
        const DWORD count = static_cast<DWORD>(std::min(sizeof(buffer), remaining));
        DWORD read = 0;
        if (cancel.load() || !ReadFile(file.get(), buffer, count, &read, nullptr) || read != count)
        {
            return {};
        }
        if (hash.Update({buffer, read}))
        {
            return {};
        }
        remaining -= read;
    }
    Sha256Digest digest;
    if (hash.Finish(&digest) || digest != expected)
    {
        return {};
    }
    return file;
}

std::wstring DownloadFile(const UpdateSpec& spec, const std::wstring& url, UniqueFile file, const std::atomic_bool& cancel, UpdatePayload* payload)
{
    Sha256Hash hash;
    if (const DWORD error = hash.Start())
    {
        return FormatWin32Error(error);
    }
    size_t total = 0;
    DWORD sink_error = ERROR_SUCCESS;
    const auto consume = [&](std::string_view chunk) -> DWORD {
        if (cancel.load())
        {
            return ERROR_CANCELLED;
        }
        sink_error = WriteAll(file.get(), chunk);
        if (!sink_error)
        {
            total += chunk.size();
            sink_error = hash.Update(chunk);
        }
        return sink_error;
    };
    if (std::wstring error = FetchRelease(spec, url, kMaxSetupBytes, cancel, consume); !error.empty())
    {
        return sink_error ? FormatWin32Error(sink_error) : error;
    }
    Sha256Digest digest;
    if (const DWORD error = hash.Finish(&digest))
    {
        return FormatWin32Error(error);
    }
    if (!total || !EqualsInsensitive(HexBytes(digest, 0), std::wstring(payload->sha256.begin(), payload->sha256.end())))
    {
        return Text(L"The downloaded file doesn't match the release checksum.");
    }
    if (payload->installed)
    {
        if (const DWORD error = hash.Start())
        {
            return FormatWin32Error(error);
        }
        file.reset();
        payload->verified = OpenVerifiedSetup(payload->download_path, total, digest, hash, cancel);
        if (!payload->verified)
        {
            return Text(L"The downloaded setup changed after it was verified and wasn't started.");
        }
    }
    return {};
}

std::wstring SaveDownload(const UpdateSpec& spec, const std::wstring& url, const std::wstring& file_name, const std::atomic_bool& cancel, UpdatePayload* payload)
{
    const auto& sha256 = payload->sha256;
    const bool installed = payload->installed;
    if (sha256.size() != 64 || sha256.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
    {
        return Text(L"The release didn't publish a checksum for this download.");
    }
    const std::wstring prefix = std::wstring(spec.app) + L"-";
    std::wstring directory;
    DWORD directory_error = ERROR_SUCCESS;
    if (installed)
    {
        directory_error = CreateTempFolder(prefix, &directory);
    }
    else
    {
        directory = KnownFolderPath(FOLDERID_Downloads);
        directory_error = directory.empty() ? ERROR_PATH_NOT_FOUND : ERROR_SUCCESS;
    }
    if (directory_error != ERROR_SUCCESS)
    {
        return FormatWin32Error(directory_error);
    }
    std::wstring error;
    DWORD code = ERROR_FILE_EXISTS;
    try
    {
        for (int copy = 0; copy < 100 && code == ERROR_FILE_EXISTS; ++copy)
        {
            std::wstring name = installed ? prefix + L"Setup-" + RandomFileSuffix(L".exe").substr(1) : file_name;
            if (copy > 0)
            {
                name.insert(name.size() - 4, L" (" + std::to_wstring(copy) + L")");
            }
            std::wstring candidate = JoinPath(directory, name);
            if (candidate.size() >= MAX_PATH)
            {
                candidate = ExtendedPath(candidate.c_str());
            }
            UniqueFile file(CreateFileW(candidate.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
            code = file ? ERROR_SUCCESS : GetLastError();
            if (file)
            {
                payload->download_path = std::move(candidate);
                error = DownloadFile(spec, url, std::move(file), cancel, payload);
                if (cancel.load())
                {
                    code = ERROR_CANCELLED;
                }
                else if (error.empty())
                {
                    return {};
                }
            }
        }
    }
    catch (const std::exception&)
    {
        code = ERROR_NOT_ENOUGH_MEMORY;
    }
    if (!payload->download_path.empty())
    {
        payload->verified.reset();
        DeleteFileW(payload->download_path.c_str());
        payload->download_path.clear();
    }
    if (installed)
    {
        RemoveDirectoryW(directory.c_str());
    }
    return code == ERROR_SUCCESS ? error : FormatWin32Error(code);
}

} // namespace

void UpdateChecker::Attach(HWND owner, UpdateSpec spec)
{
    owner_ = owner;
    spec_ = std::move(spec);
}

void UpdateChecker::Cancel()
{
    session_.CancelAndJoin();
    download_pending_ = false;
    DropSetup();
}

void UpdateChecker::Check(bool silent)
{
    // newer generation would discard an undelivered completion
    if (download_pending_ || SetupPending() || SetupRunning())
    {
        return;
    }
    session_.StartIfIdle(L"UpdateCheckThread", [this, silent](uint64_t generation, std::atomic_bool& cancel) {
        auto payload = std::make_unique<UpdatePayload>();
        payload->generation = generation;
        payload->silent = silent;
        payload->installed = InstallScope(spec_.uninstall_key) != nullptr;
        try
        {
            if (payload->installed)
            {
                DeleteOldSetups(spec_);
            }
            const std::wstring url = std::wstring(L"https://api.github.com/repos/") + spec_.repository + L"/releases/latest";
            std::string json;
            payload->error = FetchRelease(spec_, url, kMaxReleaseJsonBytes, cancel, &json);
            std::wstring digest;
            if (payload->error.empty() && (!ReadRelease(spec_, json, payload.get(), &digest) || !VersionParts(payload->version)))
            {
                payload->error = Text(L"The response didn't contain a release.");
            }
            payload->sha256 = digest.starts_with(L"sha256:") ? WideToMultiByte(digest.substr(7), CP_UTF8) : std::string();
        }
        catch (const std::exception&)
        {
            payload->error = FormatWin32Error(ERROR_NOT_ENOUGH_MEMORY);
        }
        payload->failed = !payload->error.empty();
        PostPayload(owner_, spec_.message, static_cast<WPARAM>(generation), payload, cancel);
    });
}

void UpdateChecker::Download(const UpdatePayload& release)
{
    // allocated here, a failed allocation in the worker would leave download_pending_ set
    auto completion = std::make_unique<UpdatePayload>();
    completion->sha256 = release.sha256;
    completion->installed = release.installed;
    const bool started = session_.StartIfIdle(
        L"UpdateDownloadThread",
        [this, completion = completion.get(), url = release.download_url, file_name = release.file_name](uint64_t generation, std::atomic_bool& cancel) {
            std::unique_ptr<UpdatePayload> payload(completion);
            payload->generation = generation;
            try
            {
                payload->error = SaveDownload(spec_, url, file_name, cancel, payload.get());
                payload->failed = !payload->error.empty();
            }
            catch (const std::exception&)
            {
                payload->failed = true;
            }
            PostPayload(owner_, spec_.message, static_cast<WPARAM>(generation), payload, cancel);
        }
    );
    if (started)
    {
        completion.release();
        download_pending_ = true;
        spec_.status(std::wstring(Text(L"Downloading")) + L": " + spec_.app + L" " + release.version);
    }
}

void UpdateChecker::Apply(LPARAM lparam)
{
    const auto payload = TakePayload<UpdatePayload>(lparam);
    if (!payload || !session_.IsCurrent(payload->generation))
    {
        return;
    }
    session_.Join();
    const bool downloaded = std::exchange(download_pending_, false);
    if (downloaded)
    {
        spec_.status({});
    }
    if (payload->setup_exited)
    {
        setup_running_ = false;
        EnableWindow(owner_, TRUE);
        const wchar_t* message = Text(L"The update couldn't be installed.");
        if (payload->failed)
        {
            ShowError(owner_, message, payload->exit_code);
        }
        else if (payload->exit_code != kSetupCancelledBeforeInstall)
        {
            ShowMessage(owner_, {.title = Text(L"Error"), .message = message, .details = std::wstring(Text(L"Exit code")) + L": " + std::to_wstring(payload->exit_code)});
        }
        return;
    }
    if (payload->failed)
    {
        if (!payload->silent)
        {
            ShowMessage(owner_, {
                                    .title = Text(L"Error"),
                                    .message = downloaded ? Text(L"The update couldn't be downloaded.") : Text(L"Failed to reach the update server."),
                                    .details = payload->error.empty() ? FormatWin32Error(ERROR_NOT_ENOUGH_MEMORY) : payload->error,
                                });
        }
        return;
    }
    if (!payload->download_path.empty())
    {
        if (!payload->installed)
        {
            RevealInExplorer(owner_, payload->download_path);
            return;
        }
        DropSetup();
        setup_path_ = std::exchange(payload->download_path, {});
        setup_file_ = std::move(payload->verified);
        return;
    }
    if (VersionParts(payload->version) <= VersionParts(spec_.version))
    {
        if (!payload->silent)
        {
            ShowMessage(owner_, {.title = Text(L"Information"), .message = Text(L"This is the latest version.")});
        }
        return;
    }
    const bool found = !payload->download_url.empty();
    MessageSpec prompt;
    prompt.title = Text(L"Update Available");
    prompt.message = std::wstring(spec_.app) + L" " + payload->version + L" (" + Text(L"installed") + L": " + spec_.version + L")\n\n" +
                     (!found               ? Text(L"No download was found for this build. Open the release page?")
                      : payload->installed ? Text(L"Download and install it now? The app restarts once the update is installed.")
                                           : Text(L"Download the new portable version?"));
    if (found)
    {
        prompt.buttons.push_back({IDYES, payload->installed ? Text(L"Update") : Text(L"Download Portable")});
    }
    if (!found || !payload->installed)
    {
        prompt.buttons.push_back({IDNO, Text(L"Open Release")});
    }
    prompt.buttons.push_back({IDCANCEL, Text(L"Close")});
    // nobody asked for it, the Enter can be meant for something else
    prompt.default_id = payload->silent ? IDCANCEL : prompt.buttons.front().id;
    prompt.outer_width_dip = 420;
    const INT_PTR choice = ShowMessage(owner_, prompt);
    if (choice == IDYES)
    {
        Download(*payload);
    }
    else if (choice == IDNO)
    {
        ShellOpen(owner_, ReleasePage(spec_, payload->version).c_str());
    }
}

bool UpdateChecker::StartSetup()
{
    std::unique_ptr<UpdatePayload> completion;
    UniqueHandle setup;
    try
    {
        completion = std::make_unique<UpdatePayload>();
        completion->installed = true;
        completion->download_path.swap(setup_path_);
        // held until the setup ends, nobody can swap its file
        completion->verified = std::move(setup_file_);
        completion->setup_exited = true;
        std::wstring arguments = spec_.setup_arguments();
        const auto& path = completion->download_path;
        if (arguments.empty())
        {
            SetLastError(ERROR_INVALID_DATA);
        }
        else
        {
            arguments.insert(0, L"/VERYSILENT /NORESTART ");
            if (const wchar_t* scope = InstallScope(spec_.uninstall_key))
            {
                arguments.append(L" ").append(scope);
            }
            if (path.size() >= MAX_PATH)
            {
                // shell launch can reject extended setup paths
                std::wstring command;
                AppendArgument(&command, path);
                command.append(L" ").append(arguments);
                STARTUPINFOW startup = {sizeof(startup)};
                PROCESS_INFORMATION process = {};
                if (CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
                {
                    const UniqueHandle thread(process.hThread);
                    setup.reset(process.hProcess);
                }
            }
            else
            {
                SHELLEXECUTEINFOW info = {sizeof(info)};
                info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
                info.hwnd = owner_;
                info.lpFile = path.c_str();
                info.lpParameters = arguments.c_str();
                info.nShow = SW_SHOWNORMAL;
                if (ShellExecuteExW(&info))
                {
                    setup.reset(info.hProcess);
                }
            }
        }
        if (!setup)
        {
            const DWORD error = GetLastError();
            ShowError(owner_, Text(L"The setup couldn't be started."), error);
            return false;
        }
    }
    catch (const std::bad_alloc&)
    {
        return false;
    }
    const uint64_t watcher = session_.Start(L"UpdateSetupThread", [this, process = setup.get(), completion = completion.get()](uint64_t generation, std::atomic_bool& cancel) {
        std::unique_ptr<UpdatePayload> payload(completion);
        const UniqueHandle owned(process);
        DWORD wait = WAIT_TIMEOUT;
        while (wait == WAIT_TIMEOUT)
        {
            if (cancel.load())
            {
                return;
            }
            wait = WaitForSingleObject(process, 200);
        }
        payload->generation = generation;
        if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(process, &payload->exit_code))
        {
            payload->failed = true;
            payload->exit_code = GetLastError();
        }
        PostPayload(owner_, spec_.message, static_cast<WPARAM>(generation), payload, cancel);
    });
    if (!watcher)
    {
        unwatched_setup_ = std::move(setup);
        return false;
    }
    setup.release();
    completion.release();
    setup_running_ = true;
    return true;
}

void UpdateChecker::DropSetup()
{
    if (!setup_path_.empty())
    {
        setup_file_.reset();
        DeleteSetup(setup_path_);
        setup_path_.clear();
    }
}

} // namespace win32ui
