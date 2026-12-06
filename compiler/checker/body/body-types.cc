// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/inference/inference-recovery-context.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::body::detail {

/// \brief Builds the zero-argument nominal data naming a closed nominal
/// definition. Used by the `this` and destructor field shapes, whose method
/// and destructor receivers stay on the closed-nominal capability rails.
type::semantic::NominalTypeData closedNominalData(identity::DefId definition) {
  return type::semantic::NominalTypeData{definition, zc::Vector<identity::SemanticTypeId>{}};
}

/// \brief Interns the parametric self type of a generic nominal: one
/// `TypeParameter` argument per declared generic parameter, in declaration
/// order. A method body reasons over these open type variables; a closed
/// nominal has no parameters and collapses to the zero-argument nominal.
zc::Maybe<identity::SemanticTypeId> parametricSelfType(const BodyCheckingInput& input,
                                                       identity::DefId ownerDefinition) {
  const signature::NominalSignature* nominalSignature = nullptr;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ownerDefinition ||
        !signature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    if (nominalSignature != nullptr) { return zc::none; }
    nominalSignature = &signature.payload.variant().get<signature::NominalSignature>();
  }
  if (nominalSignature == nullptr) { return zc::none; }
  zc::Vector<identity::SemanticTypeId> arguments;
  for (const auto& generic : nominalSignature->genericParameters) {
    auto admitted = input.semanticTypes.canonicalizeClosed(
        type::semantic::TypeData(type::semantic::TypeParameterTypeData{generic.parameter.clone()}));
    if (!admitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
    auto interned =
        input.semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
    if (!interned.is<type::SemanticTypeInterned>()) { return zc::none; }
    arguments.add(interned.get<type::SemanticTypeInterned>().id);
  }
  auto selfAdmitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::NominalTypeData{ownerDefinition, zc::mv(arguments)}));
  if (!selfAdmitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto selfInterned =
      input.semanticTypes.intern(zc::mv(selfAdmitted).get<type::semantic::CanonicalTypeData>());
  if (!selfInterned.is<type::SemanticTypeInterned>()) { return zc::none; }
  return selfInterned.get<type::SemanticTypeInterned>().id;
}

zc::Maybe<NominalFieldShape> nominalFieldShape(const BodyCheckingInput& input,
                                               const type::semantic::NominalTypeData& instantiated,
                                               zc::StringPtr propertyName) {
  zc::Maybe<identity::DefId> field;
  const signature::NominalSignature* nominalSignature = nullptr;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != instantiated.definition ||
        !signature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    if (nominalSignature != nullptr) return zc::none;
    nominalSignature = &signature.payload.variant().get<signature::NominalSignature>();
    for (const auto candidate : nominalSignature->fields) {
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition != candidate || definition.record.name() != propertyName) {
          continue;
        }
        if (field != zc::none) return zc::none;
        field = candidate;
      }
    }
  }
  if (field == zc::none || nominalSignature == nullptr) return zc::none;

  zc::Maybe<identity::SemanticTypeId> fieldType;
  bool fieldMutable = false;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(field) ||
        !signature.payload.variant().is<signature::ValueSignature>() ||
        !signature.scope.variant().is<signature::MemberSignatureScope>()) {
      continue;
    }
    const auto& scope = signature.scope.variant().get<signature::MemberSignatureScope>();
    if (scope.owner != instantiated.definition || fieldType != zc::none) return zc::none;
    const auto& value = signature.payload.variant().get<signature::ValueSignature>();
    fieldType = value.type;
    fieldMutable = value.mutability == signature::Mutability::Mutable;
  }
  ZC_IF_SOME(definition, field) {
    ZC_IF_SOME(declaredType, fieldType) {
      // A closed nominal carries zero parameters and zero arguments, so the
      // substitution list is empty and substituteType re-interns the declared
      // field type to its original id. A ground generic instantiation maps each
      // parameter positionally to its argument and yields the substituted type.
      zc::Vector<type::semantic::TypeSubstitution> substitutions;
      if (!signature::nominalTypeSubstitutions(input.identities, instantiated.definition,
                                               *nominalSignature, instantiated, substitutions)) {
        return zc::none;
      }
      // A method body resolves `this.field` against the open parametric self,
      // whose argument at each position is that same declared type parameter;
      // that produces an identity binding (T -> T) which the substitution walker
      // would expand into itself forever. An identity binding changes nothing,
      // so drop it and let the open declared type stand. A ground instantiation
      // never has a type-parameter argument, so no ground binding is removed.
      zc::Vector<type::semantic::TypeSubstitution> effectiveSubstitutions;
      for (const auto& mapping : substitutions) {
        auto argumentLookup = input.semanticTypes.get(mapping.argument);
        if (argumentLookup.is<type::SemanticTypeLookup>()) {
          const auto& argumentData = argumentLookup.get<type::SemanticTypeLookup>().data();
          if (argumentData.is<type::semantic::TypeParameterTypeData>() &&
              argumentData.get<type::semantic::TypeParameterTypeData>().parameter ==
                  mapping.parameter) {
            continue;
          }
        }
        effectiveSubstitutions.add(
            type::semantic::TypeSubstitution{mapping.parameter.clone(), mapping.argument});
      }
      auto substituted = type::semantic::substituteType(input.semanticTypes, declaredType,
                                                        effectiveSubstitutions.asPtr());
      if (!substituted.template is<identity::SemanticTypeId>()) return zc::none;
      return NominalFieldShape{definition, substituted.template get<identity::SemanticTypeId>(),
                               fieldMutable};
    }
  }
  return zc::none;
}

/// \brief Reads a variant's resolved discriminant as the u64 this slice admits.
///
/// The declaring module resolved it: a written value for `A = 10`, the
/// zero-based source order otherwise. A value that is negative or wider than
/// u64 is outside the admitted slice and declines the shape.
zc::Maybe<uint64_t> resolvedVariantDiscriminant(
    const signature::EnumVariantDiscriminant& discriminant) {
  if (discriminant.value.magnitude.size() > 8 ||
      discriminant.value.sign != signature::IntegerSign::NonNegative) {
    return zc::none;
  }
  uint64_t value = 0;
  for (const uint8_t byte : discriminant.value.magnitude.asPtr()) { value = (value << 8) | byte; }
  return value;
}

/// \brief Resolves a definition's signature from the requester's imported view.
///
/// A definition the requester imported by name belongs to the module's lookup
/// surface; a definition reached only through another published signature (an
/// enum variant, a field) belongs to its support surface. Both are published
/// facts of the imported module, so a cross-module reference must consult both
/// before concluding the definition is unpublished.
zc::Maybe<const signature::SemanticSignature&> importedDefinitionSignature(
    const BodyCheckingInput& input, identity::DefId definition) {
  ZC_IF_SOME(value, input.importedSignatures.lookupDefinition(definition)) { return value; }
  return input.importedSignatures.supportDefinition(definition);
}

/// \brief Interns the closed nominal type of a resolved enum definition.
///
/// Returns none when the semantic type store cannot canonicalize the nominal
/// type, which leaves every caller on the checker invariant.
zc::Maybe<identity::SemanticTypeId> internEnumNominalType(const BodyCheckingInput& input,
                                                          identity::DefId enumDefinition) {
  auto admitted = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::NominalTypeData{enumDefinition, {}}));
  if (!admitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return zc::Maybe<identity::SemanticTypeId>(interned.get<type::SemanticTypeInterned>().id);
}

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

/// \brief Resolves a qualified enum variant access `Enum::Variant`. The base
/// identifier must resolve to an enum definition and the member must name a
/// unit variant (empty payload) of that enum. The enum type is interned as a
/// closed nominal type.
zc::Maybe<EnumVariantValueShape> enumVariantValueShape(const BodyCheckingInput& input,
                                                       ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Qualified) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto baseDefinition = resolvedDefinition(input.boundModule.bindings(), object);
  if (baseDefinition == zc::none) return zc::none;
  const auto enumDefId = ZC_ASSERT_NONNULL(baseDefinition);
  // The enum may live in another module. Its kind, its variant identities, and
  // each variant's resolved discriminant come from the session-wide identity
  // authority and the requester's verified imported view, never from a local
  // declaration scan, which sees only this module's definitions.
  auto enumRecord = input.identities.definition(enumDefId);
  if (enumRecord == zc::none) return zc::none;
  bool baseIsEnum = false;
  ZC_IF_SOME(record, enumRecord) {
    baseIsEnum = record.record().kind() == identity::DefinitionKind::Enum;
  }
  if (!baseIsEnum) return zc::none;
  const auto propertyName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<const signature::NominalSignature&> nominalSignature;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != enumDefId ||
        !signature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    if (nominalSignature != zc::none) return zc::none;
    nominalSignature = signature.payload.variant().get<signature::NominalSignature>();
  }
  if (nominalSignature == zc::none) {
    ZC_IF_SOME(imported, importedDefinitionSignature(input, enumDefId)) {
      if (!imported.payload.variant().is<signature::NominalSignature>()) return zc::none;
      nominalSignature = imported.payload.variant().get<signature::NominalSignature>();
    }
  }
  if (nominalSignature == zc::none) return zc::none;
  zc::Maybe<identity::DefId> variant;
  ZC_IF_SOME(nominal, nominalSignature) {
    for (const auto candidate : nominal.variants) {
      auto candidateRecord = input.identities.definition(candidate);
      if (candidateRecord == zc::none) return zc::none;
      ZC_IF_SOME(entry, candidateRecord) {
        if (entry.record().name() != propertyName) continue;
        if (entry.record().kind() != identity::DefinitionKind::EnumVariant) return zc::none;
        if (variant != zc::none) return zc::none;
        variant = candidate;
      }
    }
  }
  if (variant == zc::none) return zc::none;
  // A unit variant (empty payload) is the only admitted shape in this slice,
  // and its discriminant is the value the declaring module resolved: the
  // written literal for `Red = 10`, the zero-based source order otherwise. The
  // canonical variant list is sorted by identity digest, so the source order is
  // not recoverable here and must not be guessed.
  zc::Maybe<uint64_t> discriminantValue;
  auto takeVariantSignature = [&](const signature::EnumVariantSignature& variantSignature) -> bool {
    if (variantSignature.payload.size() != 0) return false;
    auto resolved = resolvedVariantDiscriminant(variantSignature.discriminant);
    if (resolved == zc::none) return false;
    if (discriminantValue != zc::none) return false;
    discriminantValue = ZC_ASSERT_NONNULL(resolved);
    return true;
  };
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(variant) ||
        !signature.payload.variant().is<signature::EnumVariantSignature>()) {
      continue;
    }
    if (!takeVariantSignature(signature.payload.variant().get<signature::EnumVariantSignature>())) {
      return zc::none;
    }
  }
  if (discriminantValue == zc::none) {
    ZC_IF_SOME(imported, importedDefinitionSignature(input, ZC_ASSERT_NONNULL(variant))) {
      if (!imported.payload.variant().is<signature::EnumVariantSignature>()) return zc::none;
      if (!takeVariantSignature(
              imported.payload.variant().get<signature::EnumVariantSignature>())) {
        return zc::none;
      }
    }
  }
  if (discriminantValue == zc::none) return zc::none;
  uint64_t discriminant = 0;
  ZC_IF_SOME(value, discriminantValue) { discriminant = value; }
  ZC_IF_SOME(enumType, internEnumNominalType(input, enumDefId)) {
    return EnumVariantValueShape{enumType, ZC_ASSERT_NONNULL(variant), discriminant, {}};
  }
  return zc::none;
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
                                                ast::NodeId patternNode) {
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
  bool enumIsLocal = true;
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
    enumIsLocal = false;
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
  // Find the variant by name in the enum's nominal signature. The variants
  // list is sorted by canonical digest, so the discriminant for a unit
  // variant without an explicit discriminant is its source declaration order,
  // not its index in the sorted list.
  zc::Maybe<const signature::NominalSignature&> nominalSignature;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(enumDefId) ||
        !signature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    if (nominalSignature != zc::none) return resolution;
    nominalSignature = signature.payload.variant().get<signature::NominalSignature>();
  }
  if (nominalSignature == zc::none) {
    ZC_IF_SOME(imported, importedDefinitionSignature(input, ZC_ASSERT_NONNULL(enumDefId))) {
      if (!imported.payload.variant().is<signature::NominalSignature>()) return resolution;
      nominalSignature = imported.payload.variant().get<signature::NominalSignature>();
    }
  }
  if (nominalSignature == zc::none) return resolution;
  zc::Maybe<identity::DefId> variant;
  uint64_t discriminant = 0;
  ZC_IF_SOME(nominal, nominalSignature) {
    for (const auto candidate : nominal.variants) {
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
  // A local enum resolves the source-order discriminant from its AST node. A
  // foreign enum takes the value its declaring module published with the
  // variant's signature, which the tail below reads.
  if (enumIsLocal) {
    for (const auto& definition : input.boundModule.definitions().definitions()) {
      if (definition.definition != ZC_ASSERT_NONNULL(enumDefId)) continue;
      const auto& enumNode = tree.node(definition.node);
      if (enumNode.kind != ast::SyntaxKind::EnumDeclaration) return resolution;
      const ast::NodeId variantListId(enumNode.payload.words[ast::kEnumDeclarationVariantsIdWord]);
      if (!tree.contains(variantListId)) return resolution;
      const auto& variantList = tree.node(variantListId);
      if (variantList.kind != ast::SyntaxKind::EnumVariantList) return resolution;
      const ast::NodeList variantNodes{
          variantList.payload.words[ast::kEnumVariantListVariantsFirstWord],
          variantList.payload.words[ast::kEnumVariantListVariantsSizeWord]};
      if (!tree.contains(variantNodes)) return resolution;
      bool found = false;
      for (size_t sourceIndex = 0; sourceIndex < variantNodes.size; ++sourceIndex) {
        const ast::NodeId variantNodeId = tree.list(variantNodes)[sourceIndex];
        if (!tree.contains(variantNodeId)) continue;
        const auto& variantNode = tree.node(variantNodeId);
        if (variantNode.kind != ast::SyntaxKind::UnitVariant &&
            variantNode.kind != ast::SyntaxKind::TupleVariant) {
          continue;
        }
        const auto variantNodeDef = input.boundModule.definitions().definitionAt(variantNodeId);
        if (variantNodeDef == zc::none) continue;
        if (ZC_ASSERT_NONNULL(variantNodeDef) != ZC_ASSERT_NONNULL(variant)) continue;
        discriminant = static_cast<uint64_t>(sourceIndex);
        found = true;
        break;
      }
      if (!found) return resolution;
      break;
    }
  }
  // Resolve the variant's payload field types and its resolved discriminant. A
  // local variant publishes its own signature; a foreign variant carries the
  // one its declaring module published.
  zc::Vector<identity::SemanticTypeId> payload;
  bool discriminantResolved = false;
  auto takeVariantSignature = [&](const signature::EnumVariantSignature& variantSignature) {
    for (const auto field : variantSignature.payload.asPtr()) { payload.add(field); }
    auto resolved = resolvedVariantDiscriminant(variantSignature.discriminant);
    if (resolved == zc::none) return false;
    discriminant = ZC_ASSERT_NONNULL(resolved);
    return true;
  };
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(variant) ||
        !signature.payload.variant().is<signature::EnumVariantSignature>()) {
      continue;
    }
    if (!takeVariantSignature(signature.payload.variant().get<signature::EnumVariantSignature>())) {
      return resolution;
    }
    discriminantResolved = true;
  }
  if (!discriminantResolved) {
    ZC_IF_SOME(imported, importedDefinitionSignature(input, ZC_ASSERT_NONNULL(variant))) {
      if (!imported.payload.variant().is<signature::EnumVariantSignature>()) return resolution;
      if (!takeVariantSignature(
              imported.payload.variant().get<signature::EnumVariantSignature>())) {
        return resolution;
      }
      discriminantResolved = true;
    }
  }
  if (!discriminantResolved) return resolution;
  ZC_IF_SOME(enumType, internEnumNominalType(input, ZC_ASSERT_NONNULL(enumDefId))) {
    resolution.shape =
        EnumVariantValueShape{enumType, ZC_ASSERT_NONNULL(variant), discriminant, zc::mv(payload)};
  }
  return resolution;
}

