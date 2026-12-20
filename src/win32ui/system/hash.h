// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "win32ui/handle_owner.h"

#include <windows.h>
#include <bcrypt.h>

#include <array>
#include <string_view>
#include <vector>

namespace win32ui
{

using Sha256Digest = std::array<unsigned char, 32>;

class Sha256Hash
{
  public:
    Sha256Hash() = default;
    Sha256Hash(const Sha256Hash&) = delete;
    Sha256Hash& operator=(const Sha256Hash&) = delete;

    DWORD Start();
    DWORD Update(std::string_view bytes);
    DWORD Finish(Sha256Digest* digest);

  private:
    static constexpr auto kClose = [](BCRYPT_ALG_HANDLE handle) { BCryptCloseAlgorithmProvider(handle, 0); };
    UniqueNative<BCRYPT_ALG_HANDLE, kClose> algorithm_;
    // vista needs caller supplied storage that outlives the hash handle
    std::vector<UCHAR> object_;
    UniqueNative<BCRYPT_HASH_HANDLE, BCryptDestroyHash> hash_;
};

DWORD Sha256(std::string_view bytes, Sha256Digest* digest);

} // namespace win32ui
