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
    void reset(value_type value = Traits::Invalid()) noexcept
    {
        if (Traits::Valid(value_))
        {
            Traits::Close(value_);
        }
        value_ = value;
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

// CreateEvent, CreateThread, OpenThread and OpenProcess fail with null, INVALID_HANDLE_VALUE is the process pseudo handle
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

struct RegistryKeyTraits
{
    using type = HKEY;
    static HKEY Invalid() noexcept
    {
        return nullptr;
    }
    static bool Valid(HKEY key) noexcept
    {
        return key != nullptr;
    }
    static void Close(HKEY key) noexcept
    {
        RegCloseKey(key);
    }
};

template <typename T>
struct GdiObjectTraits
{
    using type = T;
    static T Invalid() noexcept
    {
        return nullptr;
    }
    static bool Valid(T object) noexcept
    {
        return object != nullptr;
    }
    static void Close(T object) noexcept
    {
        DeleteObject(object);
    }
};

template <typename T>
struct LocalMemoryTraits
{
    using type = T;
    static T Invalid() noexcept
    {
        return nullptr;
    }
    static bool Valid(T memory) noexcept
    {
        return memory != nullptr;
    }
    static void Close(T memory) noexcept
    {
        LocalFree(memory);
    }
};

template <typename T>
struct CoTaskMemoryTraits
{
    using type = T;
    static T Invalid() noexcept
    {
        return nullptr;
    }
    static bool Valid(T memory) noexcept
    {
        return memory != nullptr;
    }
    static void Close(T memory) noexcept
    {
        CoTaskMemFree(memory);
    }
};

template <typename T>
struct ComTraits
{
    using type = T*;
    static T* Invalid() noexcept
    {
        return nullptr;
    }
    static bool Valid(T* object) noexcept
    {
        return object != nullptr;
    }
    static void Close(T* object) noexcept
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

using UniqueHandle = UniqueResource<KernelHandleTraits>;
using UniqueFile = UniqueResource<FileHandleTraits>;
using UniqueFind = UniqueResource<FindHandleTraits>;
using UniqueHKey = UniqueResource<RegistryKeyTraits>;

template <typename T>
using UniqueGdiObject = UniqueResource<GdiObjectTraits<T>>;

using UniqueFont = UniqueGdiObject<HFONT>;
using UniqueBrush = UniqueGdiObject<HBRUSH>;

template <typename T>
using UniqueLocal = UniqueResource<LocalMemoryTraits<T>>;

template <typename T>
using UniqueCoTask = UniqueResource<CoTaskMemoryTraits<T>>;

template <typename T>
using UniqueCom = UniqueResource<ComTraits<T>>;

template <typename T, typename Closer>
using UniqueNullable = UniqueResource<NullableTraits<T, Closer>>;

struct ImageListCloser
{
    void operator()(HIMAGELIST images) const noexcept
    {
        ImageList_Destroy(images);
    }
};
using UniqueImageList = UniqueNullable<HIMAGELIST, ImageListCloser>;

// call CoUninitialize only after successful CoInitializeEx, S_FALSE is success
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