/// \brief True when an `EnumPattern` names its variant through a path longer
/// than the two segments (`Enum::Variant`) the variant resolver accepts.
///
/// The parser accepts any number of qualified segments, so `Inner::Color::Red`
/// is legal source the resolver cannot name. Separating that shape from a
/// two-segment path that failed to resolve keeps an unresolved or ambiguous
/// name on the missing-fact invariant while the over-qualified shape becomes a
/// capability gap.
bool enumPatternPathIsOverQualified(const ast::Tree& tree, ast::NodeId patternNode) {
  if (!tree.contains(patternNode) || tree.node(patternNode).kind != ast::SyntaxKind::EnumPattern) {
    return false;
  }
  const ast::NodeId path(tree.node(patternNode).payload.words[ast::kEnumPatternPathWord]);
  if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::ModulePath) { return false; }
  const ast::IdentList segments{tree.node(path).payload.words[ast::kModulePathSegmentsFirstWord],
                                tree.node(path).payload.words[ast::kModulePathSegmentsSizeWord]};
  return tree.contains(segments) && segments.size > 2;
}

/// \brief Resolves an enum tuple-variant construction `Enum::Variant(args)`.
/// The node must be a CallExpression whose callee is a qualified member access
/// naming a tuple variant (non-empty payload) of an enum definition. The enum
/// type is interned as a closed nominal type.
zc::Maybe<EnumVariantConstructionShape> enumVariantConstructionShape(const BodyCheckingInput& input,
                                                                     ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(node);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Qualified) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto baseDefinition = resolvedDefinition(input.boundModule.bindings(), object);
  if (baseDefinition == zc::none) return zc::none;
  const auto enumDefId = ZC_ASSERT_NONNULL(baseDefinition);
  bool baseIsEnum = false;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.definition == enumDefId) {
      baseIsEnum = definition.record.kind() == identity::DefinitionKind::Enum;
      break;
    }
  }
  if (!baseIsEnum) return zc::none;
  const auto propertyName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> variant;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != enumDefId ||
        !signature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    const auto& nominal = signature.payload.variant().get<signature::NominalSignature>();
    for (const auto candidate : nominal.variants) {
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition != candidate || definition.record.name() != propertyName) {
          continue;
        }
        if (definition.record.kind() != identity::DefinitionKind::EnumVariant) return zc::none;
        if (variant != zc::none) return zc::none;
        variant = candidate;
      }
    }
  }
  if (variant == zc::none) return zc::none;
  // A tuple variant (non-empty payload) is the admitted shape; a unit variant
  // has no constructor call and stays on the EnumVariantValue rail.
  zc::Vector<identity::SemanticTypeId> payload;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(variant) ||
        !signature.payload.variant().is<signature::EnumVariantSignature>()) {
      continue;
    }
    const auto& variantSignature =
        signature.payload.variant().get<signature::EnumVariantSignature>();
    if (variantSignature.payload.size() == 0) return zc::none;
    for (const auto field : variantSignature.payload.asPtr()) { payload.add(field); }
  }
  if (payload.size() == 0) return zc::none;
  // Resolve the source-order discriminant from the enum's AST node. The
  // variants list in the nominal signature is sorted by canonical digest, so
  // the discriminant without an explicit override is the variant's source
  // declaration order, not its index in the sorted list.
  uint64_t discriminant = 0;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.definition != enumDefId) continue;
    const auto& enumNode = tree.node(definition.node);
    if (enumNode.kind != ast::SyntaxKind::EnumDeclaration) return zc::none;
    const ast::NodeId variantListId(enumNode.payload.words[ast::kEnumDeclarationVariantsIdWord]);
    if (!tree.contains(variantListId)) return zc::none;
    const auto& variantList = tree.node(variantListId);
    if (variantList.kind != ast::SyntaxKind::EnumVariantList) return zc::none;
    const ast::NodeList variantNodes{
        variantList.payload.words[ast::kEnumVariantListVariantsFirstWord],
        variantList.payload.words[ast::kEnumVariantListVariantsSizeWord]};
    if (!tree.contains(variantNodes)) return zc::none;
    bool found = false;
    for (size_t sourceIndex = 0; sourceIndex < variantNodes.size; ++sourceIndex) {
      const ast::NodeId variantNodeId = tree.list(variantNodes)[sourceIndex];
      if (!tree.contains(variantNodeId)) continue;
      const auto& variantNode = tree.node(variantNodeId);
      if (variantNode.kind != ast::SyntaxKind::UnitVariant &&
          variantNode.kind != ast::SyntaxKind::TupleVariant) {
        continue;
      }
      const auto variantNodeDef = input.boundModule.definitions().definitionAt(variantNodeId);
      if (variantNodeDef == zc::none) continue;
      if (ZC_ASSERT_NONNULL(variantNodeDef) != ZC_ASSERT_NONNULL(variant)) continue;
      discriminant = static_cast<uint64_t>(sourceIndex);
      found = true;
      break;
    }
    if (!found) return zc::none;
    break;
  }
  // The variant signature carries the resolved discriminant: the written value
  // for `Ok = 10`, the zero-based source order otherwise.
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(variant) ||
        !signature.payload.variant().is<signature::EnumVariantSignature>()) {
      continue;
    }
    const auto& variantSignature =
        signature.payload.variant().get<signature::EnumVariantSignature>();
    auto resolved = resolvedVariantDiscriminant(variantSignature.discriminant);
    if (resolved == zc::none) return zc::none;
    discriminant = ZC_ASSERT_NONNULL(resolved);
  }
  auto admitted = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::NominalTypeData{enumDefId, {}}));
  if (!admitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return EnumVariantConstructionShape{interned.get<type::SemanticTypeInterned>().id, enumDefId,
                                      ZC_ASSERT_NONNULL(variant), discriminant, zc::mv(payload)};
}

zc::Maybe<OwnerLocalFieldShape> ownerLocalFieldShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), object);
  const auto receiverType = ownerLocalReferenceType(input, object, nodeTypes);
  if (binding == zc::none || receiverType == zc::none) return zc::none;

  auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverType));
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto& nominalType = typeData.get<type::semantic::NominalTypeData>();

  auto field = nominalFieldShape(
      input, nominalType,
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord])));
  if (field == zc::none) return zc::none;
  ZC_IF_SOME(local, binding) {
    ZC_IF_SOME(type, receiverType) {
      ZC_IF_SOME(member, field) {
        return OwnerLocalFieldShape{
            local, type, member.definition, member.type,
            member.mutableField && isMutableOwnerLocal(input.boundModule, object)};
      }
    }
  }
  ZC_UNREACHABLE
}

zc::Maybe<ParameterFieldShape> parameterFieldShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto parameter = resolvedCallableParameter(input.boundModule.bindings(), object);
  if (parameter == zc::none) return zc::none;
  auto receiverType = callableParameterReferenceType(input, object);
  if (receiverType == zc::none) return zc::none;

  auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverType));
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto& nominalType = typeData.get<type::semantic::NominalTypeData>();

  auto field = nominalFieldShape(
      input, nominalType,
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord])));
  if (field == zc::none) return zc::none;
  (void)nodeTypes;
  ZC_IF_SOME(param, parameter) {
    ZC_IF_SOME(type, receiverType) {
      ZC_IF_SOME(memberField, field) {
        return ParameterFieldShape{param, type, memberField.definition, memberField.type};
      }
    }
  }
  ZC_UNREACHABLE
}

