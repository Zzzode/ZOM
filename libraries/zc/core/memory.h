// Copyright (c) 2013-2014 Sandstorm Development Group, Inc. and contributors
// Licensed under the MIT License:
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

#pragma once

#include <stdint.h>

#include "zc/core/common.h"

// ZC_DEBUG_MEMORY == 1 enables variety of checks designed to catch memory usage errors.
// ZC_DEBUG_MEMORY undefined or ZC_DEBUG_MEMORY == 0 disables all such checks.
#if !defined(ZC_DEBUG_MEMORY)
#define ZC_DEBUG_MEMORY 0
#endif

// ZC_WARN_REFCOUNTED_ATTACH == 1 enables deprecation warnings when using zc::Own<T>::attach() on
// refcounted objects.
#if !defined(ZC_WARN_REFCOUNTED_ATTACH)
#define ZC_WARN_REFCOUNTED_ATTACH 0
#endif

// ZC_ASSERT_PTR_COUNTERS == 1 keeps track of active Ptr<T> instances and asserts validity
// of their ownership.
// Matches ZC_DEBUG_MEMORY by default.
#if !defined(ZC_ASSERT_PTR_COUNTERS)
#define ZC_ASSERT_PTR_COUNTERS ZC_DEBUG_MEMORY
#endif  // ZC_ASSERT_PTR_COUNTERS

#if ZC_ASSERT_PTR_COUNTERS
#include <atomic>
#endif  // ZC_ASSERT_PTR_COUNTERS

ZC_BEGIN_HEADER

namespace zc {

// =======================================================================================
// MemoryResource -- Explicit object-owned allocation.

/// \brief Provide explicit object-owned size-and-alignment allocation.
///
/// The resource must outlive every region allocated from it. Calls on one resource must be
/// externally serialized.
class MemoryResource {
public:
  /// \brief Construct a resource backed by the process heap.
  MemoryResource() = default;
  virtual ~MemoryResource() noexcept = default;
  ZC_DISALLOW_COPY_AND_MOVE(MemoryResource);

  /// \brief Allocate one byte region with an explicit size and alignment.
  /// \param size Number of requested bytes. Zero is permitted.
  /// \param alignment Required power-of-two alignment.
  /// \return A non-null region owned by this resource until `deallocate()`.
  /// \throws zc::Exception if the size calculation overflows or alignment is invalid.
  void* allocate(size_t size, size_t alignment);

  /// \brief Return a byte region to the resource that allocated it.
  /// \param pointer Region returned by `allocate()`.
  /// \param size Exact size passed to `allocate()`.
  /// \param alignment Exact alignment passed to `allocate()`.
  /// \throws zc::Exception if the deallocation contract is invalid.
  void deallocate(void* pointer, size_t size, size_t alignment);

protected:
  /// \brief Implement allocation after public contract validation.
  virtual void* doAllocate(size_t size, size_t alignment);

  /// \brief Implement deallocation after public contract validation.
  virtual void doDeallocate(void* pointer, size_t size, size_t alignment);
};

/// \brief Count current and peak live requested bytes while delegating to an upstream resource.
class CountingMemoryResource final : public MemoryResource {
public:
  /// \brief Construct a counter that delegates every allocation to `upstream`.
  /// \param upstream Resource that must outlive this object and all delegated allocations.
  explicit CountingMemoryResource(MemoryResource& upstream);
  ~CountingMemoryResource() noexcept override = default;
  ZC_DISALLOW_COPY_AND_MOVE(CountingMemoryResource);

  /// \brief Return the number of requested bytes that remain live.
  /// \return Sum of sizes allocated but not yet deallocated.
  size_t currentAllocatedBytes() const;

  /// \brief Return the maximum number of simultaneously live requested bytes.
  /// \return High-water mark of `currentAllocatedBytes()`.
  size_t peakAllocatedBytes() const;

protected:
  void* doAllocate(size_t size, size_t alignment) override;
  void doDeallocate(void* pointer, size_t size, size_t alignment) override;

private:
  MemoryResource& upstream;
  size_t currentBytes = 0;
  size_t peakBytes = 0;
};

template <typename T>
inline constexpr bool _zc_internal_isPolymorphic(T*) {
  // If you get a compiler error here complaining that T is incomplete, it's because you are trying
  // to use zc::Own<T> with a type that has only been forward-declared. Since ZC doesn't know if
  // the type might be involved in inheritance (especially multiple inheritance), it doesn't know
  // how to correctly call the disposer to destroy the type, since the object's true memory address
  // may differ from the address used to point to a superclass.
  //
  // However, if you know for sure that T is NOT polymorphic (i.e. it doesn't have a vtable and
  // isn't involved in inheritance), then you can use ZC_DECLARE_NON_POLYMORPHIC(T) to declare this
  // to ZC without actually completing the type. Place this macro invocation either in the global
  // scope, or in the same namespace as T is defined.
  return __is_polymorphic(T);
}

#define ZC_DECLARE_NON_POLYMORPHIC(...) \
  inline constexpr bool _zc_internal_isPolymorphic(__VA_ARGS__*) { return false; }
// If you want to use zc::Own<T> for an incomplete type T that you know is not polymorphic, then
// write `ZC_DECLARE_NON_POLYMORPHIC(T)` either at the global scope or in the same namespace as
// T is declared.
//
// This also works for templates, e.g.:
//
//     template <typename X, typename Y>
//     struct MyType;
//     template <typename X, typename Y>
//     ZC_DECLARE_NON_POLYMORPHIC(MyType<X, Y>)

class AtomicRefcounted;
class Refcounted;

namespace _ {  // private

template <typename T, typename U>
concept DerivedFrom = requires(const T* t) { static_cast<const U*>(t); };
template <typename T>
concept IsRefcounted = DerivedFrom<T, Refcounted> || DerivedFrom<T, AtomicRefcounted>;

template <typename T>
struct RefOrVoid_ {
  typedef T& Type;
};
template <>
struct RefOrVoid_<void> {
  typedef void Type;
};
template <>
struct RefOrVoid_<const void> {
  typedef void Type;
};

template <typename T>
using RefOrVoid = typename RefOrVoid_<T>::Type;
// Evaluates to T&, unless T is `void`, in which case evaluates to `void`.
//
// This is a hack needed to avoid defining Own<void> as a totally separate class.

template <typename T>
void* castToVoid(T* ptr) {
  if constexpr (_zc_internal_isPolymorphic((T*)nullptr)) {
    return dynamic_cast<void*>(ptr);
  } else {
    return static_cast<void*>(ptr);
  }
}

template <typename T>
const void* castToConstVoid(T* ptr) {
  if constexpr (_zc_internal_isPolymorphic((T*)nullptr)) {
    const T* cptr = ptr;
    return dynamic_cast<const void*>(cptr);
  } else {
    const T* cptr = ptr;
    return static_cast<const void*>(cptr);
  }
}

ZC_NORETURN(void throwWrongDisposerError());

}  // namespace _

// =======================================================================================
// Disposer -- Implementation details.

class Disposer {
  // Abstract interface for a thing that "disposes" of objects, where "disposing" usually means
  // calling the destructor followed by freeing the underlying memory.  `Own<T>` encapsulates an
  // object pointer with corresponding Disposer.
  //
  // Few developers will ever touch this interface.  It is primarily useful for those implementing
  // custom memory allocators.

protected:
  // Do not declare a destructor, as doing so will force a global initializer for each HeapDisposer
  // instance.  Eww!

