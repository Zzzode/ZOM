// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0.

#include <stddef.h>

#include "zc/core/string.h"
#include "zc/ztest/test.h"

extern "C" void* __zom_runtime_memcpy(void* destination, const void* source, size_t size);
extern "C" void* __zom_runtime_memmove(void* destination, const void* source, size_t size);
extern "C" void* __zom_runtime_memset(void* destination, int value, size_t size);

namespace {

ZC_TEST("Runtime.MemoryCopyWritesExactlyTheRequestedBytes") {
  constexpr auto source = "abc"_zc;
  char buffer[] = {'-', '-', '-', '-', '-'};
  ZC_EXPECT(__zom_runtime_memcpy(buffer + 1, source.begin(), source.size()) == buffer + 1);
  ZC_EXPECT(zc::arrayPtr(buffer) == "-abc-"_zc.asArray());
}

ZC_TEST("Runtime.MemoryMoveHandlesOverlapInBothDirections") {
  char forward[] = {'a', 'b', 'c', 'd', 'e'};
  char backward[] = {'a', 'b', 'c', 'd', 'e'};
  ZC_EXPECT(__zom_runtime_memmove(forward, forward + 1, 4) == forward);
  ZC_EXPECT(zc::arrayPtr(forward) == "bcdee"_zc.asArray());
  ZC_EXPECT(__zom_runtime_memmove(backward + 1, backward, 4) == backward + 1);
  ZC_EXPECT(zc::arrayPtr(backward) == "aabcd"_zc.asArray());
}

ZC_TEST("Runtime.MemorySetConvertsTheValueToAnUnsignedByte") {
  unsigned char buffer[] = {0, 0, 0, 0};
  const unsigned char expected[] = {0, 0xff, 0xff, 0};
  ZC_EXPECT(__zom_runtime_memset(buffer + 1, -1, 2) == buffer + 1);
  ZC_EXPECT(zc::arrayPtr(buffer) == zc::arrayPtr(expected));
}

}  // namespace