/// \brief The impl head that owns a method definition supplied by a standalone
/// `impl` block, or none when the definition has no implementation owner.
zc::Maybe<identity::ImplId> enclosingImplementation(const BodyCheckingInput& input,
                                                    identity::DefId method) {
  ZC_IF_SOME(entry, input.boundModule.definitions().definition(method)) {
    for (const auto& owner : entry.record().owners()) {
      if (owner.kind() != identity::EnclosingStableOwnerKind::Implementation) { continue; }
      ZC_IF_SOME(key, owner.implKey()) {
        ZC_IF_SOME(impl, input.identities.implementation(key)) { return impl.handle(); }
      }
    }
  }
  return zc::none;
}

/// \brief Resolves the implicit receiver of the method enclosing a `this`
/// expression. Both a shared const receiver and a mutating mutable receiver are
/// accepted; the caller applies the slice-specific mode gate.
///
/// An inherent method names its owner through the member-signature scope. An
/// impl method's signature is module-scoped because its enclosing owner is an
/// impl rather than a definition, so its owner nominal is read from the self
/// type recorded on the verified impl head.
zc::Maybe<EnclosingMethodReceiver> enclosingMethodReceiver(const BodyCheckingInput& input,
                                                           ast::NodeId object) {
  const auto& tree = input.boundModule.tree();
  zc::Maybe<identity::CallableParameterId> receiverParameter;
  for (const auto& binding : input.boundModule.bindings().thisBindings()) {
    if (binding.expression != object) continue;
    if (receiverParameter != zc::none) { return zc::none; }
    receiverParameter = binding.binding.receiverParameter;
  }
  if (receiverParameter == zc::none) { return zc::none; }

  // The implicit receiver is declared with `Self` and is not part of the
  // callable parameter list. Resolve the enclosing method and its receiver from
  // the member-signature scope: the receiver key must name this parameter and
  // the referent is the scope's owner nominal.
  const auto& spans = input.boundModule.parsedModule();
  zc::Maybe<identity::SourceSpan> nodeSpan = spans.spanFor(tree.node(object).range);
  if (nodeSpan == zc::none) { return zc::none; }
  zc::Maybe<identity::DefId> methodDefinition;
  for (const auto& definition : input.boundModule.bindings().definitions()) {
    if (definition.kind != identity::DefinitionKind::Method ||
        !definition.site.value().is<binder::DeclarationDefinitionSite>()) {
      continue;
    }
    const ast::NodeId bodyNode =
        definition.site.value().get<binder::DeclarationDefinitionSite>().node;
    if (!tree.contains(bodyNode)) { continue; }
    auto bodySpan = spans.spanFor(tree.node(bodyNode).range);
    if (bodySpan == zc::none || nodeSpan == zc::none) { continue; }
    if (ZC_ASSERT_NONNULL(bodySpan).byteStart() <= ZC_ASSERT_NONNULL(nodeSpan).byteStart() &&
        ZC_ASSERT_NONNULL(nodeSpan).byteEnd() <= ZC_ASSERT_NONNULL(bodySpan).byteEnd()) {
      if (methodDefinition != zc::none) { return zc::none; }
      methodDefinition = definition.identity;
    }
  }
  if (methodDefinition == zc::none) { return zc::none; }

  auto receiverAuthority = input.identities.callableParameter(ZC_ASSERT_NONNULL(receiverParameter));
  if (receiverAuthority == zc::none) { return zc::none; }
  // The owner nominal of the enclosing method. An inherent method names it in
  // its member-signature scope; an impl method is module-scoped, so its owner is
  // the nominal self type recorded on the verified impl head.
  zc::Maybe<identity::DefId> ownerDefinition;
  zc::Maybe<identity::SemanticTypeId> ownerType;
  ZC_IF_SOME(impl, enclosingImplementation(input, ZC_ASSERT_NONNULL(methodDefinition))) {
    bool foundHead = false;
    for (const auto& head : input.coherence.implHeads()) {
      if (head.impl != impl) { continue; }
      foundHead = true;
      auto selfLookup = input.semanticTypes.get(head.selfType);
      if (!selfLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
      const auto& selfData = selfLookup.get<type::SemanticTypeLookup>().data();
      // A primitive self type (`impl I for str`) has no nominal field carrier
      // for a `this.<field>` projection, so it keeps its capability drain.
      if (!selfData.is<type::semantic::NominalTypeData>()) { return zc::none; }
      if (!selfData.get<type::semantic::NominalTypeData>().arguments.empty()) { return zc::none; }
      ownerType = head.selfType;
      ownerDefinition = selfData.get<type::semantic::NominalTypeData>().definition;
    }
    if (!foundHead) { return zc::none; }
  }
  zc::Maybe<identity::SemanticTypeId> receiverReferenceType;
  zc::Maybe<identity::SemanticTypeId> receiverType;
  bool receiverMutable = false;
  bool moveReceiver = false;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(methodDefinition)) { continue; }
    if (!signature.payload.variant().is<signature::CallableSignature>()) { continue; }
    const auto& callable = signature.payload.variant().get<signature::CallableSignature>();
    if (callable.receiver == zc::none || receiverType != zc::none) { return zc::none; }
    const auto& receiverSignature = ZC_ASSERT_NONNULL(callable.receiver);
    if ((receiverSignature.mode != signature::ReceiverMode::Shared &&
         receiverSignature.mode != signature::ReceiverMode::Mutable &&
         receiverSignature.mode != signature::ReceiverMode::Move) ||
        receiverSignature.parameter != ZC_ASSERT_NONNULL(receiverAuthority).key()) {
      return zc::none;
    }
    moveReceiver = receiverSignature.mode == signature::ReceiverMode::Move;
    receiverMutable = receiverSignature.mode == signature::ReceiverMode::Mutable;
    if (ownerType == zc::none) {
      if (!signature.scope.variant().is<signature::MemberSignatureScope>()) { return zc::none; }
      const auto& scope = signature.scope.variant().get<signature::MemberSignatureScope>();
      // The implicit receiver carries the owner's parametric self type: open
      // type variables for a generic nominal, the zero-argument nominal for a
      // closed one. Building the empty-args nominal here would break the
      // field-shape arity check for a generic owner.
      auto selfType = parametricSelfType(input, scope.owner);
      if (selfType == zc::none) { return zc::none; }
      ownerType = ZC_ASSERT_NONNULL(selfType);
      ownerDefinition = scope.owner;
    }
    if (moveReceiver) {
      // A Move receiver is consumed by value, so the implicit `this` carries
      // the owner nominal type itself rather than a reference wrapping it.
      receiverReferenceType = ownerType;
    } else {
      auto referenceAdmitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
          type::semantic::ReferenceTypeData{receiverMutable ? type::semantic::Mutability::Mutable
                                                            : type::semantic::Mutability::Const,
                                            ZC_ASSERT_NONNULL(ownerType)}));
      if (!referenceAdmitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
      auto referenceInterned = input.semanticTypes.intern(
          zc::mv(referenceAdmitted).get<type::semantic::CanonicalTypeData>());
      if (!referenceInterned.is<type::SemanticTypeInterned>()) { return zc::none; }
      receiverReferenceType = referenceInterned.get<type::SemanticTypeInterned>().id;
    }
    receiverType = ownerType;
  }
  if (receiverType == zc::none || receiverReferenceType == zc::none ||
      ownerDefinition == zc::none) {
    return zc::none;
  }
  auto referenceLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverReferenceType));
  if (!referenceLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& referenceData = referenceLookup.get<type::SemanticTypeLookup>().data();
  if (moveReceiver) {
    if (!referenceData.is<type::semantic::NominalTypeData>()) { return zc::none; }
  } else if (!referenceData.is<type::semantic::ReferenceTypeData>() ||
             (referenceData.get<type::semantic::ReferenceTypeData>().mutability ==
              type::semantic::Mutability::Mutable) != receiverMutable) {
    return zc::none;
  }
  return EnclosingMethodReceiver{
      ZC_ASSERT_NONNULL(receiverParameter),     ZC_ASSERT_NONNULL(methodDefinition),
      ZC_ASSERT_NONNULL(ownerDefinition),       ZC_ASSERT_NONNULL(receiverType),
      ZC_ASSERT_NONNULL(receiverReferenceType), receiverMutable};
}

/// \brief Resolves `this.field` inside an inherent method body to the
/// receiver parameter and field definition. Both a shared const receiver and a
/// mutating mutable receiver are accepted; the receiver source type is read from
/// the typed `this` expression and its mutability is returned to the caller.
zc::Maybe<ThisReceiverFieldShape> thisReceiverFieldShape(const BodyCheckingInput& input,
                                                         ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::ThisExpr) {
    return zc::none;
  }
  auto receiver = enclosingMethodReceiver(input, object);
  if (receiver == zc::none) { return zc::none; }

  // Resolve the field against the receiver's instantiated self type: an open
  // parametric nominal for a generic owner, the zero-argument nominal for a
  // closed one. Looking it up from the resolved receiver keeps the field
  // substitution arity aligned with the owner's declared generic parameters;
  // passing an empty-args nominal would trip the substitution arity gate for a
  // generic owner.
  auto receiverLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiver).receiverType);
  if (!receiverLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& receiverData = receiverLookup.get<type::SemanticTypeLookup>().data();
  if (!receiverData.is<type::semantic::NominalTypeData>()) { return zc::none; }
  auto field = nominalFieldShape(
      input, receiverData.get<type::semantic::NominalTypeData>(),
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord])));
  if (field == zc::none) { return zc::none; }
  return ThisReceiverFieldShape{ZC_ASSERT_NONNULL(receiver).receiverParameter,
                                ZC_ASSERT_NONNULL(receiver).receiverType,
                                ZC_ASSERT_NONNULL(receiver).receiverReferenceType,
                                ZC_ASSERT_NONNULL(field).definition,
                                ZC_ASSERT_NONNULL(field).type,
                                ZC_ASSERT_NONNULL(receiver).receiverMutable};
}

/// \brief Resolves the owner nominal definition of the destructor enclosing a
/// `this` expression. The destructor's signature scope is
/// ModuleDefinitionSignatureScope (the binder classifies it as a module-scope
/// callable), so the owner nominal cannot be read from the signature scope.
/// Walk the destructor's stable owners to find the enclosing nominal.
zc::Maybe<identity::DefId> destructorOwnerDefinition(const BodyCheckingInput& input,
                                                     ast::NodeId object) {
  auto owner = enclosingBodyOwner(input.boundModule, object);
  if (owner == zc::none) { return zc::none; }
  zc::Maybe<identity::DefId> ownerDefinition;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.definition != ZC_ASSERT_NONNULL(owner)) { continue; }
    const auto owners = definition.record.owners();
    for (size_t remaining = owners.size(); remaining > 0; --remaining) {
      const auto& stableOwner = owners[remaining - 1];
      if (stableOwner.kind() != identity::EnclosingStableOwnerKind::Definition) { continue; }
      auto ownerKey = stableOwner.definitionKey();
      ZC_IF_SOME(key, ownerKey) {
        for (const auto& candidate : input.boundModule.definitions().definitions()) {
          if (candidate.key == key) {
            ownerDefinition = candidate.definition;
            break;
          }
        }
      }
      break;
    }
    break;
  }
  return ownerDefinition;
}

/// \brief Resolves `this.field` inside a destructor body to the owner nominal
/// and field definition. The destruction place is always mutable.
zc::Maybe<DestructorFieldShape> destructorFieldShape(const BodyCheckingInput& input,
                                                     ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::ThisExpr) {
    return zc::none;
  }
  auto ownerDefinition = destructorOwnerDefinition(input, object);
  if (ownerDefinition == zc::none) { return zc::none; }
  auto field = nominalFieldShape(
      input, closedNominalData(ZC_ASSERT_NONNULL(ownerDefinition)),
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord])));
  if (field == zc::none) { return zc::none; }
  auto admitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::NominalTypeData{ZC_ASSERT_NONNULL(ownerDefinition), {}}));
  if (!admitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto interned =
      input.semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) { return zc::none; }
  const auto ownerType = interned.get<type::SemanticTypeInterned>().id;
  auto referenceAdmitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Mutable, ownerType}));
  if (!referenceAdmitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto referenceInterned = input.semanticTypes.intern(
      zc::mv(referenceAdmitted).get<type::semantic::CanonicalTypeData>());
  if (!referenceInterned.is<type::SemanticTypeInterned>()) { return zc::none; }
  const auto ownerReferenceType = referenceInterned.get<type::SemanticTypeInterned>().id;
  return DestructorFieldShape{ZC_ASSERT_NONNULL(ownerDefinition), ownerType, ownerReferenceType,
                              ZC_ASSERT_NONNULL(field).definition, ZC_ASSERT_NONNULL(field).type};
}