  virtual void disposeImpl(void* pointer) const = 0;
  // Disposes of the object, given a pointer to the beginning of the object.  If the object is
  // polymorphic, this pointer is determined by dynamic_cast<void*>().  For non-polymorphic types,
  // Own<T> does not allow any casting, so the pointer exactly matches the original one given to
  // Own<T>.

public:
  template <typename T>
  void dispose(T* object) const;
  // Helper wrapper around disposeImpl().
  //
  // If T is polymorphic, calls `disposeImpl(dynamic_cast<void*>(object))`, otherwise calls
  // `disposeImpl(implicitCast<void*>(object))`.
  //
  // Callers must not call dispose() on the same pointer twice, even if the first call throws
  // an exception.
};

template <typename T>
class DestructorOnlyDisposer : public Disposer {
  // A disposer that merely calls the type's destructor and nothing else.

public:
  static const DestructorOnlyDisposer instance;

  void disposeImpl(void* pointer) const override { reinterpret_cast<T*>(pointer)->~T(); }
};

template <typename T>
const DestructorOnlyDisposer<T> DestructorOnlyDisposer<T>::instance = DestructorOnlyDisposer<T>();

class NullDisposer : public Disposer {
  // A disposer that does nothing.

public:
  static const NullDisposer instance;

  void disposeImpl(void* pointer) const override {}
};

// =======================================================================================
// Ptr Counters

namespace _ {
#if ZC_ASSERT_PTR_COUNTERS

void atomicPtrCounterAssertionFailed(const char* const);

class AtomicPtrCounter {
  // AtomicPtrCounter uses atomic operations to keep track of active pointers.
  // Since no other memory location is observed, memory_order_relaxed is used.

public:
  inline void dec() {
    size_t prevCount = count.fetch_sub(1, std::memory_order_relaxed);
    if (ZC_UNLIKELY(prevCount == 0)) { atomicPtrCounterAssertionFailed("unbalanced inc/dec"); }
  }

  inline void inc() { count.fetch_add(1, std::memory_order_relaxed); }

  inline void assertEmpty() {
    size_t c = count.load(std::memory_order_relaxed);
    if (ZC_UNLIKELY(c != 0)) { atomicPtrCounterAssertionFailed("active pointers exist"); }
  }

private:
  std::atomic<size_t> count = 0;
};

using PtrCounter = AtomicPtrCounter;
// Default counter type to use

#endif  // ZC_ASSERT_PTR_COUNTERS
}  // namespace _

// =======================================================================================
// Own<T> -- An owned pointer.

template <typename T, typename StaticDisposer = decltype(nullptr)>
class Own;

template <typename T>
class Own<T, decltype(nullptr)> {
  // A transferrable title to a T.  When an Own<T> goes out of scope, the object's Disposer is
  // called to dispose of it.  An Own<T> can be efficiently passed by move, without relocating the
  // underlying object; this transfers ownership.
  //
  // This is much like std::unique_ptr, except:
  // - You cannot release().  An owned object is not necessarily allocated with new (see next
  //   point), so it would be hard to use release() correctly.
  // - The deleter is made polymorphic by virtual call rather than by template.  This is much
  //   more powerful -- it allows the use of custom allocators, freelists, etc.  This could
  //   _almost_ be accomplished with unique_ptr by forcing everyone to use something like
  //   std::unique_ptr<T, zc::Deleter>, except that things get hairy in the presence of multiple
  //   inheritance and upcasting, and anyway if you force everyone to use a custom deleter
  //   then you've lost any benefit to interoperating with the "standard" unique_ptr.

public:
  ZC_DISALLOW_COPY(Own);
  inline Own() : disposer(nullptr), ptr(nullptr) {}
  inline Own(Own&& other) noexcept : disposer(other.disposer), ptr(other.ptr) {
    other.ptr = nullptr;
  }
  inline Own(Own<RemoveConstOrDisable<T>>&& other) noexcept
      : disposer(other.disposer), ptr(other.ptr) {
    other.ptr = nullptr;
  }
  template <typename U, typename = EnableIf<canConvert<U*, T*>()>>
  inline Own(Own<U>&& other) noexcept : disposer(other.disposer), ptr(cast(other.ptr)) {
    other.ptr = nullptr;
  }
  template <typename U, typename StaticDisposer, typename = EnableIf<canConvert<U*, T*>()>>
  inline Own(Own<U, StaticDisposer>&& other) noexcept;
  // Convert statically-disposed Own to dynamically-disposed Own.
  inline Own(T* ptr, const Disposer& disposer) noexcept : disposer(&disposer), ptr(ptr) {}

