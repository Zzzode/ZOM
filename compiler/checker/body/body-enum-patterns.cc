// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/facts/nominal-substitution.h"

namespace zomlang::compiler::checker::body::detail {

namespace {

/// \brief Finds a struct or class declaration this module that carries \p name.
///
/// Both kinds have members but no variants, so a variant path qualified by one
/// of them names a member that does not exist. Every other declaration kind is
/// left to the caller, because a type alias, a type parameter, or an interface
/// can carry a variant path a later slice will resolve.
zc::Maybe<identity::DefId> nonEnumMemberOwner(const BodyCheckingInput& input, zc::StringPtr name) {
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    const auto kind = definition.record.kind();
    if (kind != identity::DefinitionKind::Struct && kind != identity::DefinitionKind::Class) {
      continue;
    }
    if (definition.record.name() != name) continue;
    return zc::Maybe<identity::DefId>(definition.definition);
  }
  return zc::none;
}

}  // namespace

zc::Maybe<const signature::SemanticSignature&> patternDefinitionSignature(
    const BodyCheckingInput& input, identity::DefId definition) {
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition == definition) return signature;
  }
  return importedDefinitionSignature(input, definition);
}

zc::Maybe<zc::Vector<identity::SemanticTypeId>> specializeEnumPatternPayload(
    const BodyCheckingInput& input, const type::semantic::NominalTypeData& subject,
    const signature::EnumVariantSignature& variant) {
  const auto semanticSignature = patternDefinitionSignature(input, subject.definition);
  if (semanticSignature == zc::none ||
      !ZC_ASSERT_NONNULL(semanticSignature).payload.variant().is<signature::NominalSignature>()) {
    return zc::none;
  }
  const auto& nominal =
      ZC_ASSERT_NONNULL(semanticSignature).payload.variant().get<signature::NominalSignature>();
  zc::Vector<type::semantic::TypeSubstitution> substitutions;
  if (!signature::nominalTypeSubstitutions(input.identities, subject.definition, nominal, subject,
                                           substitutions)) {
    return zc::none;
  }
  zc::Vector<identity::SemanticTypeId> results(variant.payload.size());
  for (const auto field : variant.payload) {
    if (substitutions.empty()) {
      results.add(field);
    } else {
      auto substituted =
          type::semantic::substituteType(input.semanticTypes, field, substitutions.asPtr());
      if (!substituted.is<identity::SemanticTypeId>()) return zc::none;
      results.add(substituted.get<identity::SemanticTypeId>());
    }
  }
  return results;
}

