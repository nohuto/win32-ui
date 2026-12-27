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
    // strings have to outlive the checker
    const wchar_t* app;
    // owner/name on github, its assets are <name>-Setup-<version>-<x64 or x86>.exe and <name>-Portable-<version>-<x64 or x86>.zip
    const wchar_t* repository;
    // three numbers like 1.2.3
    const wchar_t* version;
    // of the inno setup, its InstallLocation tells installed from portable copies
    const wchar_t* uninstall_key;
    // posted to the window, pass it to Apply, DiscardPayloads takes what is left
    UINT message;
    // required, empty text ends the message
    std::function<void(const std::wstring&)> status;
    // required, added to the silent ones, the setup isnt started when empty
    std::function<std::wstring()> setup_arguments;
};

// data folder next to the exe, empty for a copy installed by this inno setup
std::wstring PortableDataDirectory(const wchar_t* uninstall_key);

struct UpdatePayload;

// app starts a pending setup itself after closing its work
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

    // disable the window while SetupRunning, Apply enables it again, nothing is posted after false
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
