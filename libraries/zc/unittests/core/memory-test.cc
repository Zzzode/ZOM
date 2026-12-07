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

#include "zc/core/memory.h"

#include <signal.h>

#include "zc/core/array.h"
#include "zc/core/common.h"
#include "zc/core/debug.h"
#include "zc/core/function.h"
#include "zc/core/refcount.h"
#include "zc/core/string.h"
#include "zc/ztest/gtest.h"
#include "zc/ztest/test.h"

namespace zc {
namespace {

class RecordingMemoryResource final : public MemoryResource {
public:
  size_t allocationCalls = 0;
  size_t deallocationCalls = 0;
  size_t allocatedSize = 0;
  size_t allocatedAlignment = 0;

protected:
  void* doAllocate(size_t size, size_t alignment) override {
    ++allocationCalls;
    allocatedSize = size;
    allocatedAlignment = alignment;
    return &storage;
  }

  void doDeallocate(void* pointer, size_t size, size_t alignment) override {
    ZC_EXPECT(pointer == &storage);
    ZC_EXPECT(size == allocatedSize, size, allocatedSize);
    ZC_EXPECT(alignment == allocatedAlignment, alignment, allocatedAlignment);
    ++deallocationCalls;
  }

private:
  byte storage = 0;
};

TEST(MemoryResource, CountsExactLiveAndPeakBytes) {
  MemoryResource upstream;
  CountingMemoryResource resource(upstream);

  void* first = resource.allocate(13, 64);
  EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(first) % 64);
  EXPECT_EQ(13u, resource.currentAllocatedBytes());
  EXPECT_EQ(13u, resource.peakAllocatedBytes());

  void* second = resource.allocate(29, 128);
  EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(second) % 128);
  EXPECT_EQ(42u, resource.currentAllocatedBytes());
  EXPECT_EQ(42u, resource.peakAllocatedBytes());

  resource.deallocate(first, 13, 64);
  EXPECT_EQ(29u, resource.currentAllocatedBytes());
  resource.deallocate(second, 29, 128);
  EXPECT_EQ(0u, resource.currentAllocatedBytes());
  EXPECT_EQ(42u, resource.peakAllocatedBytes());
}

TEST(MemoryResource, RejectsCounterOverflowBeforeDelegating) {
  RecordingMemoryResource upstream;
  CountingMemoryResource resource(upstream);
  size_t firstSize = static_cast<size_t>(zc::maxValue) - 4;

  void* first = resource.allocate(firstSize, 1);
  EXPECT_EQ(1u, upstream.allocationCalls);
  EXPECT_ANY_THROW(resource.allocate(8, 1));
  EXPECT_EQ(1u, upstream.allocationCalls);
  EXPECT_EQ(firstSize, resource.currentAllocatedBytes());

  resource.deallocate(first, firstSize, 1);
  EXPECT_EQ(1u, upstream.deallocationCalls);
  EXPECT_EQ(0u, resource.currentAllocatedBytes());
}

TEST(MemoryResource, RejectsCounterUnderflowBeforeDelegating) {
  RecordingMemoryResource upstream;
  CountingMemoryResource resource(upstream);

  void* allocation = resource.allocate(4, 1);
  EXPECT_ANY_THROW(resource.deallocate(allocation, 5, 1));
  EXPECT_EQ(0u, upstream.deallocationCalls);
  EXPECT_EQ(4u, resource.currentAllocatedBytes());

  resource.deallocate(allocation, 4, 1);
  EXPECT_EQ(1u, upstream.deallocationCalls);
  EXPECT_EQ(0u, resource.currentAllocatedBytes());
}

struct alignas(128) ResourceOwnedValue {
  ResourceOwnedValue(bool& destroyed, uint value) : destroyed(destroyed), value(value) {}
  ~ResourceOwnedValue() { destroyed = true; }

  bool& destroyed;
  uint value;
};

struct ThrowingResourceValue {
  ThrowingResourceValue() { ZC_FAIL_REQUIRE("injected constructor failure"); }
};

struct ThrowingResourceDestructor {
  ~ThrowingResourceDestructor() noexcept(false) { ZC_FAIL_REQUIRE("injected destructor failure"); }
};