  ~Own() noexcept(false) { dispose(); }

  inline Own& operator=(Own&& other) {
    // Move-assignnment operator.

    // Careful, this might own `other`.  Therefore we have to transfer the pointers first, then
    // dispose.
    const Disposer* disposerCopy = disposer;
    T* ptrCopy = ptr;
    disposer = other.disposer;
    ptr = other.ptr;
    other.ptr = nullptr;
    if (ptrCopy != nullptr) { disposerCopy->dispose(const_cast<RemoveConst<T>*>(ptrCopy)); }
    return *this;
  }

  inline Own& operator=(decltype(nullptr)) {
    dispose();
    return *this;
  }

  template <typename... Attachments>
    requires(!::zc::_::IsRefcounted<T>)
  Own<T> attach(Attachments&&... attachments) ZC_WARN_UNUSED_RESULT;
  // Returns an Own<T> which points to the same object but which also ensures that all values
  // passed to `attachments` remain alive until after this object is destroyed. Normally
  // `attachments` are other Own<?>s pointing to objects that this one depends on.
  //
  // Note that attachments will eventually be destroyed in the order they are listed. Hence,
  // foo.attach(bar, baz) is equivalent to (but more efficient than) foo.attach(bar).attach(baz).

  template <typename... Attachments>
    requires(::zc::_::IsRefcounted<T>)
#if ZC_WARN_REFCOUNTED_ATTACH
  ZC_DEPRECATED(
      "using attach() with refcounted objects can be a bug; if intentional, use "
      "attachToThisReference()")
#endif
  Own<T> attach(Attachments&&... attachments) ZC_WARN_UNUSED_RESULT;

  template <typename... Attachments>
    requires(::zc::_::IsRefcounted<T>)
  Own<T> attachToThisReference(Attachments&&... attachments) ZC_WARN_UNUSED_RESULT;
  // Like attach(), but only for objects deriving from zc::Refcounted or zc::AtomicRefcounted.
  // attach() is commonly used to keep dependencies alive for a T value, but this is only reliable
  // if T has a single zc::Own<T>. Refcounted objects can have multiple zc::Own<T>s, so using
  // attach() for their dependencies is a potential source of memory errors.
  //
  // When an attachment only needs to live as long as a single reference to a refcounted
  // object, attachToThisReference() can be called to explicitly opt into this behavior.

  template <typename U>
  Own<U> downcast() {
    // Downcast the pointer to Own<U>, destroying the original pointer.  If this pointer does not
    // actually point at an instance of U, the results are undefined (throws an exception in debug
    // mode if RTTI is enabled, otherwise you're on your own).

    Own<U> result;
    if (ptr != nullptr) {
      result.ptr = &zc::downcast<U>(*ptr);
      result.disposer = disposer;
      ptr = nullptr;
    }
    return result;
  }

#define NULLCHECK ZC_IREQUIRE(ptr != nullptr, "null Own<> dereference")
  inline T* operator->() {
    NULLCHECK;
    return ptr;
  }
  inline const T* operator->() const {
    NULLCHECK;
    return ptr;
  }
  inline _::RefOrVoid<T> operator*() {
    NULLCHECK;
    return *ptr;
  }
  inline _::RefOrVoid<const T> operator*() const {
    NULLCHECK;
    return *ptr;
  }
#undef NULLCHECK
  inline T* get() { return ptr; }
  inline const T* get() const { return ptr; }
  inline operator T*() { return ptr; }
  inline operator const T*() const { return ptr; }

  // Surrenders ownership of the underlying object to the caller. The caller must pass in the
  // correct disposer to prove that they know how the object is meant to be disposed of.
  inline T* disown(const Disposer* d) {
    if (d != disposer) _::throwWrongDisposerError();
    T* ptrCopy = ptr;
    ptr = nullptr;
    return ptrCopy;
  }

private:
  const Disposer* disposer;  // Only valid if ptr != nullptr.
  T* ptr;

  inline explicit Own(decltype(nullptr)) : disposer(nullptr), ptr(nullptr) {}

  inline bool operator==(decltype(nullptr)) { return ptr == nullptr; }
  // Only called by Maybe<Own<T>>.

  inline void dispose() {
    // Make sure that if an exception is thrown, we are left with a null ptr, so we won't possibly
    // dispose again.
    T* ptrCopy = ptr;
    if (ptrCopy != nullptr) {
      ptr = nullptr;
      disposer->dispose(const_cast<RemoveConst<T>*>(ptrCopy));
    }
  }

  template <typename U>
  static inline T* cast(U* ptr) {
    static_assert(_zc_internal_isPolymorphic((T*)nullptr),
                  "Casting owned pointers requires that the target type is polymorphic.");
    return ptr;
  }

  template <typename... Attachments>
  Own<T> attachImpl(Attachments&&... attachments) ZC_WARN_UNUSED_RESULT;