/// \brief The integer primitive kind of `type`, or none for non-integers.
zc::Maybe<type::semantic::PrimitiveKind> integerPrimitiveKind(
    const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::PrimitiveTypeData>()) return zc::none;
  const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
  if (kind < type::semantic::PrimitiveKind::I8 || kind > type::semantic::PrimitiveKind::Usize) {
    return zc::none;
  }
  return kind;
}

StructLiteralBuildResult buildStructLiteral(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::StructLiteralExpr) {
    return zc::none;
  }
  const auto& literal = tree.node(node);
  const ast::NodeId typeSyntax(literal.payload.words[ast::kStructLiteralExprTyWord]);
  const ast::NodeList properties{literal.payload.words[ast::kStructLiteralExprPropertiesFirstWord],
                                 literal.payload.words[ast::kStructLiteralExprPropertiesSizeWord]};
  if (!tree.contains(typeSyntax) || !tree.contains(properties)) return zc::none;
  const auto type = probeSourceType(input.boundModule, input.identities, input.semanticTypes,
                                    typeSyntax, &input.importedSignatures);
  if (type == zc::none) return zc::none;
  auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(type));
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto& nominal = typeData.get<type::semantic::NominalTypeData>();

  // The complete declared-field set of the nominal; the inventory is the sole
  // authority for "this name is not a field", distinct from a missing fact.
  zc::Vector<identity::DefId> declaredFields;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != nominal.definition ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    for (const auto field :
         nominalSignature.payload.variant().get<signature::NominalSignature>().fields) {
      declaredFields.add(field);
    }
  }
  auto fieldNamed = [&](zc::StringPtr propertyName) -> zc::Maybe<identity::DefId> {
    zc::Maybe<identity::DefId> result;
    for (const auto field : declaredFields) {
      bool named = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == field && definition.record.name() == propertyName) {
          named = true;
        }
      }
      if (!named) continue;
      if (result != zc::none) return zc::none;
      result = field;
    }
    return result;
  };

  zc::Vector<checked::AggregateElementFact> elements(properties.size);
  zc::Vector<StructLiteralFieldErasure> fieldErasures;
  zc::Vector<identity::DefId> initializedFields;
  for (uint32_t index = 0; index < properties.size; ++index) {
    const auto property = tree.list(properties)[index];
    if (!tree.contains(property) || tree.node(property).kind != ast::SyntaxKind::ObjectProperty) {
      return zc::none;
    }
    const auto& syntax = tree.node(property);
    if (syntax.payload.words[ast::kObjectPropertyShortFormWord] != 0) return zc::none;
    const ast::NodeId value(syntax.payload.words[ast::kObjectPropertyValueWord]);
    if (!tree.contains(value)) return zc::none;
    const auto propertyName =
        tree.ident(ast::IdentId(syntax.payload.words[ast::kObjectPropertyNameWord]));
    auto sourceName = identity::SemanticIdentifier::fromSource(propertyName);
    if (sourceName == zc::none) return zc::none;
    if (fieldNamed(propertyName) == zc::none) {
      return StructLiteralBuildResult(StructLiteralRejection{
          StructLiteralRejection::Kind::UnknownField, zc::mv(ZC_ASSERT_NONNULL(sourceName)),
          zc::none, zc::none, zc::none});
    }
    const auto field = nominalFieldShape(input, nominal, propertyName);
    if (field == zc::none) return zc::none;
    zc::Maybe<const checked::NodeTypeMap::Entry&> valueType;
    for (const auto& entry : nodeTypes) {
      if (entry.key != value) continue;
      if (valueType != zc::none) return zc::none;
      valueType = entry;
    }
    if (valueType == zc::none) {
      // A field value whose NodeType fact is produced in a later main-loop
      // expression is legal source the body slice cannot lower. Drain
      // it as a capability rejection rather than falling through to the
      // MissingRequiredFact invariant, which would surface as an ICE.
      return StructLiteralBuildResult(
          StructLiteralRejection{StructLiteralRejection::Kind::UnsupportedFieldValue, zc::none,
                                 zc::none, zc::none, zc::none});
    }
    ZC_IF_SOME(member, field) {
      ZC_IF_SOME(sourceType, valueType) {
        for (const auto initialized : initializedFields) {
          if (initialized == member.definition) {
            return StructLiteralBuildResult(StructLiteralRejection{
                StructLiteralRejection::Kind::DuplicateField, zc::mv(ZC_ASSERT_NONNULL(sourceName)),
                zc::none, zc::none, zc::none});
          }
        }
        if (sourceType.value != member.type) {
          // A concrete value assigned to an existential field is a
          // concrete-to-dyn erasure, not a mismatch, when a unique applicable
          // impl exists. The AggregateElementFact.adjustment stays none here;
          // it is patched after the witness store freezes.
          bool erased = false;
          auto existentialRef = erasableExistentialType(input.semanticTypes, member.type);
          ZC_IF_SOME(existential, existentialRef) {
            ZC_IF_SOME(impl, selectDynEraseImpl(input, sourceType.value, existential)) {
              fieldErasures.add(StructLiteralFieldErasure{value, sourceType.value, member.type,
                                                          impl, existential.principal.definition});
              erased = true;
            }
          }
          if (!erased) {
            // An integer literal assigned to a non-i32 integer field is a valid
            // source relation the numeric-literal unification slice does not
            // implement yet; drain it as ZOM4099 like the scalar positions. Every
            // other unequal pair is a genuine type error (ZOM4009).
            const bool integerLiteralWidening =
                tree.node(value).kind == ast::SyntaxKind::IntLiteral &&
                integerPrimitiveKind(input.semanticTypes, member.type) != zc::none &&
                integerPrimitiveKind(input.semanticTypes, sourceType.value) != zc::none;
            if (integerLiteralWidening) {
              return StructLiteralBuildResult(
                  StructLiteralRejection{StructLiteralRejection::Kind::UnsupportedIntegerField,
                                         zc::none, zc::none, sourceType.value, member.type});
            }
            return StructLiteralBuildResult(
                StructLiteralRejection{StructLiteralRejection::Kind::TypeMismatch, zc::none,
                                       zc::none, sourceType.value, member.type});
          }
        }
        initializedFields.add(member.definition);
        zc::Maybe<identity::DefId> fieldDefinition = member.definition;
        zc::Maybe<checked::CoercionAdjustment> noAdjustment;
        elements.add(checked::AggregateElementFact{value, zc::mv(fieldDefinition), index,
                                                   sourceType.value, member.type,
                                                   zc::mv(noAdjustment)});
      }
    }
  }
  if (elements.size() != properties.size) return zc::none;
  for (const auto field : declaredFields) {
    bool fieldInitialized = false;
    for (const auto& initialized : initializedFields) {
      if (initialized == field) fieldInitialized = true;
    }
    if (!fieldInitialized) {
      return StructLiteralBuildResult(StructLiteralRejection{
          StructLiteralRejection::Kind::MissingField, zc::none, field, zc::none, zc::none});
    }
  }
  ZC_IF_SOME(value, type) {
    return StructLiteralBuildResult(
        StructLiteralShape{nominal.definition, value, zc::mv(elements), zc::mv(fieldErasures)});
  }
  ZC_UNREACHABLE
}

/// \brief Checks the elements against the available fixed-array type.
ArrayLiteralBuildResult buildArrayLiteral(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  ZC_IREQUIRE(tree.contains(node) && tree.node(node).kind == ast::SyntaxKind::ArrayLiteral,
              "array checking requires an array literal");
  const auto& literal = tree.node(node);
  const ast::NodeList elems{literal.payload.words[ast::kArrayLiteralElemsFirstWord],
                            literal.payload.words[ast::kArrayLiteralElemsSizeWord]};
  ZC_IREQUIRE(tree.contains(elems), "array literal requires an element list");

  const auto declared = ownerLocalInitializerDeclaredType(
      input.boundModule, input.identities, input.semanticTypes, node, &input.importedSignatures);
  zc::Maybe<const type::semantic::FixedArrayTypeData&> array;
  ZC_IF_SOME(annotation, declared) {
    ZC_IF_SOME(data, lookupTypeData(input, annotation)) {
      if (data.is<type::semantic::FixedArrayTypeData>()) {
        array = data.get<type::semantic::FixedArrayTypeData>();
      }
    }
  }
  TypeHint expected;
  ZC_IF_SOME(type, array) { expected = type.element; }
  bool literalElements = true;
  zc::Vector<checked::AggregateElementFact> elements(elems.size);
  for (uint32_t index = 0; index < elems.size; ++index) {
    const auto element = tree.list(elems)[index];
    const auto type = factEntry(nodeTypes, element);
    if (type == zc::none) return UnsupportedArrayLiteral{};
    const auto actual = ZC_ASSERT_NONNULL(type).value;
    if (expected == zc::none) expected = actual;
    if (actual != ZC_ASSERT_NONNULL(expected)) {
      return ArrayLiteralElementMismatch{element, index, ZC_ASSERT_NONNULL(expected), actual};
    }
    literalElements &= isScalarLiteral(tree.node(element).kind);
    elements.add(checked::AggregateElementFact{element, zc::none, index, actual, actual, zc::none});
  }
  if (array == zc::none) return UnsupportedArrayLiteral{};
  const auto& fixed = ZC_ASSERT_NONNULL(array);
  const auto type = ZC_ASSERT_NONNULL(declared);
  if (fixed.length != elems.size) {
    return ArrayLiteralLengthMismatch{type, fixed.element, elems.size};
  }
  if (!literalElements) return UnsupportedArrayLiteral{};
  return ArrayLiteralShape{type, fixed.element, zc::mv(elements)};
}

/// \brief Resolves a tuple literal against its element types and builds the
/// per-element aggregate facts. The tuple type is inferred from the element
/// types produced by the scalar-literal pre-pass. Returns none when the node
/// is not a tuple literal, any element is not a scalar literal, or an element
/// type fact is missing.
zc::Maybe<TupleLiteralShape> buildTupleLiteral(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::TupleLiteral) {
    return zc::none;
  }
  const auto& literal = tree.node(node);
  const ast::NodeList elems{literal.payload.words[ast::kTupleLiteralElemsFirstWord],
                            literal.payload.words[ast::kTupleLiteralElemsSizeWord]};
  if (!tree.contains(elems)) return zc::none;

  zc::Vector<identity::SemanticTypeId> elementTypes(elems.size);
  zc::Vector<checked::AggregateElementFact> elements(elems.size);
  for (uint32_t index = 0; index < elems.size; ++index) {
    const auto element = tree.list(elems)[index];
    if (!tree.contains(element) || !isScalarLiteral(tree.node(element).kind)) return zc::none;
    zc::Maybe<const checked::NodeTypeMap::Entry&> elementType;
    for (const auto& entry : nodeTypes) {
      if (entry.key != element) continue;
      if (elementType != zc::none) return zc::none;
      elementType = entry;
    }
    if (elementType == zc::none) return zc::none;
    ZC_IF_SOME(value, elementType) {
      elementTypes.add(value.value);
      zc::Maybe<identity::DefId> noField;
      zc::Maybe<checked::CoercionAdjustment> noAdjustment;
      elements.add(checked::AggregateElementFact{element, zc::mv(noField), index, value.value,
                                                 value.value, zc::mv(noAdjustment)});
    }
  }
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::TupleTypeData{zc::mv(elementTypes)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return TupleLiteralShape{interned.get<type::SemanticTypeInterned>().id, zc::mv(elements)};
}