TEST(MemoryResource, ResourceHeapPreservesAlignmentAndMoveOwnership) {
  MemoryResource upstream;
  CountingMemoryResource resource(upstream);
  bool destroyed = false;

  auto value = resourceHeap<ResourceOwnedValue>(resource, destroyed, 42u);
  EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(value.get()) % alignof(ResourceOwnedValue));
  EXPECT_EQ(42u, value->value);
  EXPECT_TRUE(resource.currentAllocatedBytes() > sizeof(ResourceOwnedValue));
  size_t peak = resource.peakAllocatedBytes();

  Own<ResourceOwnedValue> moved = zc::mv(value);
  EXPECT_TRUE(value.get() == nullptr);
  EXPECT_FALSE(destroyed);
  moved = nullptr;
  EXPECT_TRUE(destroyed);
  EXPECT_EQ(0u, resource.currentAllocatedBytes());
  EXPECT_EQ(peak, resource.peakAllocatedBytes());
}

TEST(MemoryResource, ResourceHeapRollsBackFailedConstruction) {
  MemoryResource upstream;
  CountingMemoryResource resource(upstream);

  EXPECT_ANY_THROW(resourceHeap<ThrowingResourceValue>(resource));
  EXPECT_EQ(0u, resource.currentAllocatedBytes());
  EXPECT_TRUE(resource.peakAllocatedBytes() > 0);
}

TEST(MemoryResource, ResourceHeapReleasesStorageAfterThrowingDestructor) {
  MemoryResource upstream;
  CountingMemoryResource resource(upstream);
  auto value = resourceHeap<ThrowingResourceDestructor>(resource);

  EXPECT_ANY_THROW(value = nullptr);
  EXPECT_TRUE(value.get() == nullptr);
  EXPECT_EQ(0u, resource.currentAllocatedBytes());
}

struct alignas(64) ResourceArrayValue {
  ResourceArrayValue(uint& destroyed, uint value) : destroyed(destroyed), value(value) {}
  ~ResourceArrayValue() { ++destroyed; }

  uint& destroyed;
  uint value;
};

TEST(MemoryResource, ResourceArrayBuilderReturnsAllLiveBytes) {
  MemoryResource upstream;
  CountingMemoryResource resource(upstream);
  uint destroyed = 0;

  auto builder = resourceHeapArrayBuilder<ResourceArrayValue>(resource, 3);
  builder.add(destroyed, 1u);
  builder.add(destroyed, 2u);
  builder.add(destroyed, 3u);
  EXPECT_TRUE(resource.currentAllocatedBytes() > 3 * sizeof(ResourceArrayValue));

  auto array = builder.finish();
  EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(array.begin()) % alignof(ResourceArrayValue));
  EXPECT_EQ(2u, array[1].value);
  auto moved = zc::mv(array);
  moved = nullptr;
  EXPECT_EQ(3u, destroyed);
  EXPECT_EQ(0u, resource.currentAllocatedBytes());
}

TEST(MemoryResource, ResourceArrayRollsBackFailedConstruction) {
  MemoryResource upstream;
  CountingMemoryResource resource(upstream);

  EXPECT_ANY_THROW(resourceHeapArray<ThrowingResourceValue>(resource, 3));
  EXPECT_EQ(0u, resource.currentAllocatedBytes());
}

TEST(MemoryResource, ResourceArrayRejectsCapacityOverflowBeforeAllocation) {
  MemoryResource upstream;
  CountingMemoryResource resource(upstream);
  const size_t capacity = static_cast<size_t>(zc::maxValue) / sizeof(ResourceArrayValue) + 1;

  EXPECT_ANY_THROW(resourceHeapArrayBuilder<ResourceArrayValue>(resource, capacity));
  EXPECT_EQ(0u, resource.peakAllocatedBytes());
}

TEST(Memory, OwnConst) {
  Own<int> i = heap<int>(2);
  EXPECT_EQ(2, *i);

  Own<const int> ci = mv(i);
  EXPECT_EQ(2, *ci);

  Own<const int> ci2 = heap<const int>(3);
  EXPECT_EQ(3, *ci2);
}

TEST(Memory, CanConvert) {
  struct Super {
    virtual ~Super() {}
  };
  struct Sub : public Super {};

  static_assert(canConvert<Own<Sub>, Own<Super>>(), "failure");
  static_assert(!canConvert<Own<Super>, Own<Sub>>(), "failure");
}

struct Nested {
  Nested(bool& destroyed) : destroyed(destroyed) {}
  ~Nested() { destroyed = true; }

  bool& destroyed;
  Own<Nested> nested;
};

