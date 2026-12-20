// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "win32ui/system/hash.h"

#include "win32ui/system/error_text.h"

#include <bcrypt.h>

#include <algorithm>

namespace win32ui
{

DWORD Sha256Hash::Start()
{
    if (!algorithm_)
    {
        const NTSTATUS status = BCryptOpenAlgorithmProvider(algorithm_.put(), BCRYPT_SHA256_ALGORITHM, nullptr, 0);
        if (!BCRYPT_SUCCESS(status))
        {
            return Win32FromNtStatus(status);
        }
    }
    if (object_.empty())
    {
        DWORD size = 0;
        ULONG written = 0;
        const NTSTATUS status = BCryptGetProperty(algorithm_.get(), BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&size), sizeof(size), &written, 0);
        if (!BCRYPT_SUCCESS(status))
        {
            return Win32FromNtStatus(status);
        }
        object_.resize(size);
    }
    return Win32FromNtStatus(BCryptCreateHash(algorithm_.get(), hash_.put(), object_.data(), static_cast<ULONG>(object_.size()), nullptr, 0, 0));
}

DWORD Sha256Hash::Update(std::string_view bytes)
{
    // the input can exceed the 32 bit byte count
    while (!bytes.empty())
    {
        const ULONG count = static_cast<ULONG>(std::min<size_t>(bytes.size(), 0x40000000));
        const NTSTATUS status = BCryptHashData(hash_.get(), reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())), count, 0);
        if (!BCRYPT_SUCCESS(status))
        {
            return Win32FromNtStatus(status);
        }
        bytes.remove_prefix(count);
    }
    return ERROR_SUCCESS;
}

DWORD Sha256Hash::Finish(Sha256Digest* digest)
{
    return Win32FromNtStatus(BCryptFinishHash(hash_.get(), digest->data(), static_cast<ULONG>(digest->size()), 0));
}

DWORD Sha256(std::string_view bytes, Sha256Digest* digest)
{
    Sha256Hash hash;
    if (const DWORD error = hash.Start())
    {
        return error;
    }
    if (const DWORD error = hash.Update(bytes))
    {
        return error;
    }
    return hash.Finish(digest);
}

} // namespace win32ui