  template <typename, typename>
  friend class Own;
  friend class Maybe<Own<T>>;
};

template <>
template <typename U>
inline void* Own<void>::cast(U* ptr) {
  return _::castToVoid(ptr);
}

template <>
template <typename U>
inline const void* Own<const void>::cast(U* ptr) {
  return _::castToConstVoid(ptr);
}

template <typename T, typename StaticDisposer>
class Own {
  // If a `StaticDisposer` is specified (which is not the norm), then the object will be deleted
  // by calling StaticDisposer::dispose(pointer). The pointer passed to `dispose()` could be a
  // superclass of `T`, if the pointer has been upcast.
  //
  // This type can be useful for micro-optimization, if you've found that you are doing excessive
  // heap allocations to the point where the virtual call on destruction is costing non-negligible
  // resources. You should avoid this unless you have a specific need, because it precludes a lot
  // of power.

public:
  ZC_DISALLOW_COPY(Own);
  inline Own() : ptr(nullptr) {}
  inline Own(Own&& other) noexcept : ptr(other.ptr) { other.ptr = nullptr; }
  inline Own(Own<RemoveConstOrDisable<T>, StaticDisposer>&& other) noexcept : ptr(other.ptr) {
    other.ptr = nullptr;
  }
  template <typename U, typename = EnableIf<canConvert<U*, T*>()>>
  inline Own(Own<U, StaticDisposer>&& other) noexcept : ptr(cast(other.ptr)) {
    other.ptr = nullptr;
  }
  inline explicit Own(T* ptr) noexcept : ptr(ptr) {}

  ~Own() noexcept(false) { dispose(); }

  inline Own& operator=(Own&& other) {
    // Move-assignnment operator.

    // Careful, this might own `other`.  Therefore we have to transfer the pointers first, then
    // dispose.
    T* ptrCopy = ptr;
    ptr = other.ptr;
    other.ptr = nullptr;
    if (ptrCopy != nullptr) { StaticDisposer::dispose(ptrCopy); }
    return *this;
  }

  inline Own& operator=(decltype(nullptr)) {
    dispose();
    return *this;
  }

  template <typename U>
  Own<U, StaticDisposer> downcast() {
    // Downcast the pointer to Own<U>, destroying the original pointer.  If this pointer does not
    // actually point at an instance of U, the results are undefined (throws an exception in debug
    // mode if RTTI is enabled, otherwise you're on your own).

    Own<U, StaticDisposer> result;
    if (ptr != nullptr) {
      result.ptr = &zc::downcast<U>(*ptr);
      ptr = nullptr;
    }
    return result;
  }

#define NULLCHECK ZC_IREQUIRE(ptr != nullptr, "null Own<> dereference")
  inline T* operator->() {
    NULLCHECK;
    return ptr;
  }
  inline const T* operator->() const {
    NULLCHECK;
    return ptr;
  }
  inline _::RefOrVoid<T> operator*() {
    NULLCHECK;
    return *ptr;
  }
  inline _::RefOrVoid<const T> operator*() const {
    NULLCHECK;
    return *ptr;
  }
#undef NULLCHECK
  inline T* get() { return ptr; }
  inline const T* get() const { return ptr; }
  inline operator T*() { return ptr; }
  inline operator const T*() const { return ptr; }

  // Surrenders ownership of the underlying object to the caller. The caller must pass in the
  // correct disposer to prove that they know how the object is meant to be disposed of.
  template <typename SD>
  inline T* disown() {
    static_assert(zc::isSameType<StaticDisposer, SD>(),
                  "disposer must be the same as Own's disposer");
    T* ptrCopy = ptr;
    ptr = nullptr;
    return ptrCopy;
  }

private:
  T* ptr;

  inline explicit Own(decltype(nullptr)) : ptr(nullptr) {}

  inline bool operator==(decltype(nullptr)) { return ptr == nullptr; }
  // Only called by Maybe<Own<T>>.

  inline void dispose() {
    // Make sure that if an exception is thrown, we are left with a null ptr, so we won't possibly
    // dispose again.
    T* ptrCopy = ptr;
    if (ptrCopy != nullptr) {
      ptr = nullptr;
      StaticDisposer::dispose(ptrCopy);
    }
  }

  template <typename U>
  static inline T* cast(U* ptr) {
    return ptr;
  }

  template <typename, typename>
  friend class Own;
  friend class Maybe<Own<T, StaticDisposer>>;
};

namespace _ {  // private

template <typename T, typename D>
class OwnOwn {
public:
  inline OwnOwn(Own<T, D>&& value) noexcept : value(zc::mv(value)) {}

  inline Own<T, D>& operator*() & { return value; }
  inline const Own<T, D>& operator*() const& { return value; }
  inline Own<T, D>&& operator*() && { return zc::mv(value); }
  inline const Own<T, D>&& operator*() const&& { return zc::mv(value); }
  inline Own<T, D>* operator->() { return &value; }
  inline const Own<T, D>* operator->() const { return &value; }
  inline operator Own<T, D>*() { return value ? &value : nullptr; }
  inline operator const Own<T, D>*() const { return value ? &value : nullptr; }

private:
  Own<T, D> value;
};

template <typename T, typename D>
OwnOwn<T, D> readMaybe(Maybe<Own<T, D>>&& maybe) {
  return OwnOwn<T, D>(zc::mv(maybe.ptr));
}
template <typename T, typename D>
Own<T, D>* readMaybe(Maybe<Own<T, D>>& maybe) {
  return maybe.ptr ? &maybe.ptr : nullptr;
}
template <typename T, typename D>
const Own<T, D>* readMaybe(const Maybe<Own<T, D>>& maybe) {
  return maybe.ptr ? &maybe.ptr : nullptr;
}

}  // namespace _

template <typename T, typename D>
class Maybe<Own<T, D>> {
public:
  inline Maybe() : ptr(nullptr) {}
  inline Maybe(Own<T, D>&& t) noexcept : ptr(zc::mv(t)) {}
  inline Maybe(Maybe&& other) noexcept : ptr(zc::mv(other.ptr)) {}