TEST(Memory, AssignNested) {
  bool destroyed1 = false, destroyed2 = false;
  auto nested = heap<Nested>(destroyed1);
  nested->nested = heap<Nested>(destroyed2);
  EXPECT_FALSE(destroyed1 || destroyed2);
  nested = zc::mv(nested->nested);
  EXPECT_TRUE(destroyed1);
  EXPECT_FALSE(destroyed2);
  nested = nullptr;
  EXPECT_TRUE(destroyed1 && destroyed2);
}

struct DestructionOrderRecorder {
  DestructionOrderRecorder(uint& counter, uint& recordTo) : counter(counter), recordTo(recordTo) {}
  ~DestructionOrderRecorder() { recordTo = ++counter; }

  uint& counter;
  uint& recordTo;
};

TEST(Memory, Attach) {
  uint counter = 0;
  uint destroyed1 = 0;
  uint destroyed2 = 0;
  uint destroyed3 = 0;

  auto obj1 = zc::heap<DestructionOrderRecorder>(counter, destroyed1);
  auto obj2 = zc::heap<DestructionOrderRecorder>(counter, destroyed2);
  auto obj3 = zc::heap<DestructionOrderRecorder>(counter, destroyed3);

  auto ptr = obj1.get();

  Own<DestructionOrderRecorder> combined = obj1.attach(zc::mv(obj2), zc::mv(obj3));

  ZC_EXPECT(combined.get() == ptr);

  ZC_EXPECT(obj1.get() == nullptr);
  ZC_EXPECT(obj2.get() == nullptr);
  ZC_EXPECT(obj3.get() == nullptr);
  ZC_EXPECT(destroyed1 == 0);
  ZC_EXPECT(destroyed2 == 0);
  ZC_EXPECT(destroyed3 == 0);

  combined = nullptr;

  ZC_EXPECT(destroyed1 == 1, destroyed1);
  ZC_EXPECT(destroyed2 == 2, destroyed2);
  ZC_EXPECT(destroyed3 == 3, destroyed3);
}

TEST(Memory, AttachNested) {
  uint counter = 0;
  uint destroyed1 = 0;
  uint destroyed2 = 0;
  uint destroyed3 = 0;

  auto obj1 = zc::heap<DestructionOrderRecorder>(counter, destroyed1);
  auto obj2 = zc::heap<DestructionOrderRecorder>(counter, destroyed2);
  auto obj3 = zc::heap<DestructionOrderRecorder>(counter, destroyed3);

  auto ptr = obj1.get();

  Own<DestructionOrderRecorder> combined = obj1.attach(zc::mv(obj2)).attach(zc::mv(obj3));

  ZC_EXPECT(combined.get() == ptr);

  ZC_EXPECT(obj1.get() == nullptr);
  ZC_EXPECT(obj2.get() == nullptr);
  ZC_EXPECT(obj3.get() == nullptr);
  ZC_EXPECT(destroyed1 == 0);
  ZC_EXPECT(destroyed2 == 0);
  ZC_EXPECT(destroyed3 == 0);

  combined = nullptr;

  ZC_EXPECT(destroyed1 == 1, destroyed1);
  ZC_EXPECT(destroyed2 == 2, destroyed2);
  ZC_EXPECT(destroyed3 == 3, destroyed3);
}

