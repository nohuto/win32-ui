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

template <BOOL(WINAPI* Closer)(HANDLE), bool NullDefault>
struct HandleTraits
{
    using type = HANDLE;

    static HANDLE Invalid() noexcept
    {
        return NullDefault ? nullptr : INVALID_HANDLE_VALUE;
    }

    // invalid handle value also represents the current process
    static bool Valid(HANDLE handle) noexcept
    {
        return handle != nullptr && handle != INVALID_HANDLE_VALUE;
    }

    static void Close(HANDLE handle) noexcept
    {
        Closer(handle);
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

} // namespace detail

using KernelHandleTraits = detail::HandleTraits<CloseHandle, true>;
using FileHandleTraits = detail::HandleTraits<CloseHandle, false>;
using FindHandleTraits = detail::HandleTraits<FindClose, false>;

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

template <typename T, auto Close>
using UniqueNative = UniqueNullable<T, detail::NativeCloser<Close>>;

using UniqueHandle = UniqueResource<KernelHandleTraits>;
using UniqueFile = UniqueResource<FileHandleTraits>;
using UniqueFind = UniqueResource<FindHandleTraits>;
using UniqueHKey = UniqueNative<HKEY, RegCloseKey>;
using UniqueIcon = UniqueNative<HICON, DestroyIcon>;

template <typename T>
using UniqueGdiObject = UniqueNative<T, DeleteObject>;

using UniqueFont = UniqueGdiObject<HFONT>;
using UniqueBrush = UniqueGdiObject<HBRUSH>;

template <typename T>
using UniqueLocal = UniqueNative<T, LocalFree>;

template <typename T>
using UniqueCoTask = UniqueNative<T, CoTaskMemFree>;

template <typename T>
using UniqueCom = UniqueNullable<T*, detail::ComCloser>;

using UniqueImageList = UniqueNative<HIMAGELIST, ImageList_Destroy>;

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

// the window holds one pin, a send or callback can destroy the window and the last pin frees its state
template <typename State>
class StatePin
{
  public:
    explicit StatePin(State* state) noexcept
        : state_(state)
    {
        if (state_)
        {
            ++state_->pins;
        }
    }

    ~StatePin()
    {
        if (state_ && --state_->pins == 0)
        {
            delete state_;
        }
    }

    StatePin(const StatePin&) = delete;
    StatePin& operator=(const StatePin&) = delete;

  private:
    State* state_;
};

} // namespace win32ui
