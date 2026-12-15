// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/inference/checked-facts.h"
#include "compiler/hir/build/recursive-hir-builder.h"
#include "compiler/hir/hir-graph.h"

namespace zomlang::compiler::hir::detail {

namespace {

using ast::SyntaxKind;
using checker::checked::CanonicalConstValue;
using checker::signature::CanonicalInteger;
using checker::signature::EnumVariantSignature;
using checker::signature::NominalSignature;
using type::semantic::NominalTypeData;
using type::semantic::PrimitiveKind;
using type::semantic::TupleTypeData;

}  // namespace

HirNodeId HirBuildContext::RecursiveBodyBuilder::boolMatchSelect(
    ast::NodeId source, ast::NodeId scrutinee, ast::NodeList arms,
    identity::SemanticTypeId resultType) {
  if (!isBoolSemanticType(context.checkedTypes, nodeType(scrutinee)) || arms.size < 2 ||
      arms.size > 3) {
    return {};
  }
  ast::NodeId selected[2];
  for (size_t index = 0; index < arms.size; ++index) {
    const auto arm = tree.list(arms)[index];
    if (child(arm, ast::kMatchArmExprGuardWord)) return {};
    const auto body = child(arm, ast::kMatchArmExprBodyWord);
    const auto pattern = child(arm, ast::kMatchArmExprPatternWord);
    if (nodeType(body) != resultType || !tree.contains(pattern)) return {};
    const auto& syntax = tree.node(pattern);
    if (index == 2) {
      if (syntax.kind != SyntaxKind::WildcardPattern) return {};
      continue;
    }
    if (syntax.kind != SyntaxKind::LiteralPattern) return {};
    const auto literal = child(pattern, ast::kLiteralPatternLiteralWord);
    if (!tree.contains(literal) || tree.node(literal).kind != SyntaxKind::BoolLiteral) return {};
    const auto position = tree.node(literal).payload.words[ast::kBoolLiteralValueWord] != 0;
    if (selected[position]) return {};
    selected[position] = body;
  }
  const auto node = output.allocNode(source);
  const auto condition = expression(scrutinee);
  const auto thenValue = expression(selected[1]);
  const auto elseValue = expression(selected[0]);
  if (!condition.isValid() || !thenValue.isValid() || !elseValue.isValid()) return {};
  output.add(HirConditionalExpression{node, condition, thenValue, elseValue, resultType,
                                      HirValueCategory::Value, span(source)});
  return node;
}

bool HirBuildContext::RecursiveBodyBuilder::matchPatternChildren(
    HirMatchPattern& result, ast::NodeList children,
    zc::ArrayPtr<const identity::SemanticTypeId> types, bool mutableBinding, bool isEnum) {
  if (!tree.contains(children) || children.size != types.size()) return false;
  for (const auto childSource : tree.list(children)) {
    const auto position = result.children.size();
    const auto type = isEnum ? nodeType(childSource) : types[position];
    auto lowered = matchPattern(childSource, type, mutableBinding);
    if (lowered == zc::none) return false;
    auto& nested = ZC_ASSERT_NONNULL(lowered);
    nested.index = static_cast<uint32_t>(position) + uint32_t{isEnum};
    if (isEnum) nested.field = result.definition;
    result.children.add(zc::mv(nested));
  }
  return true;
}

identity::DefId HirBuildContext::RecursiveBodyBuilder::unitVariantByTag(
    ast::NodeId source, identity::SemanticTypeId type, identity::DefId definition) const {
  const auto literal = checked.literals().entryFor(source);
  const auto signature = context.lookupSignature(definition);
  if (literal == zc::none || ZC_ASSERT_NONNULL(literal).value.type != type ||
      signature == zc::none ||
      ZC_ASSERT_NONNULL(signature).definitionKind != identity::DefinitionKind::Enum) {
    return {};
  }
  const auto expected = ZC_ASSERT_NONNULL(literal).value.literal.integerValue();
  const auto& nominal = ZC_ASSERT_NONNULL(signature).payload.variant();
  if (expected == zc::none || !nominal.is<NominalSignature>()) return {};
  identity::DefId found;
  for (const auto variant : nominal.get<NominalSignature>().variants) {
    const auto declaration = context.lookupSignature(variant);
    if (declaration == zc::none) return {};
    const auto& payload = ZC_ASSERT_NONNULL(declaration).payload.variant();
    if (!payload.is<EnumVariantSignature>()) return {};
    const auto& branch = payload.get<EnumVariantSignature>();
    const auto& tag = branch.discriminant.value;
    if (!branch.payload.empty() || tag.sign != ZC_ASSERT_NONNULL(expected).sign ||
        tag.magnitude.asPtr() != ZC_ASSERT_NONNULL(expected).magnitude.asPtr()) {
      continue;
    }
    if (found.isValid()) return {};
    found = variant;
  }
  return found;
}

zc::Maybe<HirMatchPattern> HirBuildContext::RecursiveBodyBuilder::enumMatchPattern(
    ast::NodeId source, identity::SemanticTypeId type, identity::DefId variantId,
    bool mutableBinding) {
  const auto nominal = hirType<NominalTypeData>(context.checkedTypes, type);
  if (nominal == zc::none) return zc::none;
  const auto& words = tree.node(source).payload.words;
  const ast::NodeList children{words[ast::kEnumPatternArgsFirstWord],
                               words[ast::kEnumPatternArgsSizeWord]};
  const auto definition = ZC_ASSERT_NONNULL(nominal).definition;
  if (!variantId.isValid()) {
    if (!children.empty() || nodeType(source) != type) return zc::none;
    variantId = unitVariantByTag(source, type, definition);
  }
  const auto signature = context.lookupSignature(variantId);
  if (signature == zc::none) return zc::none;
  const auto& payload = ZC_ASSERT_NONNULL(signature).payload.variant();
  if (!payload.is<EnumVariantSignature>()) return zc::none;
  const auto& variant = payload.get<EnumVariantSignature>();
  const auto& tag = variant.discriminant.value;
  HirMatchPattern result{
      .kind = HirMatchPatternKind::Enum,
      .type = type,
      .value = CanonicalConstValue::integer(CanonicalInteger{tag.sign, tag.magnitude.asPtr()}),
      .tagType = primitive(PrimitiveKind::I32),
      .definition = definition,
      .variant = variantId,
      .sourceSpan = span(source)};
  if (!result.tagType.isValid() ||
      !matchPatternChildren(result, children, variant.payload.asPtr(), mutableBinding, true)) {
    return zc::none;
  }
  return result;
}

zc::Maybe<HirMatchPattern> HirBuildContext::RecursiveBodyBuilder::matchPattern(
    ast::NodeId source, identity::SemanticTypeId type, bool mutableBinding) {
  if (!tree.contains(source) || !supportsValueType(type, source)) return zc::none;
  const auto entry = checked.patterns().entryFor(source);
  const auto& syntax = tree.node(source);
  if (entry == zc::none && syntax.kind == SyntaxKind::EnumPattern) {
    return enumMatchPattern(source, type, {}, mutableBinding);
  }
  if (entry == zc::none || ZC_ASSERT_NONNULL(entry).value.scrutineeType != type) return zc::none;
  const auto& fact = ZC_ASSERT_NONNULL(entry).value.constructor.variant();
  const auto& words = syntax.payload.words;
  HirMatchPattern result{
      .kind = HirMatchPatternKind::Wildcard, .type = type, .sourceSpan = span(source)};
  switch (syntax.kind) {
    case SyntaxKind::WildcardPattern:
      if (!fact.is<checker::checked::WildcardPattern>()) return zc::none;
      break;
    case SyntaxKind::IdentifierPattern:
    case SyntaxKind::PatternProperty: {
      const auto binding = context.bound.definitions().ownerLocalBindingAt(source);
      if (binding == zc::none || !fact.is<checker::checked::WildcardPattern>()) return zc::none;
      const auto local = hirLocalId(nextLocal++);
      result.kind = HirMatchPatternKind::Binding;
      result.local = local;
      result.mutableBinding = mutableBinding;
      locals.insert(ZC_ASSERT_NONNULL(binding).index(), Local{local, type, mutableBinding});
      break;
    }
    case SyntaxKind::LiteralPattern:
      if (!fact.is<checker::checked::LiteralPattern>()) return zc::none;
      result.kind = HirMatchPatternKind::Literal;
      result.value = fact.get<checker::checked::LiteralPattern>().value.clone();
      break;
    case SyntaxKind::TuplePattern: {
      if (!fact.is<checker::checked::TuplePattern>()) return zc::none;
      const auto tuple = hirType<TupleTypeData>(context.checkedTypes, type);
      if (tuple == zc::none) return zc::none;
      result.kind = HirMatchPatternKind::Tuple;
      const ast::NodeList children{words[ast::kTuplePatternPatsFirstWord],
                                   words[ast::kTuplePatternPatsSizeWord]};
      if (!matchPatternChildren(result, children, ZC_ASSERT_NONNULL(tuple).elements.asPtr(),
                                mutableBinding, false)) {
        return zc::none;
      }
      break;
    }
    case SyntaxKind::StructPattern: {
      if (!fact.is<checker::checked::NominalPattern>()) return zc::none;
      result.kind = HirMatchPatternKind::Struct;
      result.definition = fact.get<checker::checked::NominalPattern>().definition;
      const auto signature = context.lookupSignature(result.definition);
      if (signature == zc::none) return zc::none;
      const auto& nominal = ZC_ASSERT_NONNULL(signature).payload.variant();
      if (!nominal.is<NominalSignature>()) return zc::none;
      const auto& fields = nominal.get<NominalSignature>().declaredFields;
      const ast::NodeList properties{words[ast::kStructPatternFieldsFirstWord],
                                     words[ast::kStructPatternFieldsSizeWord]};
      if (!tree.contains(properties)) return zc::none;
      for (const auto property : tree.list(properties)) {
        const auto memberEntry = checked.members().entryFor(property);
        if (memberEntry == zc::none) return zc::none;
        const auto& member = ZC_ASSERT_NONNULL(memberEntry).value;
        if (member.receiverType != type || member.adjustment != zc::none) return zc::none;
        size_t index = 0;
        while (index < fields.size() && fields[index] != member.member) ++index;
        if (index == fields.size()) return zc::none;
        auto subpattern = child(property, ast::kPatternPropertyPatWord);
        if (!subpattern) subpattern = property;
        auto lowered = matchPattern(subpattern, member.memberType, mutableBinding);
        if (lowered == zc::none) return zc::none;
        auto& nested = ZC_ASSERT_NONNULL(lowered);
        nested.index = static_cast<uint32_t>(index);
        nested.field = member.member;
        result.children.add(zc::mv(nested));
      }
      break;
    }
    case SyntaxKind::EnumPattern:
      if (!fact.is<checker::checked::EnumVariantPattern>()) return zc::none;
      return enumMatchPattern(
          source, type, fact.get<checker::checked::EnumVariantPattern>().variant, mutableBinding);
    default:
      return zc::none;
  }
  return result;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::match(ast::NodeId source,
                                                       identity::SemanticTypeId resultType) {
  const bool isExpression = resultType.isValid();
  const auto& words = tree.node(source).payload.words;
  const ast::NodeId scrutineeSource(
      words[isExpression ? ast::kMatchExprScrutineeWord : ast::kMatchStmtScrutineeWord]);
  const ast::NodeList armSources(
      words[isExpression ? ast::kMatchExprArmsFirstWord : ast::kMatchStmtArmsFirstWord],
      words[isExpression ? ast::kMatchExprArmsSizeWord : ast::kMatchStmtArmsSizeWord]);
  const auto scrutineeType = nodeType(scrutineeSource);
  const auto exhaustiveness = checked.exhaustiveness().entryFor(source);
  if (!tree.contains(armSources)) return {};
  if (exhaustiveness == zc::none && isExpression) {
    return boolMatchSelect(source, scrutineeSource, armSources, resultType);
  }
  if (exhaustiveness == zc::none ||
      ZC_ASSERT_NONNULL(exhaustiveness).value.scrutineeType != scrutineeType ||
      !ZC_ASSERT_NONNULL(exhaustiveness).value.missingConstructors.empty()) {
    return {};
  }

  const auto node = output.allocNode(source);
  if (!isExpression) activeControlTargets.add(source);
  const auto scrutinee = expression(scrutineeSource);
  if (!scrutinee.isValid()) return {};
  zc::Vector<HirMatchArm> arms(armSources.size);
  HirNodeId defaultArm;
  for (const auto armSource : tree.list(armSources)) {
    const auto patternSource = child(
        armSource, isExpression ? ast::kMatchArmExprPatternWord : ast::kMatchArmStmtPatternWord);
    const auto guardSource =
        child(armSource, isExpression ? ast::kMatchArmExprGuardWord : ast::kMatchArmStmtGuardWord);
    const auto bodySource =
        child(armSource, isExpression ? ast::kMatchArmExprBodyWord : ast::kMatchArmStmtBodyWord);
    if (!tree.contains(patternSource) || !tree.contains(bodySource) || defaultArm.isValid())
      return {};
    const bool isDefault = context.bound.parsedModule().retainedTokenSpan(
                               armSource, 0, SyntaxKind::DefaultKeyword) != zc::none;
    auto pattern = matchPattern(patternSource, scrutineeType, false);
    if (pattern == zc::none) return {};
    HirNodeId guard;
    if (guardSource) {
      if (!isBoolSemanticType(context.checkedTypes, nodeType(guardSource))) return {};
      guard = expression(guardSource);
      if (!guard.isValid() || isDefault) return {};
    }
    if (isExpression && nodeType(bodySource) != resultType) return {};
    const auto body = isExpression ? expression(bodySource) : block(bodySource);
    if (!body.isValid()) return {};
    if (isDefault) {
      defaultArm = body;
    } else {
      arms.add(HirMatchArm{zc::mv(ZC_ASSERT_NONNULL(pattern)), guard, body});
    }
  }
  if (isExpression) {
    output.add(HirMatchExpression{node, scrutinee, scrutineeType, zc::mv(arms), defaultArm,
                                  resultType, span(source)});
  } else {
    activeControlTargets.removeLast();
    output.add(
        HirMatchStatement{node, scrutinee, scrutineeType, zc::mv(arms), defaultArm, span(source)});
  }
  return node;
}

}  // namespace zomlang::compiler::hir::detail