ZC_TEST("attach Refcounted") {
  {
    struct RcDerived : public Refcounted {};
    struct RcDerived2 : public RcDerived {};
    struct ArcDerived : public AtomicRefcounted {};
    struct ArcDerived2 : public ArcDerived {};

    auto obj1 = zc::refcounted<Refcounted>();
    auto obj2 = zc::refcounted<RcDerived>();
    auto obj3 = zc::refcounted<RcDerived2>();
    auto obj4 = zc::atomicRefcounted<AtomicRefcounted>();
    auto obj5 = zc::atomicRefcounted<ArcDerived>();
    auto obj6 = zc::atomicRefcounted<ArcDerived2>();

#if 0
    // Manually observed that these trigger output a deprecation warning during compilation, but
    // need to disable their compilation, since the CI build forbids deprecation warnings.
    obj1 = obj1.attach(zc::heap<bool>());
    obj2 = obj2.attach(zc::heap<bool>());
    obj3 = obj3.attach(zc::heap<bool>());
    obj4 = obj4.attach(zc::heap<bool>());
    obj5 = obj5.attach(zc::heap<bool>());
    obj6 = obj6.attach(zc::heap<bool>());
#endif

    // No deprecation warning:
    obj1 = obj1.attachToThisReference(zc::heap<bool>());
    obj2 = obj2.attachToThisReference(zc::heap<bool>());
    obj3 = obj3.attachToThisReference(zc::heap<bool>());
    obj4 = obj4.attachToThisReference(zc::heap<bool>());
    obj5 = obj5.attachToThisReference(zc::heap<bool>());
    obj6 = obj6.attachToThisReference(zc::heap<bool>());
  }

  // Confirming attachToThisReference() works similarly to attach():
  {
    uint counter = 0;
    uint destroyed1 = 0;
    uint destroyed2 = 0;
    uint destroyed3 = 0;
    uint destroyed4 = 0;
    uint destroyed5 = 0;
    uint destroyed6 = 0;

    auto obj1 = zc::heap<DestructionOrderRecorder>(counter, destroyed1);
    auto obj2 = zc::heap<DestructionOrderRecorder>(counter, destroyed2);
    auto obj3 = zc::heap<DestructionOrderRecorder>(counter, destroyed3);
    auto obj4 = zc::heap<DestructionOrderRecorder>(counter, destroyed4);
    auto obj5 = zc::heap<DestructionOrderRecorder>(counter, destroyed5);
    auto obj6 = zc::heap<DestructionOrderRecorder>(counter, destroyed6);
    auto combined = zc::refcounted<Refcounted>().attachToThisReference(zc::mv(obj1), zc::mv(obj2),
                                                                       zc::mv(obj3));
    auto otherRef =
        zc::addRef(*combined).attachToThisReference(zc::mv(obj4), zc::mv(obj5), zc::mv(obj6));

    ZC_EXPECT(combined.get() == otherRef.get());
    ZC_EXPECT(destroyed1 == 0);
    ZC_EXPECT(destroyed2 == 0);
    ZC_EXPECT(destroyed3 == 0);
    ZC_EXPECT(destroyed4 == 0);
    ZC_EXPECT(destroyed5 == 0);
    ZC_EXPECT(destroyed6 == 0);

    combined = nullptr;

    ZC_EXPECT(destroyed1 == 1);
    ZC_EXPECT(destroyed2 == 2);
    ZC_EXPECT(destroyed3 == 3);
    ZC_EXPECT(destroyed4 == 0);
    ZC_EXPECT(destroyed5 == 0);
    ZC_EXPECT(destroyed6 == 0);

    otherRef = nullptr;

    ZC_EXPECT(destroyed1 == 1);
    ZC_EXPECT(destroyed2 == 2);
    ZC_EXPECT(destroyed3 == 3);
    ZC_EXPECT(destroyed4 == 4);
    ZC_EXPECT(destroyed5 == 5);
    ZC_EXPECT(destroyed6 == 6);
  }
}

ZC_TEST("attachRef") {
  uint counter = 0;
  uint destroyed1 = 0;
  uint destroyed2 = 0;
  uint destroyed3 = 0;

  auto obj1 = zc::heap<DestructionOrderRecorder>(counter, destroyed1);
  auto obj2 = zc::heap<DestructionOrderRecorder>(counter, destroyed2);
  auto obj3 = zc::heap<DestructionOrderRecorder>(counter, destroyed3);

  int i = 123;

  Own<int> combined = attachRef(i, zc::mv(obj1), zc::mv(obj2), zc::mv(obj3));

  ZC_EXPECT(combined.get() == &i);

  ZC_EXPECT(obj1.get() == nullptr);
  ZC_EXPECT(obj2.get() == nullptr);
  ZC_EXPECT(obj3.get() == nullptr);
  ZC_EXPECT(destroyed1 == 0);
  ZC_EXPECT(destroyed2 == 0);
  ZC_EXPECT(destroyed3 == 0);

  combined = nullptr;

  ZC_EXPECT(destroyed1 == 1, destroyed1);
  ZC_EXPECT(destroyed2 == 2, destroyed2);
  ZC_EXPECT(destroyed3 == 3, destroyed3);
}