  template <typename U>
  inline Maybe(Maybe<Own<U, D>>&& other) : ptr(mv(other.ptr)) {}
  template <typename U>
  inline Maybe(Own<U, D>&& other) : ptr(mv(other)) {}

  ZC_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR_ATTR
  inline Maybe(decltype(nullptr)) noexcept : ptr(nullptr) {}

  inline Maybe(zc::None) noexcept : ptr(nullptr) {}

  inline Own<T, D>& emplace(Own<T, D> value) {
    // Assign the Maybe to the given value and return the content. This avoids the need to do a
    // ZC_ASSERT_NONNULL() immediately after setting the Maybe just to read it back again.
    ptr = zc::mv(value);
    return ptr;
  }

  template <typename U = T>
  inline operator NoInfer<Maybe<U&>>() {
    return ptr.get();
  }
  template <typename U = T>
  inline operator NoInfer<Maybe<const U&>>() const {
    return ptr.get();
  }
  // Implicit conversion to `Maybe<U&>`. The weird templating is to make sure that
  // `Maybe<Own<void>>` can be instantiated with the compiler complaining about forming references
  // to void -- the use of templates here will cause SFINAE to kick in and hide these, whereas if
  // they are not templates then SFINAE isn't applied and so they are considered errors.

  inline Maybe& operator=(Maybe&& other) {
    ptr = zc::mv(other.ptr);
    return *this;
  }

  ZC_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR_ATTR
  inline bool operator==(decltype(nullptr)) const { return ptr == nullptr; }

  inline bool operator==(zc::None) const { return ptr == nullptr; }

  Own<T, D>& orDefault(Own<T, D>& defaultValue) {
    if (ptr == nullptr) {
      return defaultValue;
    } else {
      return ptr;
    }
  }
  const Own<T, D>& orDefault(const Own<T, D>& defaultValue) const {
    if (ptr == nullptr) {
      return defaultValue;
    } else {
      return ptr;
    }
  }

  template <typename F,
            typename Result = decltype(instance<bool>() ? instance<Own<T, D>>() : instance<F>()())>
  Result orDefault(F&& lazyDefaultValue) && {
    if (ptr == nullptr) {
      return lazyDefaultValue();
    } else {
      return zc::mv(ptr);
    }
  }

  template <typename Func>
  auto map(Func&& f) & -> Maybe<decltype(f(instance<Own<T, D>&>()))> {
    if (ptr == nullptr) {
      return zc::none;
    } else {
      return f(ptr);
    }
  }

  template <typename Func>
  auto map(Func&& f) const& -> Maybe<decltype(f(instance<const Own<T, D>&>()))> {
    if (ptr == nullptr) {
      return zc::none;
    } else {
      return f(ptr);
    }
  }

  template <typename Func>
  auto map(Func&& f) && -> Maybe<decltype(f(instance<Own<T, D>&&>()))> {
    if (ptr == nullptr) {
      return zc::none;
    } else {
      return f(zc::mv(ptr));
    }
  }

  template <typename Func>
  auto map(Func&& f) const&& -> Maybe<decltype(f(instance<const Own<T, D>&&>()))> {
    if (ptr == nullptr) {
      return zc::none;
    } else {
      return f(zc::mv(ptr));
    }
  }

private:
  Own<T, D> ptr;

  template <typename U>
  friend class Maybe;
  template <typename U, typename D2>
  friend _::OwnOwn<U, D2> _::readMaybe(Maybe<Own<U, D2>>&& maybe);
  template <typename U, typename D2>
  friend Own<U, D2>* _::readMaybe(Maybe<Own<U, D2>>& maybe);
  template <typename U, typename D2>
  friend const Own<U, D2>* _::readMaybe(const Maybe<Own<U, D2>>& maybe);
};

namespace _ {  // private

template <typename T>
class HeapDisposer final : public Disposer {
public:
  virtual void disposeImpl(void* pointer) const override { delete reinterpret_cast<T*>(pointer); }

  static const HeapDisposer instance;
};

#if _MSC_VER && _MSC_VER < 1920 && !defined(__clang__)
template <typename T>
__declspec(selectany) const HeapDisposer<T> HeapDisposer<T>::instance = HeapDisposer<T>();
// On MSVC 2017 we suddenly started seeing a linker error on one specific specialization of
// `HeapDisposer::instance` when seemingly-unrelated code was modified. Explicitly specifying
// `__declspec(selectany)` seems to fix it. But why? Shouldn't template members have `selectany`
// behavior by default? We don't know. It works and we're moving on.
#else
template <typename T>
const HeapDisposer<T> HeapDisposer<T>::instance = HeapDisposer<T>();
#endif

template <typename T, void (*F)(T*)>
class CustomDisposer : public Disposer {
public:
  void disposeImpl(void* pointer) const override { (*F)(reinterpret_cast<T*>(pointer)); }
};

template <typename T, void (*F)(T*)>
static constexpr CustomDisposer<T, F> CUSTOM_DISPOSER_INSTANCE{};

}  // namespace _

namespace _ {  // private

inline size_t checkedAllocationAdd(size_t left, size_t right) {
  if (ZC_UNLIKELY(right > static_cast<size_t>(zc::maxValue) - left)) {
    inlineRequireFailure(__FILE__, __LINE__, "allocation size fits in size_t",
                         "\"memory allocation size overflow\"", "memory allocation size overflow");
  }
  return left + right;
}

inline uintptr_t alignAllocationAddress(uintptr_t address, size_t alignment) {
  return (address + alignment - 1) & ~(static_cast<uintptr_t>(alignment) - 1);
}

template <typename T>
class ResourceHeapDisposer final : public Disposer {
public:
  ResourceHeapDisposer(MemoryResource& resource, size_t allocationSize, size_t allocationAlignment)
      : resource(resource),
        allocationSize(allocationSize),
        allocationAlignment(allocationAlignment) {}

