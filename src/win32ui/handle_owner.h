// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <commctrl.h>
#include <objbase.h>

#include <utility>

namespace win32ui
{

template <typename Traits>
class UniqueResource
{
  public:
    using value_type = typename Traits::type;

    UniqueResource() noexcept = default;
    explicit UniqueResource(value_type value) noexcept
        : value_(value)
    {
    }
    ~UniqueResource()
    {
        reset();
    }
    UniqueResource(const UniqueResource&) = delete;
    UniqueResource& operator=(const UniqueResource&) = delete;
    UniqueResource(UniqueResource&& other) noexcept
        : value_(other.release())
    {
    }
    UniqueResource& operator=(UniqueResource&& other) noexcept
    {
        if (this != &other)
        {
            reset(other.release());
        }
        return *this;
    }

    value_type get() const noexcept
    {
        return value_;
    }
    value_type* put() noexcept
    {
        reset();
        return &value_;
    }
    value_type release() noexcept
    {
        return std::exchange(value_, Traits::Invalid());
    }
    // detached first, a closer can reenter this owner
    void reset(value_type value = Traits::Invalid()) noexcept
    {
        const value_type old = std::exchange(value_, value);
        if (Traits::Valid(old))
        {
            Traits::Close(old);
        }
    }
    explicit operator bool() const noexcept
    {
        return Traits::Valid(value_);
    }

  private:
    value_type value_ = Traits::Invalid();
};

namespace detail
{

template <BOOL(WINAPI* Closer)(HANDLE)>
struct HandleTraitsBase
{
    using type = HANDLE;
    static bool Valid(HANDLE handle) noexcept
    {
        return handle != nullptr && handle != INVALID_HANDLE_VALUE;
    }
    static void Close(HANDLE handle) noexcept
    {
        Closer(handle);
    }
};

}

// invalid handle value also represents the current process
struct KernelHandleTraits : detail::HandleTraitsBase<CloseHandle>
{
    static HANDLE Invalid() noexcept
    {
        return nullptr;
    }
};

struct FileHandleTraits : detail::HandleTraitsBase<CloseHandle>
{
    static HANDLE Invalid() noexcept
    {
        return INVALID_HANDLE_VALUE;
    }
};

struct FindHandleTraits : detail::HandleTraitsBase<FindClose>
{
    static HANDLE Invalid() noexcept
    {
        return INVALID_HANDLE_VALUE;
    }
};

template <auto Close>
struct NativeCloser
{
    template <typename T>
    void operator()(T value) const noexcept
    {
        Close(value);
    }
};

struct ComCloser
{
    template <typename T>
    void operator()(T* object) const noexcept
    {
        object->Release();
    }
};

template <typename T, typename Closer>
struct NullableTraits
{
    using type = T;
    static T Invalid() noexcept
    {
        return T{};
    }
    static bool Valid(T value) noexcept
    {
        return value != T{};
    }
    static void Close(T value) noexcept
    {
        Closer{}(value);
    }
};

template <typename T, typename Closer>
using UniqueNullable = UniqueResource<NullableTraits<T, Closer>>;

using UniqueHandle = UniqueResource<KernelHandleTraits>;
using UniqueFile = UniqueResource<FileHandleTraits>;
using UniqueFind = UniqueResource<FindHandleTraits>;
using UniqueHKey = UniqueNullable<HKEY, NativeCloser<RegCloseKey>>;

template <typename T>
using UniqueGdiObject = UniqueNullable<T, NativeCloser<DeleteObject>>;

using UniqueFont = UniqueGdiObject<HFONT>;
using UniqueBrush = UniqueGdiObject<HBRUSH>;

template <typename T>
using UniqueLocal = UniqueNullable<T, NativeCloser<LocalFree>>;

template <typename T>
using UniqueCoTask = UniqueNullable<T, NativeCloser<CoTaskMemFree>>;

template <typename T>
using UniqueCom = UniqueNullable<T*, ComCloser>;

using UniqueImageList = UniqueNullable<HIMAGELIST, NativeCloser<ImageList_Destroy>>;

// a repeated successful initialization also needs a matching uninitialize
class ComInit
{
  public:
    ComInit() noexcept
        : hr_(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))
    {
    }
    ~ComInit()
    {
        if (SUCCEEDED(hr_))
        {
            CoUninitialize();
        }
    }
    ComInit(const ComInit&) = delete;
    ComInit& operator=(const ComInit&) = delete;

    bool ok() const noexcept
    {
        return SUCCEEDED(hr_);
    }

  private:
    HRESULT hr_;
};

}