ZC_TEST("attachVal") {
  uint counter = 0;
  uint destroyed1 = 0;
  uint destroyed2 = 0;
  uint destroyed3 = 0;

  auto obj1 = zc::heap<DestructionOrderRecorder>(counter, destroyed1);
  auto obj2 = zc::heap<DestructionOrderRecorder>(counter, destroyed2);
  auto obj3 = zc::heap<DestructionOrderRecorder>(counter, destroyed3);

  int i = 123;

  Own<int> combined = attachVal(i, zc::mv(obj1), zc::mv(obj2), zc::mv(obj3));

  int* ptr = combined.get();
  ZC_EXPECT(ptr != &i);
  ZC_EXPECT(*ptr == i);

  ZC_EXPECT(obj1.get() == nullptr);
  ZC_EXPECT(obj2.get() == nullptr);
  ZC_EXPECT(obj3.get() == nullptr);
  ZC_EXPECT(destroyed1 == 0);
  ZC_EXPECT(destroyed2 == 0);
  ZC_EXPECT(destroyed3 == 0);

  combined = nullptr;

  ZC_EXPECT(destroyed1 == 1, destroyed1);
  ZC_EXPECT(destroyed2 == 2, destroyed2);
  ZC_EXPECT(destroyed3 == 3, destroyed3);
}

struct StaticType {
  int i;
};

struct DynamicType1 {
  virtual void foo() {}

  int j;

  DynamicType1(int j) : j(j) {}
};

struct DynamicType2 {
  virtual void bar() {}

  int k;

  DynamicType2(int k) : k(k) {}
};

struct SingularDerivedDynamic final : public DynamicType1 {
  SingularDerivedDynamic(int j, bool& destructorCalled)
      : DynamicType1(j), destructorCalled(destructorCalled) {}

  ~SingularDerivedDynamic() { destructorCalled = true; }
  ZC_DISALLOW_COPY_AND_MOVE(SingularDerivedDynamic);

  bool& destructorCalled;
};

struct MultipleDerivedDynamic final : public DynamicType1, public DynamicType2 {
  MultipleDerivedDynamic(int j, int k, bool& destructorCalled)
      : DynamicType1(j), DynamicType2(k), destructorCalled(destructorCalled) {}

  ~MultipleDerivedDynamic() { destructorCalled = true; }

  ZC_DISALLOW_COPY_AND_MOVE(MultipleDerivedDynamic);

  bool& destructorCalled;
};

TEST(Memory, OwnVoid) {
  {
    Own<StaticType> ptr = heap<StaticType>({123});
    StaticType* addr = ptr.get();
    Own<void> voidPtr = zc::mv(ptr);
    ZC_EXPECT(voidPtr.get() == implicitCast<void*>(addr));
  }

  {
    bool destructorCalled = false;
    Own<SingularDerivedDynamic> ptr = heap<SingularDerivedDynamic>(123, destructorCalled);
    SingularDerivedDynamic* addr = ptr.get();
    Own<void> voidPtr = zc::mv(ptr);
    ZC_EXPECT(voidPtr.get() == implicitCast<void*>(addr));
  }

  {
    bool destructorCalled = false;
    Own<MultipleDerivedDynamic> ptr = heap<MultipleDerivedDynamic>(123, 456, destructorCalled);
    MultipleDerivedDynamic* addr = ptr.get();
    Own<void> voidPtr = zc::mv(ptr);
    ZC_EXPECT(voidPtr.get() == implicitCast<void*>(addr));

    ZC_EXPECT(!destructorCalled);
    voidPtr = nullptr;
    ZC_EXPECT(destructorCalled);
  }

  {
    bool destructorCalled = false;
    Own<MultipleDerivedDynamic> ptr = heap<MultipleDerivedDynamic>(123, 456, destructorCalled);
    MultipleDerivedDynamic* addr = ptr.get();
    Own<DynamicType2> basePtr = zc::mv(ptr);
    DynamicType2* baseAddr = basePtr.get();

    // On most (all?) C++ ABIs, the second base class in a multiply-inherited class is offset from
    // the beginning of the object (assuming the first base class has non-zero size). We use this
    // fact here to verify that then casting to Own<void> does in fact result in a pointer that
    // points to the start of the overall object, not the base class. We expect that the pointers
    // are different here to prove that the test below is non-trivial.
    //
    // If there is some other ABI where these pointers are the same, and thus this expectation
    // fails, then it's no problem to #ifdef out the expectation on that platform.
    ZC_EXPECT(static_cast<void*>(baseAddr) != static_cast<void*>(addr));

    Own<void> voidPtr = zc::mv(basePtr);
    ZC_EXPECT(voidPtr.get() == static_cast<void*>(addr));

    ZC_EXPECT(!destructorCalled);
    voidPtr = nullptr;
    ZC_EXPECT(destructorCalled);
  }

  {
    Maybe<Own<void>> maybe;
    maybe = Own<void>(&maybe, NullDisposer::instance);
    ZC_EXPECT(ZC_ASSERT_NONNULL(maybe).get() == &maybe);
    maybe = zc::none;
    ZC_EXPECT(maybe == zc::none);
  }
}

