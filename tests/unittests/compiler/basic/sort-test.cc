// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/basic/sort.h"

#include "zc/core/time.h"
#include "zc/core/vector.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::basic {

ZC_TEST("StableSort.PreservesEquivalentOrderAtScale") {
  struct Entry {
    uint32_t group;
    uint32_t inputIndex;
  };

  constexpr uint32_t levels = 16;
  constexpr uint32_t count = 1u << levels;
  constexpr uint32_t groups = 256;
  zc::Vector<Entry> values(count);
  for (uint32_t index = 0; index < count; ++index) {
    values.add(Entry{groups - 1 - index % groups, index});
  }
  uint64_t comparisons = 0;
  const auto& clock = zc::systemPreciseMonotonicClock();
  const auto start = clock.now();
  stableSort(values.asPtr(), [&](const Entry& left, const Entry& right) {
    ++comparisons;
    return left.group < right.group;
  });
  const auto elapsed = clock.now() - start;
  for (uint32_t index = 0; index < count; ++index) {
    const auto group = index / groups;
    ZC_ASSERT(values[index].group == group);
    ZC_ASSERT(values[index].inputIndex == (index % groups) * groups + groups - 1 - group);
  }
  ZC_LOG(INFO, "Sort duration and comparison count", elapsed, comparisons);
  // The stable tie break can query the predicate in both directions.
  ZC_EXPECT(comparisons < 4 * levels * count, comparisons);
  ZC_EXPECT(elapsed < 1500 * zc::MILLISECONDS, elapsed);
}

}  // namespace zomlang::compiler::basic
