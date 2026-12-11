// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/hir/hir-graph.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-node-table.h"
#include "zc/core/map.h"

namespace zomlang::compiler::hir::detail {

namespace {

using checker::signature::EnumVariantSignature;
using checker::signature::NominalSignature;
using checker::signature::SemanticSignature;
using checker::signature::ValueSignature;
using identity::DefinitionKind;
using type::semantic::NominalTypeData;
using type::semantic::PrimitiveKind;
using type::semantic::TupleTypeData;
using type::semantic::TypeSubstitution;

using SignatureIndex = zc::HashMap<identity::DefId, const SemanticSignature&>;

bool literalMatchesType(const HirMatchPattern& pattern, const type::SemanticTypeStore& types) {
  const auto kind = primitiveKindOf(types, pattern.type);
  if (kind == zc::none) return false;
  const auto& value = ZC_ASSERT_NONNULL(pattern.value);
  if (kind == PrimitiveKind::Bool) return value.booleanValue() != zc::none;
  if (kind == PrimitiveKind::Char) return value.characterValue() != zc::none;
  const auto primitive = ZC_ASSERT_NONNULL(kind);
  return primitive >= PrimitiveKind::I8 && primitive <= PrimitiveKind::Usize &&
         value.integerValue() != zc::none;
}

bool verifyPattern(const HirMatchPattern& pattern, const ir::SourceFileTable& sources,
                   const type::SemanticTypeStore& types, bool irrefutable) {
  using Kind = HirMatchPatternKind;
  const bool isNominal = pattern.kind == Kind::Struct || pattern.kind == Kind::Enum;
  if (!sources.contains(pattern.sourceSpan) || !typeExists(pattern.type, types) ||
      pattern.local.isValid() != (pattern.kind == Kind::Binding) ||
      (pattern.mutableBinding && pattern.kind != Kind::Binding) ||
      (pattern.value != zc::none) !=
          (pattern.kind == Kind::Literal || pattern.kind == Kind::Enum) ||
      pattern.definition.isValid() != isNominal ||
      pattern.variant.isValid() != (pattern.kind == Kind::Enum) ||
      pattern.tagType.isValid() != (pattern.kind == Kind::Enum)) {
    return false;
  }
  switch (pattern.kind) {
    case Kind::Wildcard:
    case Kind::Binding:
      return pattern.children.empty();
    case Kind::Literal:
      return !irrefutable && pattern.children.empty() && literalMatchesType(pattern, types);
    case Kind::Tuple: {
      const auto tuple = hirType<TupleTypeData>(types, pattern.type);
      if (tuple == zc::none) return false;
      const auto& elements = ZC_ASSERT_NONNULL(tuple).elements;
      if (elements.size() != pattern.children.size()) return false;
      for (size_t index = 0; index < elements.size(); ++index) {
        const auto& child = pattern.children[index];
        if (child.index != index || child.field.isValid() || child.type != elements[index] ||
            !verifyPattern(child, sources, types, irrefutable)) {
          return false;
        }
      }
      return true;
    }
    case Kind::Struct:
    case Kind::Enum: {
      if (irrefutable) return false;
      const auto nominal = hirType<NominalTypeData>(types, pattern.type);
      if (nominal == zc::none || ZC_ASSERT_NONNULL(nominal).definition != pattern.definition ||
          type::semantic::containsOpenType(types, pattern.type)) {
        return false;
      }
      if (pattern.kind == Kind::Enum &&
          (!isI32SemanticType(types, pattern.tagType) ||
           ZC_ASSERT_NONNULL(pattern.value).integerValue() == zc::none)) {
        return false;
      }
      for (const auto& child : pattern.children) {
        if (!child.field.isValid() || !verifyPattern(child, sources, types, irrefutable)) {
          return false;
        }
      }
      return true;
    }
  }
  return false;
}

bool verifyFields(const HirMatchPattern& pattern, const NominalSignature& nominal,
                  const SignatureIndex& signatures, const type::SemanticTypeStore& types,
                  zc::ArrayPtr<const TypeSubstitution> substitutions) {
  zc::HashSet<uint32_t> visited;
  for (const auto& child : pattern.children) {
    if (child.index >= nominal.declaredFields.size() ||
        child.field != nominal.declaredFields[child.index] || visited.contains(child.index)) {
      return false;
    }
    visited.insert(child.index);
    const auto member = signatures.find(child.field);
    if (member == zc::none) return false;
    const auto& field = ZC_ASSERT_NONNULL(member);
    const auto& payload = field.payload.variant();
    if (field.definitionKind != DefinitionKind::Field || !payload.is<ValueSignature>() ||
        type::semantic::findSubstitutedType(types, payload.get<ValueSignature>().type,
                                            substitutions) != child.type) {
      return false;
    }
  }
  return true;
}

bool verifyVariant(const HirMatchPattern& pattern, const NominalSignature& nominal,
                   const SignatureIndex& signatures, const type::SemanticTypeStore& types,
                   zc::ArrayPtr<const TypeSubstitution> substitutions) {
  bool ownedVariant = false;
  for (const auto variant : nominal.variants) ownedVariant |= variant == pattern.variant;
  if (!ownedVariant) return false;
  const auto found = signatures.find(pattern.variant);
  if (found == zc::none) return false;
  const auto& signature = ZC_ASSERT_NONNULL(found);
  const auto& payload = signature.payload.variant();
  if (signature.definitionKind != DefinitionKind::EnumVariant ||
      !payload.is<EnumVariantSignature>()) {
    return false;
  }
  const auto& variant = payload.get<EnumVariantSignature>();
  const auto& discriminant = variant.discriminant.value;
  const auto& value = ZC_ASSERT_NONNULL(ZC_ASSERT_NONNULL(pattern.value).integerValue());
  if (value.sign != discriminant.sign ||
      value.magnitude.asPtr() != discriminant.magnitude.asPtr() ||
      variant.payload.size() != pattern.children.size()) {
    return false;
  }
  for (size_t index = 0; index < variant.payload.size(); ++index) {
    const auto& child = pattern.children[index];
    if (child.index != index + 1 || child.field != pattern.definition ||
        type::semantic::findSubstitutedType(types, variant.payload[index], substitutions) !=
            child.type) {
      return false;
    }
  }
  return true;
}

bool verifyPatternSignature(const HirMatchPattern& pattern, const SignatureIndex& signatures,
                            const checker::CheckerIdentityAuthority& identities,
                            const type::SemanticTypeStore& types) {
  if (pattern.definition.isValid()) {
    const bool isEnum = pattern.kind == HirMatchPatternKind::Enum;
    const auto found = signatures.find(pattern.definition);
    if (found == zc::none) return false;
    const auto& signature = ZC_ASSERT_NONNULL(found);
    const auto& payload = signature.payload.variant();
    if (signature.definitionKind != (isEnum ? DefinitionKind::Enum : DefinitionKind::Struct) ||
        !payload.is<NominalSignature>()) {
      return false;
    }
    const auto& nominal = payload.get<NominalSignature>();
    const auto subject = hirType<NominalTypeData>(types, pattern.type);
    zc::Vector<TypeSubstitution> substitutions;
    if (subject == zc::none ||
        !checker::signature::nominalTypeSubstitutions(identities, pattern.definition, nominal,
                                                      ZC_ASSERT_NONNULL(subject), substitutions)) {
      return false;
    }
    if (isEnum ? !verifyVariant(pattern, nominal, signatures, types, substitutions.asPtr())
               : !verifyFields(pattern, nominal, signatures, types, substitutions.asPtr())) {
      return false;
    }
  }
  for (const auto& child : pattern.children) {
    if (!verifyPatternSignature(child, signatures, identities, types)) return false;
  }
  return true;
}

template <typename Match>
zc::Maybe<uint32_t> verifyMatches(zc::ArrayPtr<const Match> matches, const HirNodeBuilder& builder,
                                  const checker::checked::VerifiedCheckedFacts& checked,
                                  const SignatureIndex& signatures,
                                  const checker::CheckerIdentityAuthority& identities,
                                  const type::SemanticTypeStore& types, const ast::Tree& tree) {
  for (const auto& match : matches) {
    constexpr bool expression = requires { match.type; };
    const auto source = builder.sourceNodes[match.node.ordinal() - 1];
    const auto exhaustiveness = checked.exhaustiveness().entryFor(source);
    if (!tree.contains(source) || exhaustiveness == zc::none ||
        tree.node(source).kind !=
            (expression ? ast::SyntaxKind::MatchExpr : ast::SyntaxKind::MatchStmt) ||
        ZC_ASSERT_NONNULL(exhaustiveness).value.scrutineeType != match.scrutineeType ||
        !ZC_ASSERT_NONNULL(exhaustiveness).value.missingConstructors.empty()) {
      return match.node.ordinal();
    }
    const auto& words = tree.node(source).payload.words;
    const ast::NodeList arms{
        words[expression ? ast::kMatchExprArmsFirstWord : ast::kMatchStmtArmsFirstWord],
        words[expression ? ast::kMatchExprArmsSizeWord : ast::kMatchStmtArmsSizeWord]};
    if (!tree.contains(arms) ||
        arms.size != match.arms.size() + unsigned(match.defaultArm.isValid())) {
      return match.node.ordinal();
    }
    if (match.defaultArm.isValid()) {
      const auto& last = tree.node(tree.list(arms).back());
      const ast::NodeId pattern(last.payload.words[expression ? ast::kMatchArmExprPatternWord
                                                              : ast::kMatchArmStmtPatternWord]);
      if (!tree.contains(pattern) || tree.node(pattern).kind != ast::SyntaxKind::WildcardPattern ||
          tree.node(pattern).range.getStart() != last.range.getStart()) {
        return match.node.ordinal();
      }
    }
    for (size_t index = 0; index < match.arms.size(); ++index) {
      const auto& arm = match.arms[index];
      const auto& syntax = tree.node(tree.list(arms)[index]);
      const ast::NodeId guard(syntax.payload.words[expression ? ast::kMatchArmExprGuardWord
                                                              : ast::kMatchArmStmtGuardWord]);
      if (arm.guard.isValid() != tree.contains(guard)) return match.node.ordinal();
      if (!verifyPatternSignature(arm.pattern, signatures, identities, types))
        return match.node.ordinal();
    }
  }
  return zc::none;
}

}  // namespace

bool verifyHirPatternShape(const HirMatchPattern& pattern, identity::SemanticTypeId expected,
                           const ir::SourceFileTable& sources, const type::SemanticTypeStore& types,
                           bool irrefutable) {
  return !pattern.field.isValid() && pattern.index == 0 && pattern.type == expected &&
         verifyPattern(pattern, sources, types, irrefutable);
}

zc::Maybe<uint32_t> verifyHirMatchAuthority(
    const HirNodeBuilder& builder, const checker::checked::VerifiedCheckedFacts& checked,
    zc::ArrayPtr<const SemanticSignature> local,
    const checker::module_interface::AuthorizedSignatureBundle& visible,
    const checker::CheckerIdentityAuthority& identities, const type::SemanticTypeStore& types,
    const ast::Tree& tree) {
  const auto& table = builder.table;
  if (table.matchStatements().size() == 0 && table.matchExpressions().size() == 0) return zc::none;
  SignatureIndex signatures;
  for (const auto& signature : local) signatures.insert(signature.definition, signature);
  const auto addVisible = [&](zc::ArrayPtr<const SemanticSignature> records) {
    for (const auto& signature : records) {
      if (signatures.find(signature.definition) == zc::none) {
        signatures.insert(signature.definition, signature);
      }
    }
  };
  addVisible(visible.definitions.asPtr());
  addVisible(visible.supportDefinitions.asPtr());
  ZC_IF_SOME(invalid, verifyMatches(table.matchStatements(), builder, checked, signatures,
                                    identities, types, tree)) {
    return invalid;
  }
  return verifyMatches(table.matchExpressions(), builder, checked, signatures, identities, types,
                       tree);
}

}  // namespace zomlang::compiler::hir::detail