  void disposeImpl(void* pointer) const override {
    auto* block = *(reinterpret_cast<ResourceHeapDisposer**>(pointer) - 1);
    try {
      zc::dtor(*reinterpret_cast<T*>(pointer));
    } catch (...) {
      release(block);
      throw;
    }
    release(block);
  }

private:
  MemoryResource& resource;
  size_t allocationSize;
  size_t allocationAlignment;

  static void release(ResourceHeapDisposer* block) {
    MemoryResource& resource = block->resource;
    size_t allocationSize = block->allocationSize;
    size_t allocationAlignment = block->allocationAlignment;
    zc::dtor(*block);
    resource.deallocate(block, allocationSize, allocationAlignment);
  }
};

}  // namespace _

template <typename T, typename... Params>
Own<T> heap(Params&&... params) {
  // heap<T>(...) allocates a T on the heap, forwarding the parameters to its constructor.  The
  // exact heap implementation is unspecified -- for now it is operator new, but you should not
  // assume this.  (Since we know the object size at delete time, we could actually implement an
  // allocator that is more efficient than operator new.)

  return Own<T>(new T(zc::fwd<Params>(params)...), _::HeapDisposer<T>::instance);
}

/// \brief Construct an object in storage owned by an explicit memory resource.
/// \param resource Resource that must outlive the returned owner.
/// \param params Constructor arguments forwarded to `T`.
/// \return Exclusive ownership whose disposer returns storage to `resource`.
template <typename T, typename... Params>
Own<T> resourceHeap(MemoryResource& resource, Params&&... params) {
  // Store the disposer with the object so ownership moves preserve resource identity.
  using Block = _::ResourceHeapDisposer<T>;
  constexpr size_t alignment = zc::max(alignof(Block), zc::max(alignof(Block*), alignof(T)));
  size_t allocationSize = _::checkedAllocationAdd(sizeof(Block), sizeof(Block*));
  allocationSize = _::checkedAllocationAdd(allocationSize, alignment - 1);
  allocationSize = _::checkedAllocationAdd(allocationSize, sizeof(T));

  void* allocation = resource.allocate(allocationSize, alignment);
  auto* block = reinterpret_cast<Block*>(allocation);
  zc::ctor(*block, resource, allocationSize, alignment);
  uintptr_t objectAddress = _::alignAllocationAddress(
      reinterpret_cast<uintptr_t>(allocation) + sizeof(Block) + sizeof(Block*), alignment);
  auto* object = reinterpret_cast<T*>(objectAddress);
  *(reinterpret_cast<Block**>(object) - 1) = block;

  try {
    zc::ctor(*object, zc::fwd<Params>(params)...);
  } catch (...) {
    zc::dtor(*block);
    resource.deallocate(allocation, allocationSize, alignment);
    throw;
  }
  return Own<T>(object, *block);
}

template <typename T>
Own<Decay<T>> heap(T&& orig) {
  // Allocate a copy (or move) of the argument on the heap.
  //
  // The purpose of this overload is to allow you to omit the template parameter as there is only
  // one argument and the purpose is to copy it.

  typedef Decay<T> T2;
  return Own<T2>(new T2(zc::fwd<T>(orig)), _::HeapDisposer<T2>::instance);
}

template <auto F, typename T>
Own<T> disposeWith(T* ptr) {
  // Associate a pre-allocated raw pointer with a corresponding disposal function.
  // The first template parameter should be a function pointer e.g. disposeWith<freeInt>(new
  // int(0)).

  return Own<T>(ptr, _::CUSTOM_DISPOSER_INSTANCE<T, F>);
}

template <typename T, typename... Attachments>
Own<Decay<T>> attachVal(T&& value, Attachments&&... attachments);
// Returns an Own<T> that takes ownership of `value` and `attachments`, and points to `value`.
//
// This is equivalent to heap(value).attach(attachments), but only does one allocation rather than
// two.

template <typename T, typename... Attachments>
Own<T> attachRef(T& value, Attachments&&... attachments);
// Like attach() but `value` is not moved; the resulting Own<T> points to its existing location.
// This is preferred if `value` is already owned by one of `attachments`.
//
// This is equivalent to Own<T>(&value, zc::NullDisposer::instance).attach(attachments), but
// is easier to write and allocates slightly less memory.

// =======================================================================================
// SpaceFor<T> -- assists in manual allocation

template <typename T>
class SpaceFor {
  // A class which has the same size and alignment as T but does not call its constructor or
  // destructor automatically.  Instead, call construct() to construct a T in the space, which
  // returns an Own<T> which will take care of calling T's destructor later.

public:
  inline SpaceFor() {}
  inline ~SpaceFor() {}

  template <typename... Params>
  Own<T> construct(Params&&... params) {
    ctor(value, zc::fwd<Params>(params)...);
    return Own<T>(&value, DestructorOnlyDisposer<T>::instance);
  }

private:
  union {
    T value;
  };
};

// =======================================================================================
// Pin<T>

template <typename T>
class Ptr;

template <typename T>
class Pin {
  // Pin<T> is a smart, in-place storage for T.
  //
  // Pin<T> should be created on the stack or used as a data member. It should not be
  // allocated on the heap.
  // Pin<T> is integrated with Ptr<T>, and is legal to move/destroy only when there are no active
  // pointers.
  // When ZC_ASSERT_PTR_COUNTERS is defined, pointers are tracked and validity of these
  // operations are asserted.
  // Zero-overhead replacement for T if ZC_ASSERT_PTR_COUNTERS is not defined.

public:
  template <typename... Params>
  inline Pin(Params&&... params) : t(zc::fwd<Params>(params)...) {}
  // Create new Pin<T> using corresponding T constructor.