zc::Maybe<identity::SemanticTypeId> callableParameterReferenceType(const BodyCheckingInput& input,
                                                                   ast::NodeId node) {
  auto parameter = resolvedCallableParameter(input.boundModule.bindings(), node);
  if (parameter == zc::none) return zc::none;
  ZC_IF_SOME(handle, parameter) {
    auto authority = input.identities.callableParameter(handle);
    if (authority == zc::none) return zc::none;
    ZC_IF_SOME(entry, authority) {
      zc::Maybe<identity::SemanticTypeId> result;
      for (const auto& signature : input.signatureFacts.signatures()) {
        if (!signature.payload.variant().is<signature::CallableSignature>()) continue;
        const auto& callable = signature.payload.variant().get<signature::CallableSignature>();
        for (const auto& candidate : callable.parameters) {
          if (candidate.parameter != entry.key()) continue;
          if (result != zc::none) return zc::none;
          result = candidate.type;
        }
      }
      return result;
    }
  }
  return zc::none;
}

bool isIntegerIndexType(const type::SemanticTypeStore& semanticTypes,
                        identity::SemanticTypeId type) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::PrimitiveTypeData>()) return false;
  const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
  return kind >= type::semantic::PrimitiveKind::I8 && kind <= type::semantic::PrimitiveKind::Usize;
}

bool isIndexAssignmentTarget(const ast::Tree& tree, ast::NodeId node) {
  const auto parent = tree.parentOf(node);
  return tree.contains(parent) && tree.node(parent).kind == ast::SyntaxKind::AssignmentExpr &&
         ast::NodeId(tree.node(parent).payload.words[ast::kAssignmentExprLhsWord]) == node;
}

zc::Maybe<ReadIndexShape> readIndexShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  const auto& syntax = tree.node(node);
  const ast::NodeId base(syntax.payload.words[ast::kIndexExpressionObjectWord]);
  const ast::NodeId index(syntax.payload.words[ast::kIndexExpressionIndexWord]);
  if (!tree.contains(base) || !tree.contains(index) ||
      tree.node(base).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const bool writing = isIndexAssignmentTarget(tree, node);
  const auto parameter = resolvedCallableParameter(input.boundModule.bindings(), base);
  const auto local = resolvedOwnerLocal(input.boundModule.bindings(), base);
  if (local == zc::none && (parameter == zc::none || writing)) return zc::none;
  if (writing && !isMutableOwnerLocal(input.boundModule, base)) return zc::none;
  const auto baseType = factEntry(nodeTypes, base);
  const auto indexType = factEntry(nodeTypes, index);
  if (baseType == zc::none || indexType == zc::none) return zc::none;
  const auto collection = ZC_ASSERT_NONNULL(baseType).value;
  const auto subscript = ZC_ASSERT_NONNULL(indexType).value;
  if (!isIntegerIndexType(input.semanticTypes, subscript)) return zc::none;
  auto lookup = input.semanticTypes.get(collection);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  zc::Maybe<identity::SemanticTypeId> element;
  if (data.is<type::semantic::FixedArrayTypeData>()) {
    element = data.get<type::semantic::FixedArrayTypeData>().element;
  } else if (!writing && data.is<type::semantic::DynamicArrayTypeData>()) {
    element = data.get<type::semantic::DynamicArrayTypeData>().element;
  } else if (!writing && data.is<type::semantic::SliceTypeData>()) {
    element = data.get<type::semantic::SliceTypeData>().element;
  }
  ZC_IF_SOME(value, element) {
    auto root =
        local != zc::none
            ? checked::PlaceRoot(checked::OwnerLocalPlaceRoot{ZC_ASSERT_NONNULL(local)})
            : checked::PlaceRoot(checked::CallableParameterPlaceRoot{ZC_ASSERT_NONNULL(parameter)});
    return ReadIndexShape{zc::mv(root), writing, base, collection, index, subscript, value};
  }
  return zc::none;
}

zc::Maybe<checked::MarkerEvidence> copyEvidence(const BodyCheckingInput& input,
                                                identity::SemanticTypeId subject) {
  auto proofInput = marker::MarkerProofInput::from(input);
  if (proofInput == zc::none) return zc::none;
  ZC_IF_SOME(value, proofInput) {
    marker::MarkerProofEngine engine(zc::mv(value));
    auto proof = engine.prove(
        input.standardMarkers.definition(source::core::CoreSemanticRole::Copy), subject);
    if (!proof.is<marker::MarkerProofPositive>()) return zc::none;
    return zc::mv(proof).get<marker::MarkerProofPositive>().proof.evidence;
  }
  ZC_UNREACHABLE
}

/// \brief Projects a binary operator to its primitive operation when it is one
/// of the six relational comparisons of same-typed scalars.
///
/// Reuses `OperatorKind::fromBinary` so the operator mapping lives in exactly
/// one place. Strict identity (`===` / `!==`) and every arithmetic, bitwise, or
/// logical operator return none so their existing rejection stands.
zc::Maybe<PrimitiveOperation> scalarComparisonOperation(ast::BinaryOperatorKind syntax) {
  ZC_IF_SOME(kind, OperatorKind::fromBinary(syntax)) {
    const auto& variant = kind.variant();
    if (!variant.is<PrimitiveOperation>()) return zc::none;
    switch (variant.get<PrimitiveOperation>()) {
      case PrimitiveOperation::Eq:
      case PrimitiveOperation::Ne:
      case PrimitiveOperation::Lt:
      case PrimitiveOperation::Le:
      case PrimitiveOperation::Gt:
      case PrimitiveOperation::Ge:
        return variant.get<PrimitiveOperation>();
      default:
        return zc::none;
    }
  }
  return zc::none;
}

/// \brief Projects a binary operator to its primitive operation when it is one
/// of the twelve arithmetic or bitwise operators of same-typed scalars, or one
/// of the two logical short-circuit operators (`&&` / `||`) on bool operands.
///
/// Reuses `OperatorKind::fromBinary` so the operator mapping lives in exactly
/// one place. The six relational comparisons (handled by
/// `scalarComparisonOperation`) and strict identity return none so their
/// existing handling stands. Unlike a comparison, the result type of the
/// arithmetic and bitwise operators is the operand type, not bool; the logical
/// operators also produce bool, but their operand type is bool too, so the
/// same contract holds.
zc::Maybe<PrimitiveOperation> scalarArithmeticOperation(ast::BinaryOperatorKind syntax) {
  ZC_IF_SOME(kind, OperatorKind::fromBinary(syntax)) {
    const auto& variant = kind.variant();
    if (!variant.is<PrimitiveOperation>()) return zc::none;
    switch (variant.get<PrimitiveOperation>()) {
      case PrimitiveOperation::Add:
      case PrimitiveOperation::Sub:
      case PrimitiveOperation::Mul:
      case PrimitiveOperation::Div:
      case PrimitiveOperation::Rem:
      case PrimitiveOperation::Pow:
      case PrimitiveOperation::Shl:
      case PrimitiveOperation::Shr:
      case PrimitiveOperation::UShr:
      case PrimitiveOperation::BitAnd:
      case PrimitiveOperation::BitOr:
      case PrimitiveOperation::BitXor:
      case PrimitiveOperation::LogicalAnd:
      case PrimitiveOperation::LogicalOr:
        return variant.get<PrimitiveOperation>();
      default:
        return zc::none;
    }
  }
  return zc::none;
}

/// \brief True when the node is the condition of an enclosing `if`, `while`,
/// or `for` statement. An arithmetic result is not bool, so it is not lowerable
/// as a condition and stays unsupported there; a comparison result is bool and
/// is lowerable in both positions.
bool isConditionPosition(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                         ast::NodeId node) {
  const auto& tree = boundModule.tree();
  const auto parent = tree.parentOf(node);
  if (!tree.contains(parent)) return false;
  const auto& syntax = tree.node(parent);
  switch (syntax.kind) {
    case ast::SyntaxKind::IfStmt:
      return ast::NodeId(syntax.payload.words[ast::kIfStmtCondWord]) == node;
    case ast::SyntaxKind::WhileStmt:
      return ast::NodeId(syntax.payload.words[ast::kWhileStmtCondWord]) == node;
    case ast::SyntaxKind::ForStmt:
      return ast::NodeId(syntax.payload.words[ast::kForStmtCondWord]) == node;
    default:
      return false;
  }
}

/// \brief Resolves a semantic type id to its primitive kind, or none for a
/// non-primitive (nominal, structural, or unknown) type.
zc::Maybe<type::semantic::PrimitiveKind> primitiveKindOf(
    const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId id) {
  auto lookup = semanticTypes.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::PrimitiveTypeData>()) return zc::none;
  return data.get<type::semantic::PrimitiveTypeData>().kind;
}

bool isStaticLengthMember(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                          ast::NodeId node) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression ||
      isMethodCallCallee(tree, node)) {
    return false;
  }
  const auto& member = tree.node(node);
  const auto access =
      static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]);
  const ast::IdentId property(member.payload.words[ast::kMemberExpressionPropertyWord]);
  if (access != ast::MemberAccessKind::Dot || tree.ident(property) != "length"_zc) return false;
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  const auto local = resolvedOwnerLocal(boundModule.bindings(), object);
  if (local == zc::none) return false;
  const auto initializer = ownerLocalInitializer(boundModule, ZC_ASSERT_NONNULL(local));
  if (initializer == zc::none || !tree.contains(ZC_ASSERT_NONNULL(initializer))) return false;
  const auto value = ZC_ASSERT_NONNULL(initializer);
  const auto kind = tree.node(value).kind;
  if (kind != ast::SyntaxKind::ArrayLiteral && kind != ast::SyntaxKind::StringLiteralExpr) {
    return false;
  }
  const auto binding = tree.parentOf(tree.parentOf(tree.parentOf(value)));
  if (!tree.contains(binding) || tree.node(binding).kind != ast::SyntaxKind::LetStmt) return false;
  return static_cast<ast::BindingDeclarationKind>(
             tree.node(binding).payload.words[ast::kLetStmtKindWord]) ==
         ast::BindingDeclarationKind::Let;
}

// Bound on how deep an unannotated local initializer chain may recurse while
// resolving a result type, mirroring the existential-initializer chain bound.
constexpr unsigned kUnannotatedBinaryMaxDepth = 64;

zc::Maybe<identity::SemanticTypeId> internPrimitiveKind(const BodyCheckingInput& input,
                                                        type::semantic::PrimitiveKind kind) {
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::PrimitiveTypeData{kind}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return interned.get<type::SemanticTypeInterned>().id;
}

zc::Maybe<identity::SemanticTypeId> unannotatedBinaryInitializerType(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes, unsigned depth) {
  if (depth > kUnannotatedBinaryMaxDepth) return zc::none;
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
  const auto& syntax = tree.node(node);
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
  auto comparison = scalarComparisonOperation(binaryOperator);
  auto arithmetic = scalarArithmeticOperation(binaryOperator);
  if (comparison == zc::none && arithmetic == zc::none) return zc::none;
  const bool isArithmetic = comparison == zc::none;
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return zc::none;
  // A typed operand anchors the result: an identifier resolving to a parameter
  // or an earlier local, or a one-level nested binary. A scalar literal carries
  // no type, so a literal-literal binary has no anchor and yields none.
  auto referenceOperandType = [&](ast::NodeId operand) -> zc::Maybe<identity::SemanticTypeId> {
    if (!tree.contains(operand) || tree.node(operand).kind != ast::SyntaxKind::IdentExpr) {
      return zc::none;
    }
    auto parameter = callableParameterReferenceType(input, operand);
    if (parameter != zc::none) return parameter;
    return ownerLocalReferenceType(input, operand, nodeTypes);
  };
  const ast::NodeId operands[2] = {left, right};
  zc::Maybe<identity::SemanticTypeId> operandType;
  for (const ast::NodeId operand : operands) {
    operandType = tree.node(operand).kind == ast::SyntaxKind::BinaryExpr
                      ? unannotatedBinaryInitializerType(input, operand, nodeTypes, depth + 1)
                      : referenceOperandType(operand);
    if (operandType != zc::none) break;
  }
  if (operandType == zc::none) return zc::none;
  const auto operation = ZC_ASSERT_NONNULL(comparison != zc::none ? comparison : arithmetic);
  auto primitive = primitiveKindOf(input.semanticTypes, ZC_ASSERT_NONNULL(operandType));
  if (primitive == zc::none ||
      !primitiveBinaryOperationAdmits(operation, ZC_ASSERT_NONNULL(primitive))) {
    return zc::none;
  }
  if (!isArithmetic) { return internPrimitiveKind(input, type::semantic::PrimitiveKind::Bool); }
  return operandType;
}

