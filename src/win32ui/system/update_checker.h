// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/handle_owner.h"
#include "win32ui/system/worker.h"

#include <windows.h>

#include <functional>
#include <string>

namespace win32ui
{

struct UpdateSpec
{
    // the strings stay valid as long as the checker
    const wchar_t* app;
    // owner/name on github, its assets are <name>-Setup-<version>-<x64 or x86>.exe and <name>-Portable-<version>-<x64 or x86>.zip
    const wchar_t* repository;
    // three numbers like 1.2.3
    const wchar_t* version;
    // of the inno setup, InstallLocation tells an installed copy from a portable one
    const wchar_t* uninstall_key;
    // posted to the window for Apply, DiscardPayloads takes what is left
    UINT message;
    // required like setup_arguments, empty text ends the message
    std::function<void(const std::wstring&)> status;
    // added to the silent ones, the setup isnt started without any
    std::function<std::wstring()> setup_arguments;
};

// data next to the exe, empty for a copy the inno setup behind this key installed
std::wstring PortableDataDirectory(const wchar_t* uninstall_key);

struct UpdatePayload;

// checks the latest release and downloads it after asking, the app closes its work and starts a pending setup itself
class UpdateChecker
{
  public:
    UpdateChecker() = default;
    ~UpdateChecker()
    {
        Cancel();
    }
    UpdateChecker(const UpdateChecker&) = delete;
    UpdateChecker& operator=(const UpdateChecker&) = delete;

    void Attach(HWND owner, UpdateSpec spec);
    // silent shows only a newer version
    void Check(bool silent);
    void Apply(LPARAM lparam);
    void Cancel();

    bool SetupPending() const
    {
        return !setup_path_.empty();
    }

    bool SetupRunning() const
    {
        return setup_running_ || (unwatched_setup_ && WaitForSingleObject(unwatched_setup_.get(), 0) == WAIT_TIMEOUT);
    }

    // the app keeps its window disabled while SetupRunning, Apply enables it again, after false nothing is posted for the end
    bool StartSetup();
    void DropSetup();

  private:
    void Download(const UpdatePayload& release);

    HWND owner_ = nullptr;
    UpdateSpec spec_ = {};
    Session session_;
    std::wstring setup_path_;
    UniqueFile setup_file_;
    UniqueHandle unwatched_setup_;
    bool setup_running_ = false;
    bool download_pending_ = false;
};

} // namespace win32ui