/// \brief Resolves an enum variant pattern `Enum::Variant` in a match arm.
///
/// The ModulePath must have exactly two segments: the enum name and the
/// variant name. The binder produces no node binding for those segments, so the
/// enum is resolved by name: first among this module's declarations, then among
/// the published nominal signatures of the modules this one imported. The
/// variant is resolved through the enum's nominal signature, and its
/// discriminant is the value the declaring module published with that
/// variant's signature: the written literal when declared, otherwise its
/// zero-based source index.
EnumPatternResolution resolveEnumPatternVariant(const BodyCheckingInput& input,
                                                ast::NodeId patternNode,
                                                identity::SemanticTypeId expectedType) {
  EnumPatternResolution resolution;
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(patternNode) || tree.node(patternNode).kind != ast::SyntaxKind::EnumPattern) {
    return resolution;
  }
  const ast::NodeId path(tree.node(patternNode).payload.words[ast::kEnumPatternPathWord]);
  if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::ModulePath) {
    return resolution;
  }
  const ast::IdentList segments{tree.node(path).payload.words[ast::kModulePathSegmentsFirstWord],
                                tree.node(path).payload.words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size != 2) { return resolution; }
  const auto segmentIds = tree.identList(segments);
  const auto enumName = tree.ident(segmentIds[0]);
  const auto variantName = tree.ident(segmentIds[1]);
  zc::Maybe<identity::DefId> enumDefId;
  // Set when the qualifier names a declaration that is not an enum, which tells
  // the miss apart from a name that appears nowhere.
  bool qualifierNamedByOtherDeclaration = false;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.record.name() != enumName) continue;
    if (definition.record.kind() != identity::DefinitionKind::Enum) {
      qualifierNamedByOtherDeclaration = true;
      continue;
    }
    if (enumDefId != zc::none) {
      resolution.miss = EnumPatternMiss::kAmbiguousQualifier;
      return resolution;
    }
    enumDefId = definition.definition;
  }
  if (enumDefId == zc::none) {
    // The enum may live in another module. The binder binds no path segment of
    // a pattern, so the only authority for a foreign enum name is the
    // requester's verified imported surface: a published nominal signature of a
    // module this module imported. Two such modules make the name ambiguous.
    for (const auto& module : input.importedSignatures.modules()) {
      for (const auto& signature : module.lookupDefinitions()) {
        if (!signature.payload.variant().is<signature::NominalSignature>()) continue;
        auto record = input.identities.definition(signature.definition);
        if (record == zc::none) return resolution;
        bool matches = false;
        ZC_IF_SOME(entry, record) {
          matches = entry.record().name() == enumName;
          // Only an enum of that name is a candidate for the variant lookup; a
          // nominal of another kind only proves the name exists.
          qualifierNamedByOtherDeclaration =
              qualifierNamedByOtherDeclaration ||
              (matches && entry.record().kind() != identity::DefinitionKind::Enum);
        }
        if (!matches) continue;
        if (ZC_ASSERT_NONNULL(record).record().kind() != identity::DefinitionKind::Enum) continue;
        if (enumDefId != zc::none) {
          resolution.miss = EnumPatternMiss::kAmbiguousQualifier;
          return resolution;
        }
        enumDefId = signature.definition;
      }
    }
  }
  if (enumDefId == zc::none) {
    // A qualifier that names a struct or class has members but no variants, so
    // the arm names a member that does not exist and the diagnostic can state
    // that precisely. Any other declaration kind may legitimately carry the
    // variant path a later slice resolves, so it is a capability gap: claiming
    // the name is unknown would be false.
    if (qualifierNamedByOtherDeclaration) {
      ZC_IF_SOME(memberOwner, nonEnumMemberOwner(input, enumName)) {
        ZC_IF_SOME(enumType, internEnumNominalType(input, memberOwner)) {
          auto name = identity::SemanticIdentifier::fromSource(variantName);
          ZC_IF_SOME(offending, name) {
            resolution.miss = EnumPatternMiss::kUnknownMember;
            resolution.name = zc::Maybe<identity::SemanticIdentifier>(zc::mv(offending));
            resolution.enumType = zc::Maybe<identity::SemanticTypeId>(enumType);
            return resolution;
          }
        }
      }
      // Either the qualifier names a kind this slice cannot analyse, or the
      // member-owner type does not intern. Both are declined, not faulted.
      resolution.miss = EnumPatternMiss::kNonEnumQualifier;
      return resolution;
    }
    // Nothing in scope carries the name, so the qualifier is a source error the
    // user can fix rather than a disagreement between resolved facts.
    auto name = identity::SemanticIdentifier::fromSource(enumName);
    ZC_IF_SOME(offending, name) {
      resolution.miss = EnumPatternMiss::kUnknownQualifier;
      resolution.name = zc::Maybe<identity::SemanticIdentifier>(zc::mv(offending));
    }
    return resolution;
  }
  const auto signature = patternDefinitionSignature(input, ZC_ASSERT_NONNULL(enumDefId));
  if (signature == zc::none ||
      !ZC_ASSERT_NONNULL(signature).payload.variant().is<signature::NominalSignature>()) {
    return resolution;
  }
  const auto& nominalSignature =
      ZC_ASSERT_NONNULL(signature).payload.variant().get<signature::NominalSignature>();
  zc::Maybe<identity::DefId> variant;
  for (const auto candidate : nominalSignature.variants) {
    auto record = input.identities.definition(candidate);
    if (record == zc::none) return resolution;
    bool matches = false;
    ZC_IF_SOME(entry, record) {
      matches = entry.record().kind() == identity::DefinitionKind::EnumVariant &&
                entry.record().name() == variantName;
    }
    if (!matches) continue;
    if (variant != zc::none) return resolution;
    variant = candidate;
  }
  if (variant == zc::none) {
    // The enum resolved and declares no such variant. Naming the member and the
    // enum needs the enum's closed nominal type, so the miss is only a source
    // error when that type interns; otherwise it stays on the invariant.
    ZC_IF_SOME(enumType, internEnumNominalType(input, ZC_ASSERT_NONNULL(enumDefId))) {
      auto name = identity::SemanticIdentifier::fromSource(variantName);
      ZC_IF_SOME(offending, name) {
        resolution.miss = EnumPatternMiss::kUnknownMember;
        resolution.name = zc::Maybe<identity::SemanticIdentifier>(zc::mv(offending));
        resolution.enumType = zc::Maybe<identity::SemanticTypeId>(enumType);
      }
    }
    return resolution;
  }
  const auto signedVariant = patternDefinitionSignature(input, ZC_ASSERT_NONNULL(variant));
  if (signedVariant == zc::none ||
      !ZC_ASSERT_NONNULL(signedVariant).payload.variant().is<signature::EnumVariantSignature>()) {
    return resolution;
  }
  const auto& signedPayload =
      ZC_ASSERT_NONNULL(signedVariant).payload.variant().get<signature::EnumVariantSignature>();
  const auto discriminant = resolvedVariantDiscriminant(signedPayload.discriminant);
  if (discriminant == zc::none) return resolution;

  ZC_IF_SOME(expectedData, lookupTypeData(input, expectedType)) {
    if (expectedData.is<type::semantic::NominalTypeData>()) {
      const auto& nominal = expectedData.get<type::semantic::NominalTypeData>();
      if (nominal.definition == ZC_ASSERT_NONNULL(enumDefId)) {
        ZC_IF_SOME(payload, specializeEnumPatternPayload(input, nominal, signedPayload)) {
          resolution.shape =
              EnumVariantValueShape{expectedType, ZC_ASSERT_NONNULL(variant),
                                    ZC_ASSERT_NONNULL(discriminant), zc::mv(payload)};
        }
        return resolution;
      }
    }
  }
  ZC_IF_SOME(enumType, internEnumNominalType(input, ZC_ASSERT_NONNULL(enumDefId))) {
    resolution.shape = EnumVariantValueShape{
        enumType, ZC_ASSERT_NONNULL(variant), ZC_ASSERT_NONNULL(discriminant), {}};
  }
  return resolution;
}

}  // namespace zomlang::compiler::checker::body::detail