  inline Pin(Pin<T>&& other) : t(zc::mv(other.t)) {
    // Move T's ownership.
    // Undefined behavior when live pointers exist, asserted when ZC_ASSERT_PTR_COUNTERS is defined.
#if ZC_ASSERT_PTR_COUNTERS
    other.ptrCounter.assertEmpty();
#endif
  }

  inline ~Pin() {
    // Destroy a Pin with underlying object.
    // Undefined behavior when live pointers exist, asserted when ZC_ASSERT_PTR_COUNTERS is defined.
#if ZC_ASSERT_PTR_COUNTERS
    ptrCounter.assertEmpty();
#endif
  }

  inline T* operator->() { return get(); }
  inline const T* operator->() const { return get(); }

  inline operator Ptr<T>() { return Ptr<T>(this); }
  // Pin<T> can be implicitly converted to Ptr<T> to obtain new pointers.

  inline Ptr<T> asPtr() { return Ptr<T>(this); }
  // Explicit convenience method to create new pointers.

  template <typename U, typename = EnableIf<canConvert<T*, U*>()>>
  inline operator Ptr<U>() {
    return Ptr<U>(this);
  }
  // Pin<T> can be implicitly converted to pointers of compatible types.

  template <typename U, typename = EnableIf<canConvert<T*, U*>()>>
  inline Ptr<U> asPtr() {
    return Ptr<U>(this);
  }
  // Explicit convenience method to create new pointers of compatible types.

  void* operator new(size_t count) = delete;
  void* operator new[](size_t count) = delete;
  // Pin<T> can't be heap allocated, only local or data field usage is ok.

private:
  ZC_DISALLOW_COPY(Pin);

  inline Pin(T&& t) : t(zc::mv(t)) {}

  T t;
#if ZC_ASSERT_PTR_COUNTERS
  _::PtrCounter ptrCounter;
#endif

  inline T* get() { return &t; }
  inline const T* get() const { return &t; }

  template <typename>
  friend class Ptr;
};

// =======================================================================================
// Ptr<T>

template <typename T>
class Ptr {
  // Ptr<T> is a smart alternative to T&.
  //
  // When used together with Pin<T> it keeps track of active pointers.
  // Asserts lifetime constraints when ZC_ASSERT_PTR_COUNTERS is defined.
  // Zero-overhead alternative for T& if ZC_ASSERT_PTR_COUNTERS is not defined.

public:
  inline ~Ptr() {
    if (ptr == nullptr) {
      // the value was moved out
      return;
    }
#if ZC_ASSERT_PTR_COUNTERS
    counter->dec();
#endif
  }

#if ZC_ASSERT_PTR_COUNTERS
  Ptr(Ptr&& other) : ptr(other.ptr), counter(other.counter) { other.ptr = nullptr; }
#else
  Ptr(Ptr&& other) : ptr(other.ptr) { other.ptr = nullptr; }
#endif

#if ZC_ASSERT_PTR_COUNTERS
  template <typename U, typename = EnableIf<canConvert<U*, T*>()>>
  Ptr(Ptr<U>&& other) : ptr(other.ptr), counter(other.counter) {
    other.ptr = nullptr;
  }
#else
  template <typename U, typename = EnableIf<canConvert<U*, T*>()>>
  Ptr(Ptr<U>&& other) : ptr(other.ptr) {
    other.ptr = nullptr;
  }
#endif

// Ptr<T> can be freely copied.
#if ZC_ASSERT_PTR_COUNTERS
  Ptr(const Ptr& other) : ptr(other.ptr), counter(other.counter) { counter->inc(); }
#else
  Ptr(const Ptr& other) : ptr(other.ptr) {}
#endif

  inline void operator=(decltype(nullptr)) {
    if (ptr != nullptr) {
#if ZC_ASSERT_PTR_COUNTERS
      counter->dec();
      counter = nullptr;
#endif
      ptr = nullptr;
    }
  }

  inline T* operator->() { return get(); }
  inline const T* operator->() const { return get(); }

  inline bool operator==(const Pin<T>& other) const { return get() == other.get(); }
  inline bool operator==(const Ptr<T>& other) const { return get() == other.get(); }
  inline bool operator==(const T* const other) const { return get() == other; }

  template <typename U>
  inline bool operator==(const Pin<U>& other) const {
    return get() == other.get();
  }

  template <typename U>
  inline bool operator==(const Ptr<U>& other) const {
    return get() == other.get();
  }

  inline T& asRef() { return *get(); }
  // Obtain a `T&` reference.
  // This is an unsafe operation and should be avoided unless absolutely necessary.
  // It is undefined behavior to use the reference after the object managed by this Ptr<T>
  // ceased to exist.

private:
#if ZC_ASSERT_PTR_COUNTERS
  inline Ptr(Pin<T>* pin) : ptr(pin->get()), counter(&pin->ptrCounter) { counter->inc(); }
#else
  inline Ptr(Pin<T>* pin) : ptr(pin->get()) {}
#endif

#if ZC_ASSERT_PTR_COUNTERS
  template <typename U, typename = EnableIf<canConvert<U*, T*>()>>
  inline Ptr(Pin<U>* pin) : ptr(pin->get()), counter(&pin->ptrCounter) {
    counter->inc();
  }
#else
  template <typename U, typename = EnableIf<canConvert<U*, T*>()>>
  inline Ptr(Pin<U>* pin) : ptr(pin->get()) {}
#endif