/// \brief Classifies a refused binary operation as ill-typed, not unsupported.
///
/// `primitiveBinaryOperationShape` returns none for two very different reasons:
/// a form this slice does not lower yet (nested operands, literal-vs-literal,
/// short-circuit operators), and operands whose types the operator is simply not
/// defined for. The first is a compiler-capability boundary and stays on the
/// invariant rail; the second is a user error and must reach the source rail as
/// `ZOM4029` for a comparison or `ZOM4028` for an arithmetic or bitwise
/// operation. Both operands must resolve to a type for the answer to be
/// trustworthy, so this returns none when either type is unknown, leaving the
/// existing fail-closed rejection in place.
///
/// An operation is ill-typed when the operand types differ, or when they agree
/// on a type the operator is not defined for (any non-scalar, including `Null`
/// and every nominal type).
zc::Maybe<InvalidBinaryOperandTypes> invalidBinaryOperandTypes(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
  const auto& syntax = tree.node(node);
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
  auto comparison = scalarComparisonOperation(binaryOperator);
  auto arithmetic = scalarArithmeticOperation(binaryOperator);
  auto operation = comparison != zc::none ? comparison : arithmetic;
  if (operation == zc::none) return zc::none;
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return zc::none;
  // Module-level callable values do not participate in primitive dispatch.
  // Their use here follows the function-value capability diagnostic.
  for (const auto operand : {left, right}) {
    if (tree.node(operand).kind == ast::SyntaxKind::IdentExpr &&
        resolvedDefinition(input.boundModule.bindings(), operand) != zc::none) {
      return zc::none;
    }
  }
  // Recursive expression checking has already synthesized both operands.
  auto leftType = factEntry(nodeTypes, left);
  auto rightType = factEntry(nodeTypes, right);
  if (leftType == zc::none || rightType == zc::none) return zc::none;
  identity::SemanticTypeId leftValue;
  identity::SemanticTypeId rightValue;
  ZC_IF_SOME(entry, leftType) { leftValue = entry.value; }
  ZC_IF_SOME(entry, rightType) { rightValue = entry.value; }
  const PrimitiveOperation op = ZC_ASSERT_NONNULL(operation);
  // Operands of different types are ill-typed (ZOM has no numeric widening).
  // Same-typed operands are well-typed only when the operator is defined for
  // that primitive type; `bool + bool` or `bool < bool` are type errors even
  // though both operands agree, because arithmetic and ordering are not defined
  // for bool. A non-primitive (nominal/structural) operand is likewise ill-typed.
  if (leftValue == rightValue) {
    auto kind = primitiveKindOf(input.semanticTypes, leftValue);
    ZC_IF_SOME(value, kind) {
      if (primitiveBinaryOperationAdmits(op, value)) return zc::none;
    }
  }
  return InvalidBinaryOperandTypes{leftValue, rightValue, op, comparison != zc::none};
}

/// \brief Classifies a refused unary operation as ill-typed, not unsupported.
///
/// `primitiveUnaryOperationShape` returns none for two very different reasons:
/// a form this slice does not lower yet (a bare literal with no reference
/// anchor, an unresolvable operand), and an operand type the operator is simply
/// not defined for. The first is a compiler-capability boundary and stays on
/// the invariant rail; the second is a user error and must reach the source
/// rail as `ZOM4132`. The operand must resolve to a type for the answer to be
/// trustworthy, so this returns none when the type is unknown, leaving the
/// existing fail-closed rejection in place.
zc::Maybe<InvalidUnaryOperandTypes> invalidUnaryOperandTypes(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::UnaryExpression) {
    return zc::none;
  }
  const auto& syntax = tree.node(node);
  const auto unaryOperator =
      static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]);
  auto kind = OperatorKind::fromUnary(unaryOperator);
  if (kind == zc::none) return zc::none;
  const auto& variant = ZC_ASSERT_NONNULL(kind).variant();
  if (!variant.is<PrimitiveOperation>()) return zc::none;
  const auto operation = variant.get<PrimitiveOperation>();
  const ast::NodeId operand(syntax.payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(operand)) return zc::none;
  // Resolve the operand's type the same way the shape validator does: a
  // reference (parameter or owner local) or a scalar literal. An unresolved
  // operand yields none and the caller keeps its existing rejection.
  zc::Maybe<identity::SemanticTypeId> operandType;
  if (tree.node(operand).kind == ast::SyntaxKind::IdentExpr) {
    auto parameter = callableParameterReferenceType(input, operand);
    if (parameter != zc::none) {
      operandType = parameter;
    } else {
      operandType = ownerLocalReferenceType(input, operand, nodeTypes);
    }
  } else if (isScalarLiteral(tree.node(operand).kind)) {
    ZC_IF_SOME(entry, factEntry(nodeTypes, operand)) { operandType = entry.value; }
  }
  if (operandType == zc::none) return zc::none;
  identity::SemanticTypeId operandTypeValue;
  ZC_IF_SOME(value, operandType) { operandTypeValue = value; }
  auto operandKind = primitiveKindOf(input.semanticTypes, operandTypeValue);
  if (operandKind == zc::none ||
      primitiveUnaryOperationAdmits(operation, ZC_ASSERT_NONNULL(operandKind))) {
    return zc::none;
  }
  return InvalidUnaryOperandTypes{operandTypeValue, operation};
}

/// \brief Classifies a refused binary as an initializer annotation mismatch.
///
/// `primitiveBinaryOperationShape` refuses a binary whose result type differs
/// from the annotation of the owner local it initializes (`let x: bool = a + b`)
/// by returning none, which the caller reports as a compiler invariant. That is
/// a user error and belongs on the source rail as `ZOM4009`, exactly as the
/// bare-identifier form `let x: bool = a` does.
///
/// This only answers for a binary whose operands are otherwise well-typed: same
/// primitive scalar type on both sides, so `invalidBinaryOperandTypes` has
/// already declined it. The result type is then the operand type for an
/// arithmetic operation and bool for a comparison, mirroring the shape
/// validator. Returns none when there is no annotation, when it agrees, or when
/// either operand type is unresolved, leaving the existing rejection in place.
zc::Maybe<identity::SemanticTypeId> primitiveBinaryReferenceType(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId operandNode);

zc::Maybe<identity::SemanticTypeId> internBoolPrimitiveType(type::SemanticTypeStore& semanticTypes);

zc::Maybe<identity::SemanticTypeId> nestedPrimitiveBinaryResultType(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId operandNode);

zc::Maybe<BinaryInitializerTypeMismatch> binaryInitializerTypeMismatch(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
  const auto& syntax = tree.node(node);
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
  auto comparison = scalarComparisonOperation(binaryOperator);
  auto arithmetic = scalarArithmeticOperation(binaryOperator);
  if (comparison == zc::none && arithmetic == zc::none) return zc::none;
  auto declaredType = ownerLocalInitializerDeclaredType(
      input.boundModule, input.identities, input.semanticTypes, node, &input.importedSignatures);
  if (declaredType == zc::none) return zc::none;
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return zc::none;
  // A nested binary operand's node-type fact is produced later in schema
  // preorder than the outer binary site, so fall back to the same structural
  // derivation the shape validator uses; an unresolvable operand keeps the
  // existing fail-closed rejection.
  auto resolveOperandType = [&](ast::NodeId operand) -> zc::Maybe<identity::SemanticTypeId> {
    ZC_IF_SOME(entry, factEntry(nodeTypes, operand)) { return entry.value; }
    if (tree.node(operand).kind == ast::SyntaxKind::BinaryExpr) {
      return nestedPrimitiveBinaryResultType(input, nodeTypes, operand);
    }
    return zc::none;
  };
  auto leftType = resolveOperandType(left);
  auto rightType = resolveOperandType(right);
  if (leftType == zc::none || rightType == zc::none) return zc::none;
  identity::SemanticTypeId leftValue;
  identity::SemanticTypeId rightValue;
  ZC_IF_SOME(value, leftType) { leftValue = value; }
  ZC_IF_SOME(value, rightType) { rightValue = value; }
  // Ill-typed operands (different types, a type the operator is not defined
  // for, or a non-primitive) are the other diagnostic's business; only a
  // well-typed operand pair can have a meaningful result type to compare.
  if (leftValue != rightValue) { return zc::none; }
  {
    auto operandKind = primitiveKindOf(input.semanticTypes, leftValue);
    if (operandKind == zc::none) { return zc::none; }
    auto operationKind = comparison != zc::none ? comparison : arithmetic;
    if (!primitiveBinaryOperationAdmits(ZC_ASSERT_NONNULL(operationKind),
                                        ZC_ASSERT_NONNULL(operandKind))) {
      return zc::none;
    }
  }
  identity::SemanticTypeId resultType = leftValue;
  if (comparison != zc::none) {
    auto boolType = internBoolPrimitiveType(input.semanticTypes);
    if (boolType == zc::none) return zc::none;
    ZC_IF_SOME(value, boolType) { resultType = value; }
  }
  identity::SemanticTypeId declared;
  ZC_IF_SOME(value, declaredType) { declared = value; }
  if (declared == resultType) return zc::none;
  return BinaryInitializerTypeMismatch{declared, resultType};
}

/// \brief Returns the resolved method when a well-formed shared-receiver
/// inherent method call on an immutable owner local cannot be lowered yet.
///
/// This mirrors concreteMethodCallShape's gates exactly, with the two receiver
/// choices inverted: the receiver is an immutable (`let`) owner local rather
/// than a `mut` one, and the resolved method's receiver mode is Shared rather
/// than Mutable. The later HIR/MIR/LIR phases do not admit this shape, so it
/// must reach a capability rejection (ZOM4125) instead of an invariant. Returns
/// none for every shape the mutable rail accepts or for malformed input, so
/// those keep their existing diagnostics.
zc::Maybe<identity::DeclaredDefinitionName> unsupportedSharedReceiverInherentMethodCall(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments)) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) == zc::none ||
      isMutableOwnerLocal(input.boundModule, receiverNode)) {
    return zc::none;
  }
  const auto receiverSourceType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  if (receiverSourceType == zc::none) { return zc::none; }
  auto receiverLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverSourceType));
  if (!receiverLookup.is<type::SemanticTypeLookup>() ||
      !receiverLookup.get<type::SemanticTypeLookup>()
           .data()
           .is<type::semantic::NominalTypeData>()) {
    return zc::none;
  }
  const auto& nominal =
      receiverLookup.get<type::SemanticTypeLookup>().data().get<type::semantic::NominalTypeData>();
  if (nominal.arguments.size() != 0) return zc::none;

  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> selected;
  zc::Maybe<identity::DeclaredDefinitionName> selectedName;
  uint32_t parameterCount = 0;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != nominal.definition ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    const auto& nominalFacts =
        nominalSignature.payload.variant().get<signature::NominalSignature>();
    if (nominalFacts.genericParameters.size() != 0) return zc::none;
    for (const auto candidate : nominalFacts.members) {
      bool namedMethod = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == candidate &&
            definition.record.kind() == identity::DefinitionKind::Method &&
            definition.record.name() == memberName) {
          namedMethod = true;
        }
      }
      if (namedMethod) {
        for (const auto& binding : input.boundModule.bindings().definitions()) {
          if (binding.identity == candidate) { selectedName = binding.name.clone(); }
        }
      }
      if (!namedMethod) continue;
      if (selected != zc::none) return zc::none;
      for (const auto& methodSignature : input.signatureFacts.signatures()) {
        if (methodSignature.definition != candidate ||
            !methodSignature.scope.variant().is<signature::MemberSignatureScope>() ||
            !methodSignature.payload.variant().is<signature::CallableSignature>()) {
          continue;
        }
        const auto& scope = methodSignature.scope.variant().get<signature::MemberSignatureScope>();
        const auto& callable =
            methodSignature.payload.variant().get<signature::CallableSignature>();
        if (scope.owner != nominal.definition || callable.genericParameters.size() != 0 ||
            callable.receiver == zc::none || callable.raises != zc::none ||
            callable.abi != zc::none) {
          return zc::none;
        }
        ZC_IF_SOME(receiver, callable.receiver) {
          if (receiver.mode != signature::ReceiverMode::Shared) return zc::none;
        }
        for (const auto& parameter : callable.parameters) {
          if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value) {
            return zc::none;
          }
          ++parameterCount;
        }
        selected = candidate;
      }
    }
  }
  if (selected == zc::none || parameterCount != arguments.size) { return zc::none; }
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) return zc::none;
  return selectedName;
}