TEST(Memory, OwnConstVoid) {
  {
    Own<StaticType> ptr = heap<StaticType>({123});
    StaticType* addr = ptr.get();
    Own<const void> voidPtr = zc::mv(ptr);
    ZC_EXPECT(voidPtr.get() == implicitCast<void*>(addr));
  }

  {
    bool destructorCalled = false;
    Own<SingularDerivedDynamic> ptr = heap<SingularDerivedDynamic>(123, destructorCalled);
    SingularDerivedDynamic* addr = ptr.get();
    Own<const void> voidPtr = zc::mv(ptr);
    ZC_EXPECT(voidPtr.get() == implicitCast<void*>(addr));
  }

  {
    bool destructorCalled = false;
    Own<MultipleDerivedDynamic> ptr = heap<MultipleDerivedDynamic>(123, 456, destructorCalled);
    MultipleDerivedDynamic* addr = ptr.get();
    Own<const void> voidPtr = zc::mv(ptr);
    ZC_EXPECT(voidPtr.get() == implicitCast<void*>(addr));

    ZC_EXPECT(!destructorCalled);
    voidPtr = nullptr;
    ZC_EXPECT(destructorCalled);
  }

  {
    bool destructorCalled = false;
    Own<MultipleDerivedDynamic> ptr = heap<MultipleDerivedDynamic>(123, 456, destructorCalled);
    MultipleDerivedDynamic* addr = ptr.get();
    Own<DynamicType2> basePtr = zc::mv(ptr);
    DynamicType2* baseAddr = basePtr.get();

    // On most (all?) C++ ABIs, the second base class in a multiply-inherited class is offset from
    // the beginning of the object (assuming the first base class has non-zero size). We use this
    // fact here to verify that then casting to Own<void> does in fact result in a pointer that
    // points to the start of the overall object, not the base class. We expect that the pointers
    // are different here to prove that the test below is non-trivial.
    //
    // If there is some other ABI where these pointers are the same, and thus this expectation
    // fails, then it's no problem to #ifdef out the expectation on that platform.
    ZC_EXPECT(static_cast<void*>(baseAddr) != static_cast<void*>(addr));

    Own<const void> voidPtr = zc::mv(basePtr);
    ZC_EXPECT(voidPtr.get() == static_cast<void*>(addr));

    ZC_EXPECT(!destructorCalled);
    voidPtr = nullptr;
    ZC_EXPECT(destructorCalled);
  }

  {
    Maybe<Own<const void>> maybe;
    maybe = Own<const void>(&maybe, NullDisposer::instance);
    ZC_EXPECT(ZC_ASSERT_NONNULL(maybe).get() == &maybe);
    maybe = zc::none;
    ZC_EXPECT(maybe == zc::none);
  }

  {
    bool destructorCalled = false;
    Own<SingularDerivedDynamic> ptr = heap<SingularDerivedDynamic>(123, destructorCalled);
    SingularDerivedDynamic* addr = ptr.get();

    ZC_EXPECT(ptr.disown(&_::HeapDisposer<SingularDerivedDynamic>::instance) == addr);
    ZC_EXPECT(!destructorCalled);
    ptr = nullptr;
    ZC_EXPECT(!destructorCalled);

    _::HeapDisposer<SingularDerivedDynamic>::instance.dispose(addr);
    ZC_EXPECT(destructorCalled);
  }
}

struct IncompleteType;
ZC_DECLARE_NON_POLYMORPHIC(IncompleteType)

template <typename T, typename U>
struct IncompleteTemplate;
template <typename T, typename U>
ZC_DECLARE_NON_POLYMORPHIC(IncompleteTemplate<T, U>)

struct IncompleteDisposer : public Disposer {
  mutable void* sawPtr = nullptr;

  void disposeImpl(void* pointer) const override { sawPtr = pointer; }
};

