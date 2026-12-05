// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

zc::Maybe<checker::checked::CanonicalConstValue> HirBuildContext::lowerStaticLength(
    ast::NodeId member, ast::NodeId pattern, ast::NodeId initializer,
    identity::SemanticTypeId resultType) const {
  const auto& tree = bound.tree();
  if (!tree.contains(member) || tree.node(member).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(initializer) || !isI32SemanticType(checkedTypes, resultType)) {
    return zc::none;
  }
  const auto& syntax = tree.node(member);
  const ast::NodeId object(syntax.payload.words[ast::kMemberExpressionObjectWord]);
  const ast::IdentId property(syntax.payload.words[ast::kMemberExpressionPropertyWord]);
  const auto owner = resolvedOwnerLocal(bound.bindings(), object);
  const auto objectType = facts.nodeTypes().entryFor(object);
  if (tree.ident(property) != "length"_zc || owner == zc::none || objectType == zc::none ||
      !ownerLocalMatches(bound.definitions(), ZC_ASSERT_NONNULL(owner), pattern, tree)) {
    return zc::none;
  }
  auto lookup = checkedTypes.get(ZC_ASSERT_NONNULL(objectType).value);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  uint64_t length;
  if (data.is<type::semantic::FixedArrayTypeData>()) {
    length = data.get<type::semantic::FixedArrayTypeData>().length;
  } else {
    // The binding is immutable and initialized by a string literal. A length
    // read therefore uses those exact UTF-8 bytes throughout the binding's scope.
    auto declaration = tree.parentOf(initializer);
    if (!tree.contains(declaration) ||
        tree.node(declaration).kind != ast::SyntaxKind::VariableDeclarator) {
      return zc::none;
    }
    const auto let = tree.parentOf(tree.parentOf(declaration));
    if (!tree.contains(let) || tree.node(let).kind != ast::SyntaxKind::LetStmt ||
        static_cast<ast::BindingDeclarationKind>(
            tree.node(let).payload.words[ast::kLetStmtKindWord]) !=
            ast::BindingDeclarationKind::Let ||
        tree.node(initializer).kind != ast::SyntaxKind::StringLiteralExpr) {
      return zc::none;
    }
    const auto literal = facts.literals().entryFor(initializer);
    if (literal == zc::none ||
        ZC_ASSERT_NONNULL(literal).value.type != ZC_ASSERT_NONNULL(objectType).value) {
      return zc::none;
    }
    const auto value = ZC_ASSERT_NONNULL(literal).value.literal.stringValue();
    if (value == zc::none) return zc::none;
    length = ZC_ASSERT_NONNULL(value).size();
  }
  if (length > INT32_MAX) return zc::none;
  return checker::checked::CanonicalConstValue::integer(
      checker::signature::CanonicalInteger::fromScalar(checker::signature::IntegerSign::NonNegative,
                                                       length));
}

zc::Maybe<checker::checked::CanonicalConstValue> HirBuildContext::lowerLiteralConcatenation(
    ast::NodeId expression, identity::SemanticTypeId resultType) const {
  const auto& tree = bound.tree();
  if (!tree.contains(expression) || tree.node(expression).kind != ast::SyntaxKind::BinaryExpr) {
    return zc::none;
  }
  const auto& binary = tree.node(expression);
  if (static_cast<ast::BinaryOperatorKind>(binary.payload.words[ast::kBinaryExprOpWord]) !=
      ast::BinaryOperatorKind::Add) {
    return zc::none;
  }
  const auto readString = [&](uint32_t word) -> zc::Maybe<zc::ArrayPtr<const uint8_t>> {
    const auto operand = ast::NodeId(binary.payload.words[word]);
    if (!tree.contains(operand) || tree.node(operand).kind != ast::SyntaxKind::StringLiteralExpr) {
      return zc::none;
    }
    ZC_IF_SOME(literal, facts.literals().entryFor(operand)) {
      if (literal.value.type == resultType) return literal.value.literal.stringValue();
    }
    return zc::none;
  };
  auto left = readString(ast::kBinaryExprLhsWord);
  auto right = readString(ast::kBinaryExprRhsWord);
  if (left == zc::none || right == zc::none) return zc::none;
  const auto leftBytes = ZC_ASSERT_NONNULL(left);
  const auto rightBytes = ZC_ASSERT_NONNULL(right);
  if (leftBytes.size() > SIZE_MAX - rightBytes.size()) return zc::none;
  zc::Vector<uint8_t> bytes(leftBytes.size() + rightBytes.size());
  bytes.addAll(leftBytes);
  bytes.addAll(rightBytes);
  return checker::checked::CanonicalConstValue::string(bytes.releaseAsArray());
}

