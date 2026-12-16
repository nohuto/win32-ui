// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/handle_owner.h"

#include <windows.h>

namespace win32ui
{

struct CloseServiceHandleFn
{
    void operator()(SC_HANDLE service) const noexcept
    {
        CloseServiceHandle(service);
    }
};
using UniqueService = UniqueNullable<SC_HANDLE, CloseServiceHandleFn>;

DWORD QueryServiceProcess(SC_HANDLE service, SERVICE_STATUS_PROCESS* status);
// stopped service gives its win32 exit code, a service-specific one stays in the status
DWORD StartServiceAndWait(SC_HANDLE service, SERVICE_STATUS_PROCESS* status);

}