ZC_TEST("Own<IncompleteType>") {
  static int i;
  void* ptr = &i;

  {
    IncompleteDisposer disposer;

    {
      zc::Own<IncompleteType> foo(reinterpret_cast<IncompleteType*>(ptr), disposer);
      zc::Own<IncompleteType> bar = zc::mv(foo);
    }

    ZC_EXPECT(disposer.sawPtr == ptr);
  }

  {
    IncompleteDisposer disposer;

    {
      zc::Own<IncompleteTemplate<int, char>> foo(
          reinterpret_cast<IncompleteTemplate<int, char>*>(ptr), disposer);
      zc::Own<IncompleteTemplate<int, char>> bar = zc::mv(foo);
    }

    ZC_EXPECT(disposer.sawPtr == ptr);
  }
}

ZC_TEST("Own with static disposer") {
  static int* disposedPtr = nullptr;
  struct MyDisposer {
    static void dispose(int* value) {
      ZC_EXPECT(disposedPtr == nullptr);
      disposedPtr = value;
    };
  };

  int i;

  {
    Own<int, MyDisposer> ptr(&i);
    ZC_EXPECT(disposedPtr == nullptr);
  }
  ZC_EXPECT(disposedPtr == &i);
  disposedPtr = nullptr;

  {
    Own<int, MyDisposer> ptr(&i);
    ZC_EXPECT(disposedPtr == nullptr);
    Own<int, MyDisposer> ptr2(zc::mv(ptr));
    ZC_EXPECT(disposedPtr == nullptr);
  }
  ZC_EXPECT(disposedPtr == &i);
  disposedPtr = nullptr;

  {
    Own<int, MyDisposer> ptr2;
    {
      Own<int, MyDisposer> ptr(&i);
      ZC_EXPECT(disposedPtr == nullptr);
      ptr2 = zc::mv(ptr);
      ZC_EXPECT(disposedPtr == nullptr);
    }
    ZC_EXPECT(disposedPtr == nullptr);
  }
  ZC_EXPECT(disposedPtr == &i);
}

ZC_TEST("Maybe<Own<T>>") {
  Maybe<Own<int>> m = heap<int>(123);
  ZC_EXPECT(m != zc::none);
  Maybe<int&> mRef = m;
  ZC_EXPECT(ZC_ASSERT_NONNULL(mRef) == 123);
  ZC_EXPECT(&ZC_ASSERT_NONNULL(mRef) == ZC_ASSERT_NONNULL(m).get());
}

ZC_TEST("disown with wrong disposer") {
  // Test throwWrongDisposerError function
  int value = 42;
  Own<int> ptr(&value, NullDisposer::instance);

  // Try to disown with wrong disposer - should throw
  ZC_EXPECT_THROW_RECOVERABLE_MESSAGE("disposer must be equal",
                                      ptr.disown(&DestructorOnlyDisposer<int>::instance));
}

ZC_TEST("NullDisposer functionality") {
  // Test NullDisposer instance and dispose method
  int value = 123;
  Own<int> ptr(&value, NullDisposer::instance);

  ZC_EXPECT(ptr.get() == &value);
  ZC_EXPECT(*ptr == 123);

  // NullDisposer should do nothing when disposing
  ptr = nullptr;  // This calls NullDisposer::disposeImpl
  // If we get here without crash, NullDisposer worked correctly
}

int* sawIntPtr = nullptr;

void freeInt(int* ptr) {
  sawIntPtr = ptr;
  delete ptr;
}

void freeChar(char* c) { delete c; }

void free(StaticType* ptr) { delete ptr; }

void free(const char* ptr) {}

ZC_TEST("disposeWith") {
  auto i = new int(1);
  {
    auto p = disposeWith<freeInt>(i);
    ZC_EXPECT(sawIntPtr == nullptr);
  }
  ZC_EXPECT(sawIntPtr == i);
  {
    auto c = new char('a');
    auto p = disposeWith<freeChar>(c);
  }
  {
    // Explicit cast required to avoid ambiguity when overloads are present.
    auto s = new StaticType{1};
    auto p = disposeWith<static_cast<void (*)(StaticType*)>(free)>(s);
  }
  {
    const char c = 'a';
    auto p2 = disposeWith<static_cast<void (*)(const char*)>(free)>(&c);
  }
}

// TODO(test):  More tests.

struct Obj {
  Obj(zc::StringPtr name) : name(zc::str(name)) {}
  Obj(Obj&&) = default;

  zc::String name;

  ZC_DISALLOW_COPY(Obj);
};

struct PtrHolder {
  zc::Ptr<Obj> ptr;
};