zc::Maybe<checker::checked::CanonicalConstValue> HirBuildContext::lowerLiteralFloatCast(
    ast::NodeId expression, identity::SemanticTypeId resultType) const {
  const auto& tree = bound.tree();
  if (!tree.contains(expression) || tree.node(expression).kind != ast::SyntaxKind::CastExpression) {
    return zc::none;
  }
  if (tree.node(expression).payload.words[ast::kCastExpressionModeWord] != 0) return zc::none;
  const auto source =
      ast::NodeId(tree.node(expression).payload.words[ast::kCastExpressionExprWord]);
  if (!tree.contains(source) || tree.node(source).kind != ast::SyntaxKind::FloatLiteralExpr) {
    return zc::none;
  }
  using Kind = type::semantic::PrimitiveKind;
  const auto kind = primitiveKindOf(checkedTypes, resultType);
  const auto literal = facts.literals().entryFor(source);
  if (kind == zc::none || literal == zc::none) return zc::none;
  const auto target = ZC_ASSERT_NONNULL(kind);
  const bool isSigned = target >= Kind::I8 && target <= Kind::I64;
  if (!isSigned && (target < Kind::U8 || target > Kind::U64)) return zc::none;
  const auto widthIndex =
      static_cast<unsigned>(target) - static_cast<unsigned>(isSigned ? Kind::I8 : Kind::U8);
  const auto integerBits = 8u << widthIndex;
  const auto valueBits = integerBits - unsigned(isSigned);
  const auto floating = ZC_ASSERT_NONNULL(literal).value.literal.floatValue();
  if (floating == zc::none) return zc::none;
  const auto& value = ZC_ASSERT_NONNULL(floating);

  // Compute truncation and saturation from the canonical IEEE 754 bits.
  // This avoids a host float-to-integer conversion outside its range.
  const bool single = value.width == checker::signature::CanonicalFloatWidth::Bits32;
  const auto sourceKind = primitiveKindOf(checkedTypes, ZC_ASSERT_NONNULL(literal).value.type);
  if (sourceKind != (single ? Kind::F32 : Kind::F64)) return zc::none;
  const auto fractionBits = single ? 23u : 52u;
  const auto exponentBits = single ? 8u : 11u;
  const auto exponentMask = (1u << exponentBits) - 1;
  const auto fractionMask = (uint64_t{1} << fractionBits) - 1;
  const bool negative = (value.bits >> (fractionBits + exponentBits)) != 0;
  const auto fraction = value.bits & fractionMask;
  const auto exponent = static_cast<unsigned>((value.bits >> fractionBits) & exponentMask);
  const auto power = static_cast<int>(exponent) - static_cast<int>(exponentMask / 2);
  const auto limit = negative && isSigned ? uint64_t{1} << valueBits
                     : valueBits < 64     ? (uint64_t{1} << valueBits) - 1
                                          : UINT64_MAX;
  uint64_t magnitude = 0;
  if ((!negative || isSigned) && (exponent != exponentMask || fraction == 0) && power >= 0) {
    if (static_cast<unsigned>(power) >= valueBits) {
      magnitude = limit;
    } else {
      const auto integral = (uint64_t{1} << fractionBits) | fraction;
      const auto scale = static_cast<unsigned>(power);
      magnitude = scale >= fractionBits ? integral << (scale - fractionBits)
                                        : integral >> (fractionBits - scale);
    }
  }
  const auto sign = negative && magnitude != 0 ? checker::signature::IntegerSign::Negative
                                               : checker::signature::IntegerSign::NonNegative;
  return checker::checked::CanonicalConstValue::integer(
      checker::signature::CanonicalInteger::fromScalar(sign, magnitude));
}

}  // namespace zomlang::compiler::hir::detail