  T* ptr;
#if ZC_ASSERT_PTR_COUNTERS
  _::PtrCounter* counter;
#endif

  inline T* get() { return ptr; }
  inline const T* get() const { return ptr; }

  template <typename>
  friend class Ptr;
  template <typename>
  friend class Pin;
};

// =======================================================================================
// Inline implementation details

template <typename T>
void Disposer::dispose(T* object) const {
  if constexpr (_zc_internal_isPolymorphic((T*)nullptr)) {
    // Note that dynamic_cast<void*> does not require RTTI to be enabled, because the offset to
    // the top of the object is in the vtable -- as it obviously needs to be to correctly implement
    // operator delete.
    disposeImpl(dynamic_cast<void*>(object));
  } else {
    disposeImpl(static_cast<void*>(object));
  }
}

namespace _ {  // private

template <typename... T>
struct OwnedBundle;

template <>
struct OwnedBundle<> {};

template <typename First, typename... Rest>
struct OwnedBundle<First, Rest...> : public OwnedBundle<Rest...> {
  OwnedBundle(First&& first, Rest&&... rest)
      : OwnedBundle<Rest...>(zc::fwd<Rest>(rest)...), first(zc::fwd<First>(first)) {}

  // Note that it's intentional that `first` is destroyed before `rest`. This way, doing
  // ptr.attach(foo, bar, baz) is equivalent to ptr.attach(foo).attach(bar).attach(baz) in terms
  // of destruction order (although the former does fewer allocations).
  Decay<First> first;
};

template <typename... T>
struct DisposableOwnedBundle final : public Disposer, public OwnedBundle<T...> {
  DisposableOwnedBundle(T&&... values) : OwnedBundle<T...>(zc::fwd<T>(values)...) {}
  void disposeImpl(void* pointer) const override { delete this; }
};

template <typename T, typename StaticDisposer>
class StaticDisposerAdapter final : public Disposer {
  // Adapts a static disposer to be called dynamically.
public:
  virtual void disposeImpl(void* pointer) const override {
    StaticDisposer::dispose(reinterpret_cast<T*>(pointer));
  }

  static const StaticDisposerAdapter instance;
};

template <typename T, typename D>
const StaticDisposerAdapter<T, D> StaticDisposerAdapter<T, D>::instance =
    StaticDisposerAdapter<T, D>();

}  // namespace _

template <typename T>
template <typename... Attachments>
  requires(!::zc::_::IsRefcounted<T>)
Own<T> Own<T>::attach(Attachments&&... attachments) {
  return attachImpl(zc::fwd<Attachments>(attachments)...);
}

template <typename T>
template <typename... Attachments>
  requires(::zc::_::IsRefcounted<T>)
Own<T> Own<T>::attach(Attachments&&... attachments) {
  // TODO(someday): statically assert against IsRefcounted().
  return attachImpl(zc::fwd<Attachments>(attachments)...);
}

template <typename T>
template <typename... Attachments>
  requires(::zc::_::IsRefcounted<T>)
Own<T> Own<T>::attachToThisReference(Attachments&&... attachments) {
  return attachImpl(zc::fwd<Attachments>(attachments)...);
}

template <typename T>
template <typename... Attachments>
Own<T> Own<T>::attachImpl(Attachments&&... attachments) {
  T* ptrCopy = ptr;

  ZC_IREQUIRE(ptrCopy != nullptr, "cannot attach to null pointer");

  // HACK: If someone accidentally calls .attach() on a null pointer in opt mode, try our best to
  //   accomplish reasonable behavior: We turn the pointer non-null but still invalid, so that the
  //   disposer will still be called when the pointer goes out of scope.
  if (ptrCopy == nullptr) ptrCopy = reinterpret_cast<T*>(1);

  auto bundle = new _::DisposableOwnedBundle<Own<T>, Attachments...>(
      zc::mv(*this), zc::fwd<Attachments>(attachments)...);
  return Own<T>(ptrCopy, *bundle);
}

template <typename T, typename... Attachments>
Own<T> attachRef(T& value, Attachments&&... attachments) {
  // TODO(someday): maybe also assert against T deriving from zc::Refcounted here?
  auto bundle = new _::DisposableOwnedBundle<Attachments...>(zc::fwd<Attachments>(attachments)...);
  return Own<T>(&value, *bundle);
}

template <typename T, typename... Attachments>
Own<Decay<T>> attachVal(T&& value, Attachments&&... attachments) {
  // TODO(someday): maybe also assert against T deriving from zc::Refcounted here?
  auto bundle = new _::DisposableOwnedBundle<T, Attachments...>(
      zc::fwd<T>(value), zc::fwd<Attachments>(attachments)...);
  return Own<Decay<T>>(&bundle->first, *bundle);
}

template <typename T>
template <typename U, typename StaticDisposer, typename>
inline Own<T>::Own(Own<U, StaticDisposer>&& other) noexcept : ptr(cast(other.ptr)) {
  if (_::castToVoid(other.ptr) != reinterpret_cast<void*>(other.ptr)) {
    // Oh dangit, there's some sort of multiple inheritance going on and `StaticDisposerAdapter`
    // won't actually work because it'll receive a pointer pointing to the top of the object, which
    // isn't exactly the same as the `U*` pointer it wants. We have no choice but to allocate
    // a dynamic disposer here.
    disposer = new _::DisposableOwnedBundle<Own<U, StaticDisposer>>(zc::mv(other));
  } else {
    disposer = &_::StaticDisposerAdapter<U, StaticDisposer>::instance;
    other.ptr = nullptr;
  }
}

}  // namespace zc

ZC_END_HEADER