zc::Maybe<ReceiverMethodCallName> receiverMethodCallName(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty()) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const bool ownerLocalReceiver =
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) != zc::none;
  const bool parameterReceiver =
      !ownerLocalReceiver &&
      resolvedCallableParameter(input.boundModule.bindings(), receiverNode) != zc::none;
  if (!ownerLocalReceiver && !parameterReceiver) { return zc::none; }
  zc::Maybe<identity::SemanticTypeId> receiverSourceType;
  if (ownerLocalReceiver) {
    receiverSourceType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  } else {
    receiverSourceType = callableParameterReferenceType(input, receiverNode);
  }
  if (receiverSourceType == zc::none) return zc::none;

  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  auto sourceName = identity::DeclaredDefinitionName::fromSource(memberName);
  if (sourceName == zc::none) return zc::none;

  auto receiverLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverSourceType));
  if (!receiverLookup.is<type::SemanticTypeLookup>() ||
      !receiverLookup.get<type::SemanticTypeLookup>()
           .data()
           .is<type::semantic::NominalTypeData>()) {
    // A receiver whose type is not a closed nominal (a primitive such as str,
    // a `dyn` interface, ...) still names a dot-method call that has no
    // lowering yet, whether the receiver is an owner local or a by-value
    // parameter; drain it with the source spelling instead of an invariant.
    return ReceiverMethodCallName{zc::mv(ZC_ASSERT_NONNULL(sourceName)), false, 0};
  }
  const auto& nominal =
      receiverLookup.get<type::SemanticTypeLookup>().data().get<type::semantic::NominalTypeData>();
  if (nominal.arguments.size() != 0) return zc::none;

  zc::Maybe<identity::DefId> selected;
  zc::Maybe<identity::DeclaredDefinitionName> selectedName;
  uint32_t parameterCount = 0;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != nominal.definition ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    const auto& nominalFacts =
        nominalSignature.payload.variant().get<signature::NominalSignature>();
    if (nominalFacts.genericParameters.size() != 0) return zc::none;
    for (const auto candidate : nominalFacts.members) {
      bool namedMethod = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == candidate &&
            definition.record.kind() == identity::DefinitionKind::Method &&
            definition.record.name() == memberName) {
          namedMethod = true;
        }
      }
      if (namedMethod) {
        for (const auto& binding : input.boundModule.bindings().definitions()) {
          if (binding.identity == candidate) { selectedName = binding.name.clone(); }
        }
      }
      if (!namedMethod) continue;
      if (selected != zc::none) return zc::none;
      for (const auto& methodSignature : input.signatureFacts.signatures()) {
        if (methodSignature.definition != candidate ||
            !methodSignature.scope.variant().is<signature::MemberSignatureScope>() ||
            !methodSignature.payload.variant().is<signature::CallableSignature>()) {
          continue;
        }
        const auto& scope = methodSignature.scope.variant().get<signature::MemberSignatureScope>();
        const auto& callable =
            methodSignature.payload.variant().get<signature::CallableSignature>();
        if (scope.owner != nominal.definition || callable.genericParameters.size() != 0 ||
            callable.receiver == zc::none || callable.raises != zc::none ||
            callable.abi != zc::none) {
          return zc::none;
        }
        for (const auto& parameter : callable.parameters) {
          if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value) {
            return zc::none;
          }
          ++parameterCount;
        }
        selected = candidate;
      }
    }
  }
  if (selected == zc::none) {
    // The method may be supplied by `impl I for T` rather than by the nominal's
    // own members. Report its declared parameter count so a genuine argument
    // mismatch stays ZOM4036 instead of collapsing into the capability drain.
    // A name declared by more than one impl is ambiguous and keeps the drain.
    auto selfCanonical = input.semanticTypes.canonicalizeClosed(
        type::semantic::TypeData(type::semantic::NominalTypeData{nominal.definition, {}}));
    if (selfCanonical.is<type::semantic::CanonicalTypeData>()) {
      auto selfInterned = input.semanticTypes.intern(
          zc::mv(selfCanonical).get<type::semantic::CanonicalTypeData>());
      if (selfInterned.is<type::SemanticTypeInterned>()) {
        const auto selfType = selfInterned.get<type::SemanticTypeInterned>().id;
        zc::Maybe<identity::ImplId> declaringImpl;
        bool ambiguousImpl = false;
        for (const auto& head : input.coherence.implHeads()) {
          if (head.selfType != selfType || head.genericParameters.size() != 0) { continue; }
          if (!implDeclaresMethod(input, head.impl, memberName)) { continue; }
          if (declaringImpl != zc::none) {
            ambiguousImpl = true;
            break;
          }
          declaringImpl = head.impl;
        }
        if (!ambiguousImpl && declaringImpl != zc::none) {
          auto declaringEntry = input.identities.implementation(ZC_ASSERT_NONNULL(declaringImpl));
          if (declaringEntry != zc::none) {
            const auto& declaringKey = ZC_ASSERT_NONNULL(declaringEntry).key();
            zc::Maybe<identity::DefId> implMethod;
            for (const auto& definition : input.boundModule.definitions().definitions()) {
              if (definition.record.kind() != identity::DefinitionKind::Method ||
                  definition.record.name() != memberName) {
                continue;
              }
              for (const auto& owner : definition.record.owners()) {
                if (owner.kind() != identity::EnclosingStableOwnerKind::Implementation) {
                  continue;
                }
                ZC_IF_SOME(ownerImpl, owner.implKey()) {
                  if (ownerImpl == declaringKey) { implMethod = definition.definition; }
                }
              }
            }
            ZC_IF_SOME(method, implMethod) {
              for (const auto& semanticSignature : input.signatureFacts.signatures()) {
                if (semanticSignature.definition != method ||
                    !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
                  continue;
                }
                const auto& callable =
                    semanticSignature.payload.variant().get<signature::CallableSignature>();
                return ReceiverMethodCallName{zc::mv(ZC_ASSERT_NONNULL(sourceName)), true,
                                              static_cast<uint32_t>(callable.parameters.size())};
              }
            }
          }
        }
      }
    }
    return ReceiverMethodCallName{zc::mv(ZC_ASSERT_NONNULL(sourceName)), false, 0};
  }
  if (selectedName == zc::none) return zc::none;
  return ReceiverMethodCallName{zc::mv(ZC_ASSERT_NONNULL(selectedName)), true, parameterCount};
}

/// \brief Returns the binary operator the checker does not yet implement.
///
/// Surface admission is deliberately operator-agnostic: it admits every
/// relational, arithmetic, bitwise, and logical short-circuit `BinaryExpr` of
/// the supported shape and leaves operator support to the checker, keeping that
/// contract in one place. The checker supports the six relational, the twelve
/// arithmetic and bitwise, and the two logical short-circuit operations.
/// `===` and `!==` are specified language syntax that it does not implement
/// yet, and reporting a compiler invariant for spec'd syntax is wrong --
/// `ZOM4103` says so honestly, mirroring the `ZOM4095`-`ZOM4099` family that
/// covers unadmitted body syntax.
///
/// Returns none for a supported operator, and for a syntax that maps to no
/// primitive operation at all, so those keep their existing rejection.
zc::Maybe<PrimitiveOperation> unsupportedBinaryOperator(const BodyCheckingInput& input,
                                                        ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(tree.node(node).payload.words[ast::kBinaryExprOpWord]);
  if (scalarComparisonOperation(binaryOperator) != zc::none) return zc::none;
  auto arithmetic = scalarArithmeticOperation(binaryOperator);
  if (arithmetic != zc::none) { return zc::none; }
  ZC_IF_SOME(kind, OperatorKind::fromBinary(binaryOperator)) {
    const auto& variant = kind.variant();
    if (!variant.is<PrimitiveOperation>()) return zc::none;
    return variant.get<PrimitiveOperation>();
  }
  return zc::none;
}

/// \brief True for a supported primitive comparison/arithmetic binary that has
/// no operand the local-binary slice can derive a value type from.
///
/// The shape validator resolves an operand from a callable parameter, an earlier
/// owner local, or a one-level nested binary; a scalar literal alone carries no
/// type. An identifier that resolves to neither a parameter nor a local (a
/// module-level function used as a value, `g + 1`) therefore leaves the binary
/// un-producible. Surface admission structurally lets the binary through, so the
/// checker must drain it as ZOM4099 here rather than falling to an invariant.
/// A literal-vs-literal comparison in a condition position is admitted because
/// the literal NodeType facts supply the operand type. Operands outside the
/// local-binary universe (receiver-field member reads in a method) are
/// deliberately left to their own production path.
bool primitiveBinaryLacksReferenceOperand(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return false;
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(tree.node(node).payload.words[ast::kBinaryExprOpWord]);
  if (scalarComparisonOperation(binaryOperator) == zc::none &&
      scalarArithmeticOperation(binaryOperator) == zc::none) {
    return false;
  }
  const ast::NodeId left(tree.node(node).payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(tree.node(node).payload.words[ast::kBinaryExprRhsWord]);
  bool hasReference = false;
  bool allLiterals = true;
  for (const ast::NodeId operand : {left, right}) {
    if (!tree.contains(operand)) return false;
    const auto kind = tree.node(operand).kind;
    if (kind == ast::SyntaxKind::IdentExpr) {
      allLiterals = false;
      if (callableParameterReferenceType(input, operand) != zc::none ||
          ownerLocalReferenceType(input, operand, nodeTypes) != zc::none) {
        hasReference = true;
      }
    } else if (kind == ast::SyntaxKind::BinaryExpr) {
      allLiterals = false;
      if (unannotatedBinaryInitializerType(input, operand, nodeTypes, 0) != zc::none) {
        hasReference = true;
      }
    } else if (isScalarLiteral(kind)) {
      // A literal contributes no value type; it cannot be the anchor by itself.
    } else {
      // Receiver-field reads and other non-local operands are handled elsewhere.
      return false;
    }
  }
  if (hasReference) return false;
  // A literal-vs-literal binary has no reference operand to anchor the operand
  // type. When the binary is the initializer of an annotated let binding, the
  // annotation supplies the closed primitive type, so the shape validator can
  // resolve it. When the binary is a comparison in a condition position, the
  // literal NodeType facts supply the operand type.
  if (allLiterals &&
      (ownerLocalInitializerDeclaredType(input.boundModule, input.identities, input.semanticTypes,
                                         node, &input.importedSignatures) != zc::none ||
       (scalarComparisonOperation(binaryOperator) != zc::none &&
        isConditionPosition(input.boundModule, node)))) {
    return false;
  }
  return true;
}

zc::Maybe<identity::SemanticTypeId> primitiveBinaryReferenceType(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId operandNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(operandNode) || tree.node(operandNode).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  auto parameter = callableParameterReferenceType(input, operandNode);
  if (parameter != zc::none) return parameter;
  return ownerLocalReferenceType(input, operandNode, nodeTypes);
}

/// \brief Interns the canonical Bool primitive type, or none on store failure.
zc::Maybe<identity::SemanticTypeId> internBoolPrimitiveType(
    type::SemanticTypeStore& semanticTypes) {
  auto canonical = semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Bool}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned = semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return interned.get<type::SemanticTypeInterned>().id;
}

