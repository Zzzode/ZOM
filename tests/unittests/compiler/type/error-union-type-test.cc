// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/type/error-union-type.h"

#include "compiler/basic/sort.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::type::semantic {
namespace {

using zomlang::compiler::tests::TestSemanticTypeContext;

zc::Array<uint8_t> keyOf(const SemanticTypeStore& store, identity::SemanticTypeId type) {
  auto lookup = store.get(type);
  ZC_REQUIRE(lookup.is<SemanticTypeLookup>());
  return zc::heapArray(lookup.get<SemanticTypeLookup>().key().bytes());
}

zc::Vector<identity::SemanticTypeId> sortedAlternatives(
    const SemanticTypeStore& store, zc::Vector<identity::SemanticTypeId> alternatives) {
  basic::stableSort(alternatives.asPtr(),
                    [&](identity::SemanticTypeId left, identity::SemanticTypeId right) {
                      return keyOf(store, left).asPtr() < keyOf(store, right).asPtr();
                    });
  return alternatives;
}

identity::SemanticTypeId internUnion(TestSemanticTypeContext& context,
                                     zc::Vector<identity::SemanticTypeId> alternatives) {
  auto sorted = sortedAlternatives(context.semanticTypes(), zc::mv(alternatives));
  return context.internType(TypeData(UnionTypeData{zc::mv(sorted)}));
}

zc::Vector<identity::SemanticTypeId> alternativesOf(
    identity::SemanticTypeId first, identity::SemanticTypeId second,
    zc::Maybe<identity::SemanticTypeId> third = zc::none) {
  zc::Vector<identity::SemanticTypeId> values;
  values.add(first);
  values.add(second);
  ZC_IF_SOME(value, third) { values.add(value); }
  return values;
}

}  // namespace

ZC_TEST("Error union residuals follow canonical key order with consecutive tags") {
  TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(PrimitiveKind::I32);
  const auto boolean = context.internPrimitive(PrimitiveKind::Bool);
  const auto text = context.internPrimitive(PrimitiveKind::Str);
  const auto raises = internUnion(context, alternativesOf(text, boolean));
  const auto unionType = canonicalErrorUnionType(context.semanticTypes(), i32, raises);
  ZC_REQUIRE(unionType != zc::none);
  const auto shape =
      errorUnionShapeOfType(context.semanticTypes(), ZC_ASSERT_NONNULL(unionType), i32);
  ZC_REQUIRE(shape != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(shape).success == i32);
  ZC_REQUIRE(ZC_ASSERT_NONNULL(shape).residuals.size() == 2);
  // The expected order is exactly the unsigned bytewise key order.
  auto expected = sortedAlternatives(context.semanticTypes(), alternativesOf(text, boolean));
  for (size_t index = 0; index < expected.size(); ++index) {
    const auto tag = ZC_ASSERT_NONNULL(shape).tagFor(expected[index]);
    ZC_REQUIRE(tag != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(tag) == index + 1);
    ZC_EXPECT(ZC_ASSERT_NONNULL(shape).residuals[index].type == expected[index]);
    ZC_EXPECT(ZC_ASSERT_NONNULL(shape).residuals[index].tag == index + 1);
  }
  ZC_EXPECT(ZC_ASSERT_NONNULL(shape).tagFor(i32) == zc::none);
}

ZC_TEST("Flattening a raises union is stable and deduplicates the success component") {
  TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(PrimitiveKind::I32);
  const auto boolean = context.internPrimitive(PrimitiveKind::Bool);
  const auto text = context.internPrimitive(PrimitiveKind::Str);
  const auto raises = internUnion(context, alternativesOf(text, boolean));
  const auto first = flattenErrorUnionShape(context.semanticTypes(), i32, raises);
  const auto second = flattenErrorUnionShape(context.semanticTypes(), i32, text);
  ZC_REQUIRE(first != zc::none);
  ZC_REQUIRE(second != zc::none);
  // A single residual type contributes exactly itself with tag one.
  ZC_REQUIRE(ZC_ASSERT_NONNULL(second).residuals.size() == 1);
  ZC_EXPECT(ZC_ASSERT_NONNULL(second).residuals[0].type == text);
  ZC_EXPECT(ZC_ASSERT_NONNULL(second).residuals[0].tag == 1);
  // The union residual set matches the flattened one.
  ZC_EXPECT(ZC_ASSERT_NONNULL(first).residuals.size() == 2);
  ZC_EXPECT(flattenErrorUnionShape(context.semanticTypes(), i32, i32) == zc::none);
}

ZC_TEST("Error union type construction is idempotent and rejects a single alternative") {
  TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(PrimitiveKind::I32);
  const auto text = context.internPrimitive(PrimitiveKind::Str);
  const auto first = canonicalErrorUnionType(context.semanticTypes(), i32, text);
  const auto second = canonicalErrorUnionType(context.semanticTypes(), text, i32);
  ZC_REQUIRE(first != zc::none);
  ZC_REQUIRE(second != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(first) == ZC_ASSERT_NONNULL(second));
  ZC_EXPECT(canonicalErrorUnionType(context.semanticTypes(), text, text) == zc::none);
}

ZC_TEST("Error union alternative containment accepts a canonical subset only") {
  TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(PrimitiveKind::I32);
  const auto boolean = context.internPrimitive(PrimitiveKind::Bool);
  const auto text = context.internPrimitive(PrimitiveKind::Str);
  const auto narrow = internUnion(context, alternativesOf(i32, boolean));
  const auto wide = internUnion(context, alternativesOf(i32, boolean, text));
  ZC_EXPECT(errorUnionAlternativesContained(context.semanticTypes(), narrow, wide));
  ZC_EXPECT(!errorUnionAlternativesContained(context.semanticTypes(), wide, narrow));
  ZC_EXPECT(errorUnionAlternativesContained(context.semanticTypes(), wide, wide));
}

}  // namespace zomlang::compiler::type::semantic