ZC_TEST("zc::Pin<T> basic properties") {
  // zc::Pin<T> guarantees that T won't move or disappear while there are active pointers.

  // pin constructor is a simple argument pass through
  zc::Pin<Obj> pin("a");

  // pin is a smart pointer and can be used so
  ZC_EXPECT(pin->name == "a"_zc);

  // pin can be auto converted to Ptr<T>
  zc::Ptr<Obj> ptr1 = pin;
  ZC_EXPECT(ptr1 == pin);
  ZC_EXPECT(pin == ptr1);

  // Ptr<T> is a smart pointer too
  ZC_EXPECT(ptr1->name == "a"_zc);

  // you can have more than one Ptr<T> pointing to the same object
  zc::Ptr<Obj> ptr2 = pin;
  ZC_EXPECT(ptr1 == ptr2);
  ZC_EXPECT(ptr2->name == "a"_zc);

  // when leaving the scope ptrs will be destroyed first,
  // so pin will be destroyed without problems
}

ZC_TEST("moving zc::Pin<T>") {
  zc::Pin<Obj> pin("a");

  // you can move pin around as long as there are no pointers to it
  zc::Pin<Obj> pin2(zc::mv(pin));

  // data belongs to a new pin now
  ZC_EXPECT(pin2->name == "a"_zc);

  // it is C++ and old pin still points to a valid object
  ZC_EXPECT(pin->name == ""_zc);

  // you can add new pointers to the pin with asPtr() method as well
  zc::Ptr<Obj> ptr1 = pin2.asPtr();
  ZC_EXPECT(ptr1 == pin2);
  ZC_EXPECT(ptr1->name == "a"_zc);

  {
    // you can copy pointers
    zc::Ptr<Obj> ptr2 = ptr1;
    ZC_EXPECT(ptr2 == ptr1);
    ZC_EXPECT(ptr2->name == "a"_zc);

    // ptr2 will be auto-destroyed
  }

  // you can move the pin again if all pointers are destroyed
  ptr1 = nullptr;
  zc::Pin<Obj> pin3(zc::mv(pin2));
  ZC_EXPECT(pin3->name == "a"_zc);
}

struct Obj2 : public Obj {
  Obj2(zc::StringPtr name, int size) : Obj(name), size(size) {}
  int size;
};

ZC_TEST("zc::Ptr<T> subtyping") {
  // pin the child
  zc::Pin<Obj2> pin("obj2", 42);

  // pointer to the child
  zc::Ptr<Obj2> ptr1 = pin;
  ZC_EXPECT(ptr1->name == "obj2"_zc);
  ZC_EXPECT(ptr1->size == 42);

  // pointer to the base
  zc::Ptr<Obj> ptr2 = pin;
  ZC_EXPECT(ptr2->name == "obj2"_zc);
  ZC_EXPECT(ptr2 == pin);
  ZC_EXPECT(ptr1 == ptr2);

  // pointers can be converted to the base type too
  zc::Ptr<Obj> ptr3 = zc::mv(ptr1);
  ZC_EXPECT(ptr3->name == "obj2"_zc);
  ZC_EXPECT(ptr3 == pin);
}

#if ZC_ASSERT_PTR_COUNTERS
ZC_TEST("zc::Pin<T> destroyed with active ptrs crashed") {
  PtrHolder* holder = nullptr;

  ZC_EXPECT_SIGNAL(SIGABRT, {
    zc::Pin<Obj> obj("b");
    // create a pointer and leak it
    holder = new PtrHolder{obj};
    // destroying a pin when exiting scope crashes
  });
}

ZC_TEST("zc::Pin<T> moved with active ptrs crashes") {
  ZC_EXPECT_SIGNAL(SIGABRT, {
    zc::Pin<Obj> obj("b");
    auto ptr = obj.asPtr();
    // moving a pin with active reference crashes
    zc::Pin<Obj> obj2(zc::mv(obj));
  });
}

ZC_TEST("atomicPtrCounterAssertionFailed coverage") {
  // Test the atomicPtrCounterAssertionFailed function indirectly
  // by triggering unbalanced inc/dec operations

  // This test verifies that the counter assertion functions are called
  // when ptr counter contracts are violated
  ZC_EXPECT_SIGNAL(SIGABRT, {
    zc::_::AtomicPtrCounter counter;
    // Calling dec() on a counter with count 0 should trigger assertion failure
    counter.dec();
  });
}
#endif

}  // namespace

}  // namespace zc