/// \brief Derives the result type of a one-level nested primitive binary
/// operand (`a + b * c`) structurally.
///
/// The inner binary's node-type fact is produced later in schema preorder than
/// the outer binary's production site, so the result type is derived from a
/// reference operand, which resolves independent of node-type facts. Each
/// inner operand must be a reference or a scalar literal with at least one
/// reference; two-level nesting and unresolvable operands return none. A
/// comparison or logical operation yields Bool; arithmetic yields the operand
/// type.
zc::Maybe<identity::SemanticTypeId> nestedPrimitiveBinaryResultType(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId operandNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(operandNode) || tree.node(operandNode).kind != ast::SyntaxKind::BinaryExpr) {
    return zc::none;
  }
  const auto& inner = tree.node(operandNode);
  const auto innerOperator =
      static_cast<ast::BinaryOperatorKind>(inner.payload.words[ast::kBinaryExprOpWord]);
  const auto innerComparison = scalarComparisonOperation(innerOperator);
  const auto innerArithmetic = scalarArithmeticOperation(innerOperator);
  if (innerComparison == zc::none && innerArithmetic == zc::none) return zc::none;
  const bool innerIsLogical = innerArithmetic == PrimitiveOperation::LogicalAnd ||
                              innerArithmetic == PrimitiveOperation::LogicalOr;
  const bool innerIsArithmetic = innerComparison == zc::none && !innerIsLogical;
  const ast::NodeId innerLeft(inner.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId innerRight(inner.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(innerLeft) || !tree.contains(innerRight)) return zc::none;
  const bool innerLeftIsReference =
      tree.node(innerLeft).kind == ast::SyntaxKind::IdentExpr &&
      primitiveBinaryReferenceType(input, nodeTypes, innerLeft) != zc::none;
  const bool innerRightIsReference =
      tree.node(innerRight).kind == ast::SyntaxKind::IdentExpr &&
      primitiveBinaryReferenceType(input, nodeTypes, innerRight) != zc::none;
  const bool innerLeftIsLiteral = isScalarLiteral(tree.node(innerLeft).kind);
  const bool innerRightIsLiteral = isScalarLiteral(tree.node(innerRight).kind);
  // One-level bound: each inner operand is a reference or a scalar literal,
  // with at least one reference; a nested inner operand keeps two-level
  // nesting unsupported.
  if ((!innerLeftIsReference && !innerLeftIsLiteral) ||
      (!innerRightIsReference && !innerRightIsLiteral) ||
      (!innerLeftIsReference && !innerRightIsReference)) {
    return zc::none;
  }
  zc::Maybe<identity::SemanticTypeId> innerOperandType;
  if (innerLeftIsReference) {
    innerOperandType = primitiveBinaryReferenceType(input, nodeTypes, innerLeft);
  } else if (innerRightIsReference) {
    innerOperandType = primitiveBinaryReferenceType(input, nodeTypes, innerRight);
  }
  if (innerOperandType == zc::none) return zc::none;
  identity::SemanticTypeId innerOperand;
  ZC_IF_SOME(value, innerOperandType) { innerOperand = value; }
  auto innerOp = innerComparison != zc::none ? innerComparison : innerArithmetic;
  {
    auto kind = primitiveKindOf(input.semanticTypes, innerOperand);
    if (kind == zc::none ||
        !primitiveBinaryOperationAdmits(ZC_ASSERT_NONNULL(innerOp), ZC_ASSERT_NONNULL(kind))) {
      return zc::none;
    }
  }
  if (innerIsArithmetic) { return innerOperand; }
  return internBoolPrimitiveType(input.semanticTypes);
}

/// \brief Classifies an arithmetic binary whose operands are both parameters
/// of the enclosing generic callable, typed with one shared type-parameter
/// key (`fn add<T>(a: T, b: T) -> T { return a + b; }`).
///
/// The template body cannot name a concrete machine carrier, so operator
/// legality against the instantiated type is deliberately not decided here; it
/// is re-validated on every substituted instance body. This only proves the
/// shape is parametrically sound: both operands are callable parameters, both
/// resolve to type-parameter data, the keys are equal, and that key is one of
/// the enclosing callable's own generic parameters. A type-parameter operand
/// paired with a concrete operand, two different keys, an owner-local operand,
/// and a parameter belonging to some other generic owner all return none.
zc::Maybe<identity::SemanticTypeId> parametricArithmeticBinary(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) {
    return zc::none;
  }
  const auto& syntax = tree.node(node);
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right) ||
      tree.node(left).kind != ast::SyntaxKind::IdentExpr ||
      tree.node(right).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  (void)nodeTypes;
  const auto leftType = callableParameterReferenceType(input, left);
  const auto rightType = callableParameterReferenceType(input, right);
  if (leftType == zc::none || rightType == zc::none) { return zc::none; }
  const auto resolveKey =
      [&](identity::SemanticTypeId type) -> zc::Maybe<identity::GenericParameterKey> {
    auto lookup = input.semanticTypes.get(type);
    if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (!data.is<type::semantic::TypeParameterTypeData>()) { return zc::none; }
    return data.get<type::semantic::TypeParameterTypeData>().parameter.clone();
  };
  auto leftKey = resolveKey(ZC_ASSERT_NONNULL(leftType));
  auto rightKey = resolveKey(ZC_ASSERT_NONNULL(rightType));
  if (leftKey == zc::none || rightKey == zc::none) { return zc::none; }
  if (ZC_ASSERT_NONNULL(leftKey) != ZC_ASSERT_NONNULL(rightKey)) { return zc::none; }
  const auto owner = enclosingBodyOwner(input.boundModule, node);
  if (owner == zc::none) { return zc::none; }
  auto callable = sameModuleCallable(input, ZC_ASSERT_NONNULL(owner));
  if (callable == zc::none || ZC_ASSERT_NONNULL(callable).genericParameters.size() == 0) {
    return zc::none;
  }
  for (const auto& generic : ZC_ASSERT_NONNULL(callable).genericParameters) {
    if (generic.parameter == ZC_ASSERT_NONNULL(leftKey)) { return ZC_ASSERT_NONNULL(leftType); }
  }
  return zc::none;
}

zc::Maybe<PrimitiveBinaryOperationShape> primitiveBinaryOperationShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& syntax = input.boundModule.tree().node(node);
  const auto op =
      static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
  const auto comparison = scalarComparisonOperation(op);
  const auto arithmetic = scalarArithmeticOperation(op);
  const bool booleanResult = comparison != zc::none ||
                             arithmetic == PrimitiveOperation::LogicalAnd ||
                             arithmetic == PrimitiveOperation::LogicalOr;
  const auto operation = comparison != zc::none ? comparison : arithmetic;
  if (operation == zc::none || (!booleanResult && isConditionPosition(input.boundModule, node))) {
    return zc::none;
  }
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  const auto leftFact = factEntry(nodeTypes, left);
  const auto rightFact = factEntry(nodeTypes, right);
  if (leftFact == zc::none || rightFact == zc::none) return zc::none;
  const auto operand = ZC_ASSERT_NONNULL(leftFact).value;
  if (operand != ZC_ASSERT_NONNULL(rightFact).value) return zc::none;
  if (!booleanResult && parametricArithmeticBinary(input, node, nodeTypes) != zc::none) {
    return PrimitiveBinaryOperationShape{left, right, operand, operand,
                                         ZC_ASSERT_NONNULL(operation)};
  }
  const auto kind = primitiveKindOf(input.semanticTypes, operand);
  if (kind == zc::none ||
      !primitiveBinaryOperationAdmits(ZC_ASSERT_NONNULL(operation), ZC_ASSERT_NONNULL(kind))) {
    return zc::none;
  }
  const auto result = booleanResult ? internBoolPrimitiveType(input.semanticTypes)
                                    : zc::Maybe<identity::SemanticTypeId>(operand);
  if (result == zc::none) return zc::none;
  const auto declared = ownerLocalInitializerDeclaredType(
      input.boundModule, input.identities, input.semanticTypes, node, &input.importedSignatures);
  if (declared != zc::none && declared != result) return zc::none;
  return PrimitiveBinaryOperationShape{left, right, operand, ZC_ASSERT_NONNULL(result),
                                       ZC_ASSERT_NONNULL(operation)};
}

zc::Maybe<PrimitiveUnaryOperationShape> primitiveUnaryOperationShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::UnaryExpression) {
    return zc::none;
  }
  const auto& syntax = tree.node(node);
  const auto unaryOperator =
      static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]);
  auto kind = OperatorKind::fromUnary(unaryOperator);
  if (kind == zc::none) return zc::none;
  const auto& variant = ZC_ASSERT_NONNULL(kind).variant();
  if (!variant.is<PrimitiveOperation>()) return zc::none;
  const auto operation = variant.get<PrimitiveOperation>();
  const ast::NodeId operand(syntax.payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(operand)) return zc::none;
  // The operand is a value reference (parameter or owner local) or a scalar
  // literal. At least one must be a reference; a literal-only unary has no
  // place to lower and is left unsupported.
  auto referenceType = [&](ast::NodeId operandNode) -> zc::Maybe<identity::SemanticTypeId> {
    if (!tree.contains(operandNode) || tree.node(operandNode).kind != ast::SyntaxKind::IdentExpr) {
      return zc::none;
    }
    auto parameter = callableParameterReferenceType(input, operandNode);
    if (parameter != zc::none) return parameter;
    return ownerLocalReferenceType(input, operandNode, nodeTypes);
  };
  zc::Maybe<identity::SemanticTypeId> operandType;
  if (tree.node(operand).kind == ast::SyntaxKind::IdentExpr) {
    operandType = referenceType(operand);
  } else if (isScalarLiteral(tree.node(operand).kind)) {
    ZC_IF_SOME(entry, factEntry(nodeTypes, operand)) { operandType = entry.value; }
  }
  if (operandType == zc::none) { return zc::none; }
  identity::SemanticTypeId operandTypeValue;
  ZC_IF_SOME(value, operandType) { operandTypeValue = value; }
  auto operandKind = primitiveKindOf(input.semanticTypes, operandTypeValue);
  if (operandKind == zc::none ||
      !primitiveUnaryOperationAdmits(operation, ZC_ASSERT_NONNULL(operandKind))) {
    return zc::none;
  }
  // Prefix increment/decrement (`++x` / `--x`) writes to its operand, so the
  // operand must be a mutable owner local. Parameters and non-mut locals are
  // capability gaps the HIR write path cannot lower yet; the postfix path
  // applies the same gate.
  if ((operation == PrimitiveOperation::PreIncrement ||
       operation == PrimitiveOperation::PreDecrement) &&
      !isMutableOwnerLocal(input.boundModule, operand)) {
    return zc::none;
  }
  // LogicalNot produces bool; the arithmetic unary operators produce the
  // operand type.
  if (operation == PrimitiveOperation::LogicalNot) {
    auto boolType = internPrimitiveKind(input, type::semantic::PrimitiveKind::Bool);
    if (boolType == zc::none) return zc::none;
    return PrimitiveUnaryOperationShape{operand, operandTypeValue, ZC_ASSERT_NONNULL(boolType),
                                        operation};
  }
  return PrimitiveUnaryOperationShape{operand, operandTypeValue, operandTypeValue, operation};
}

}  // namespace zomlang::compiler::checker::body::detail
