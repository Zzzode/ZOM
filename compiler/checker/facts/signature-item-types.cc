// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and limitations under
// the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/basic/sort.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/facts/signature-facts-build-internal.h"
#include "compiler/identity/canonical/canonical-encoder.h"

namespace zomlang::compiler::checker::signature {

namespace detail {

namespace {

bool sortUniqueDefinitionIds(zc::Vector<identity::DefId>& definitions,
                             const binder::ImmutableDefinitionInventory& inventory) {
  const auto key = [&](identity::DefId definition) -> const identity::DefinitionKey& {
    return inventory.definitions()[ZC_ASSERT_NONNULL(inventory.indexOf(definition))].key;
  };
  for (const auto definition : definitions) {
    if (inventory.indexOf(definition) == zc::none) return false;
  }
  basic::stableSort(definitions.asPtr(), [&](identity::DefId left, identity::DefId right) {
    return key(left) < key(right);
  });
  for (size_t index = 1; index < definitions.size(); ++index) {
    if (key(definitions[index - 1]) == key(definitions[index])) return false;
  }
  return true;
}

}  // namespace

zc::Maybe<SignatureFactsInvariantRejected> DefinitionSignatureBuilder::buildAlias(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const binder::DefinitionFact& bound, SignatureScope&& scope) {
  const auto definitionKind = definition.record.kind();
  if (!tree.contains(definition.node) ||
      tree.node(definition.node).kind != ast::SyntaxKind::AliasDecl) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
  }
  const auto& aliasSyntax = tree.node(definition.node);
  const ast::NodeId target(aliasSyntax.payload.words[ast::kAliasDeclTargetWord]);
  if (!tree.contains(target)) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
  }
  auto generics = buildSourceGenericParameters(input, genericIndex, definition.definition);
  bool genericsRejected = false;
  auto genericValues = takeListBuildValue(generics, sourceFailures, genericsRejected);
  if (genericValues == zc::none) {
    if (genericsRejected) return zc::none;
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  auto& aliasGenerics = ZC_ASSERT_NONNULL(genericValues);
  SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                aliasGenerics.identities.asPtr(), sourceFailures, zc::none,
                                zc::none, input.importedSignatures, false, &input.markerShapes);
  typeBuilder.seedAlias(definition.definition);
  const auto failureCount = sourceFailures.size();
  auto builtType = typeBuilder.build(target);
  if (builtType == zc::none) {
    if (sourceFailures.size() != failureCount) return zc::none;
    auto failure = signatureSourceFailure(SignatureSourceDiagnostic::TypeAliasTargetUnsupported,
                                          input.boundModule, definition.node, definition.node);
    if (failure == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                          definition.node.value));
    }
    ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
    return zc::none;
  }
  ZC_IF_SOME(value, builtType) {
    built.add(BuiltSignature{
        SemanticSignature{definition.definition, definitionKind, zc::mv(scope),
                          zc::Vector<SignatureModifier>(), zc::Vector<NormalizedAttributeFact>(),
                          SemanticSignaturePayload(
                              TypeAliasSignature{zc::mv(aliasGenerics.signatures), value.type}),
                          bound.source.clone()},
        SignatureDefinitionRequirement{definition.definition, definitionKind, zc::Array<uint8_t>()},
        definition.key.encode()});
  }
  return zc::none;
}

zc::Maybe<SignatureFactsInvariantRejected> DefinitionSignatureBuilder::buildAssociatedType(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const binder::DefinitionFact& bound, SignatureScope&& scope) {
  const auto definitionKind = definition.record.kind();
  // An associated type assignment in a standalone impl block is consumed
  // by that impl head (and excluded from the signature census); the
  // interface-declared associated type is itself a signature-bearing
  // member and gets an AssociatedTypeSignature here.
  auto ownedEntry = materializedDefinition(input.boundModule.definitions(), definition.definition);
  bool implOwned = false;
  ZC_IF_SOME(entry, ownedEntry) { implOwned = isImplOwnedAssociatedType(entry); }
  if (implOwned) { return zc::none; }
  if (!tree.contains(definition.node) ||
      tree.node(definition.node).kind != ast::SyntaxKind::AssociatedTypeDecl) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
  }
  const auto& associatedSyntax = tree.node(definition.node);
  auto associatedGenerics =
      buildSourceGenericParameters(input, genericIndex, definition.definition);
  bool associatedGenericsRejected = false;
  auto associatedGenericValues =
      takeListBuildValue(associatedGenerics, sourceFailures, associatedGenericsRejected);
  if (associatedGenericValues == zc::none) {
    if (associatedGenericsRejected) { return zc::none; }
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  zc::Vector<identity::GenericParameterId> associatedGenericIds =
      zc::mv(ZC_ASSERT_NONNULL(associatedGenericValues).identities);
  zc::Vector<GenericParameterSignature> associatedGenericParameters =
      zc::mv(ZC_ASSERT_NONNULL(associatedGenericValues).signatures);
  SourceTypeBuilder associatedTypeBuilder(
      input.boundModule, input.identities, input.semanticTypes, associatedGenericIds.asPtr(),
      sourceFailures, zc::none, zc::none, input.importedSignatures, false, &input.markerShapes);
  zc::Vector<InterfaceInstantiation> associatedBounds;
  zc::Vector<identity::DefId> associatedMarkerBounds;
  const ast::NodeId associatedBoundList(
      associatedSyntax.payload.words[ast::kAssociatedTypeDeclBoundsIdWord]);
  if (tree.contains(associatedBoundList)) {
    if (tree.node(associatedBoundList).kind != ast::SyntaxKind::AssociatedTypeBoundList) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, associatedBoundList.value));
    }
    const ast::NodeList associatedBoundNodes{
        tree.node(associatedBoundList).payload.words[ast::kAssociatedTypeBoundListBoundsFirstWord],
        tree.node(associatedBoundList).payload.words[ast::kAssociatedTypeBoundListBoundsSizeWord]};
    if (!tree.contains(associatedBoundNodes)) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, associatedBoundList.value));
    }
    for (const auto boundNode : tree.list(associatedBoundNodes)) {
      if (!tree.contains(boundNode)) {
        auto failure =
            signatureSourceFailure(SignatureSourceDiagnostic::AssociatedTypeBoundNotFound,
                                   input.boundModule, definition.node, boundNode);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                              boundNode.value));
        }
        sourceFailures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
        continue;
      }
      if (tree.node(boundNode).kind == ast::SyntaxKind::DynTypeExpr) {
        auto failure = signatureSourceFailure(SignatureSourceDiagnostic::DynTypeNotAllowedAsBound,
                                              input.boundModule, definition.node, boundNode);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                              boundNode.value));
        }
        sourceFailures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
        continue;
      }
      if (tree.node(boundNode).kind != ast::SyntaxKind::NamedTypeExpr) {
        auto failure =
            signatureSourceFailure(SignatureSourceDiagnostic::AssociatedTypeBoundNotFound,
                                   input.boundModule, definition.node, boundNode);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                              boundNode.value));
        }
        sourceFailures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
        continue;
      }
      auto resolvedBound = resolveHeritageParent(tree, input.boundModule.bindings(), boundNode);
      if (resolvedBound == zc::none) {
        auto failure =
            signatureSourceFailure(SignatureSourceDiagnostic::AssociatedTypeBoundNotFound,
                                   input.boundModule, definition.node, boundNode);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                              boundNode.value));
        }
        sourceFailures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
        continue;
      }
      auto canonicalBound = authorityDefinitionId(input.boundModule.definitions(), input.identities,
                                                  ZC_ASSERT_NONNULL(resolvedBound));
      if (canonicalBound == zc::none) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, boundNode.value));
      }
      auto boundRecord = input.identities.definition(ZC_ASSERT_NONNULL(canonicalBound));
      if (boundRecord == zc::none) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, boundNode.value));
      }
      if (ZC_ASSERT_NONNULL(boundRecord).record().kind() != identity::DefinitionKind::Interface) {
        auto failure =
            signatureSourceFailure(SignatureSourceDiagnostic::AssociatedTypeBoundNotInterface,
                                   input.boundModule, definition.node, boundNode);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                              boundNode.value));
        }
        ZC_IF_SOME(value, failure) {
          value.arguments.add(SignatureSourceArgument(
              SignatureDefinitionDisplayArg{ZC_ASSERT_NONNULL(canonicalBound)}));
          sourceFailures.add(zc::mv(value));
        }
        continue;
      }
      auto boundInterface = associatedTypeBuilder.buildInterface(boundNode);
      if (boundInterface == zc::none) {
        if (!sourceFailures.empty()) { continue; }
        return buildReject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, boundNode.value));
      }
      ZC_IF_SOME(value, boundInterface) {
        auto shape = input.markerShapes.shape(value.interface);
        if (shape == zc::none) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, boundNode.value));
        }
        ZC_IF_SOME(kind, shape) {
          const auto recordDuplicateBound = [&]() {
            auto failure =
                signatureSourceFailure(SignatureSourceDiagnostic::DuplicateInterfaceBound,
                                       input.boundModule, definition.node, boundNode);
            if (failure != zc::none) {
              ZC_IF_SOME(duplicate, failure) {
                duplicate.arguments.add(
                    SignatureSourceArgument(SignatureDefinitionDisplayArg{value.interface}));
                sourceFailures.add(zc::mv(duplicate));
              }
            }
          };
          if (kind == InterfaceMarkerShape::ClosedMarker) {
            bool duplicateMarker = false;
            for (const auto existing : associatedMarkerBounds) {
              if (existing == value.interface) {
                duplicateMarker = true;
                break;
              }
            }
            if (duplicateMarker) {
              recordDuplicateBound();
              continue;
            }
            associatedMarkerBounds.add(value.interface);
          } else if (kind == InterfaceMarkerShape::Behavior) {
            bool duplicateBound = false;
            for (const auto& existing : associatedBounds) {
              if (existing.interface == value.interface) {
                duplicateBound = true;
                break;
              }
            }
            if (duplicateBound) {
              recordDuplicateBound();
              continue;
            }
            associatedBounds.add(zc::mv(value));
          } else {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, boundNode.value));
          }
        }
      }
    }
  }
  if (!sourceFailures.empty()) { return zc::none; }
  zc::Maybe<identity::SemanticTypeId> associatedDefault;
  const ast::NodeId associatedDefaultNode(
      associatedSyntax.payload.words[ast::kAssociatedTypeDeclDefaultTyWord]);
  if (tree.contains(associatedDefaultNode)) {
    auto builtDefault = associatedTypeBuilder.build(associatedDefaultNode);
    if (builtDefault == zc::none) {
      if (!sourceFailures.empty()) { return zc::none; }
      return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                          associatedDefaultNode.value));
    }
    ZC_IF_SOME(value, builtDefault) { associatedDefault = value.type; }
  }
  // Canonical signature encoding requires bounds and marker bounds in
  // ascending canonical order with no duplicates, matching the ordering
  // enforced for interface heritage parents and generic parameters.
  struct SortedAssociatedBound final {
    InterfaceInstantiation instantiation;
    zc::Array<uint8_t> record;
  };
  zc::Vector<SortedAssociatedBound> sortedBounds(associatedBounds.size());
  for (auto& bound : associatedBounds) {
    auto record = SignatureFactsCanonicalCodec::encodeInterfaceInstantiation(
        bound, module, input.identities, input.semanticTypes);
    if (record == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, module,
                                          definition.node.value));
    }
    sortedBounds.add(SortedAssociatedBound{zc::mv(bound), zc::mv(ZC_ASSERT_NONNULL(record))});
  }
  basic::stableSort(sortedBounds.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.record.asPtr(), right.record.asPtr());
  });
  for (size_t index = 1; index < sortedBounds.size(); ++index) {
    if (sameBytes(sortedBounds[index - 1].record.asPtr(), sortedBounds[index].record.asPtr())) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
    }
  }
  associatedBounds = zc::Vector<InterfaceInstantiation>(sortedBounds.size());
  for (auto& bound : sortedBounds) { associatedBounds.add(zc::mv(bound.instantiation)); }
  struct SortedAssociatedMarker final {
    identity::DefId marker;
    zc::Array<uint8_t> key;
  };
  zc::Vector<SortedAssociatedMarker> sortedMarkers(associatedMarkerBounds.size());
  for (const auto marker : associatedMarkerBounds) {
    ZC_IF_SOME(entry, input.identities.definition(marker)) {
      identity::CanonicalEncoder encoder;
      entry.key().encode(encoder);
      sortedMarkers.add(SortedAssociatedMarker{marker, encoder.finish()});
    } else {
      return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                          definition.node.value));
    }
  }
  basic::stableSort(sortedMarkers.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.key.asPtr(), right.key.asPtr());
  });
  for (size_t index = 1; index < sortedMarkers.size(); ++index) {
    if (sameBytes(sortedMarkers[index - 1].key.asPtr(), sortedMarkers[index].key.asPtr())) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
    }
  }
  associatedMarkerBounds = zc::Vector<identity::DefId>(sortedMarkers.size());
  for (const auto& marker : sortedMarkers) { associatedMarkerBounds.add(marker.marker); }
  built.add(BuiltSignature{
      SemanticSignature{definition.definition, definitionKind, zc::mv(scope),
                        zc::Vector<SignatureModifier>(), zc::Vector<NormalizedAttributeFact>(),
                        SemanticSignaturePayload(AssociatedTypeSignature{
                            zc::mv(associatedGenericParameters), zc::mv(associatedBounds),
                            zc::mv(associatedMarkerBounds), zc::mv(associatedDefault)}),
                        bound.source.clone()},
      SignatureDefinitionRequirement{definition.definition, definitionKind, zc::Array<uint8_t>()},
      definition.key.encode()});
  return zc::none;
}

zc::Maybe<SignatureFactsInvariantRejected> DefinitionSignatureBuilder::buildNominal(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const binder::DefinitionFact& bound, SignatureScope&& scope) {
  const auto definitionKind = definition.record.kind();
  if (!tree.contains(definition.node)) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  const auto& syntax = tree.node(definition.node);
  ast::NodeId baseNode;
  ast::NodeId contentsNode;
  ast::SyntaxKind contentsKind = ast::SyntaxKind::ClassMemberList;
  switch (definitionKind) {
    case identity::DefinitionKind::Class:
      if (syntax.kind != ast::SyntaxKind::ClassDecl) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
      }
      baseNode = ast::NodeId(syntax.payload.words[ast::kClassDeclBaseTyWord]);
      contentsNode = ast::NodeId(syntax.payload.words[ast::kClassDeclMembersIdWord]);
      break;
    case identity::DefinitionKind::Struct:
      if (syntax.kind != ast::SyntaxKind::StructDecl) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
      }
      contentsNode = ast::NodeId(syntax.payload.words[ast::kStructDeclMembersIdWord]);
      break;
    case identity::DefinitionKind::Enum:
      if (syntax.kind != ast::SyntaxKind::EnumDeclaration) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
      }
      contentsNode = ast::NodeId(syntax.payload.words[ast::kEnumDeclarationVariantsIdWord]);
      contentsKind = ast::SyntaxKind::EnumVariantList;
      break;
    case identity::DefinitionKind::Error:
      if (syntax.kind != ast::SyntaxKind::ErrorDecl) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
      }
      contentsNode = ast::NodeId(syntax.payload.words[ast::kErrorDeclMembersIdWord]);
      break;
    default:
      ZC_UNREACHABLE
  }

  auto builtGenerics = buildSourceGenericParameters(input, genericIndex, definition.definition);
  bool listRejected = false;
  auto builtGenericValues = takeListBuildValue(builtGenerics, sourceFailures, listRejected);
  if (builtGenericValues == zc::none) {
    if (listRejected) { return zc::none; }
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  zc::Vector<identity::GenericParameterId> genericParameterIds =
      zc::mv(ZC_ASSERT_NONNULL(builtGenericValues).identities);
  zc::Vector<GenericParameterSignature> genericParameters =
      zc::mv(ZC_ASSERT_NONNULL(builtGenericValues).signatures);
  SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                genericParameterIds.asPtr(), sourceFailures, zc::none, zc::none,
                                input.importedSignatures, false, &input.markerShapes);
  zc::Maybe<identity::SemanticTypeId> base;
  if (tree.contains(baseNode)) {
    auto builtBase = typeBuilder.build(baseNode);
    if (builtBase == zc::none) {
      if (!sourceFailures.empty()) { return zc::none; }
      return buildReject(
          checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, baseNode.value));
    }
    ZC_IF_SOME(value, builtBase) { base = value.type; }
  }

  if (!tree.contains(contentsNode) || tree.node(contentsNode).kind != contentsKind) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, module, contentsNode.value));
  }
  const auto& contents = tree.node(contentsNode);
  ast::NodeList contentNodes;
  if (contentsKind == ast::SyntaxKind::EnumVariantList) {
    contentNodes = ast::NodeList{contents.payload.words[ast::kEnumVariantListVariantsFirstWord],
                                 contents.payload.words[ast::kEnumVariantListVariantsSizeWord]};
  } else {
    contentNodes = ast::NodeList{contents.payload.words[ast::kClassMemberListMembersFirstWord],
                                 contents.payload.words[ast::kClassMemberListMembersSizeWord]};
  }
  if (!tree.contains(contentNodes)) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, module, contentsNode.value));
  }
  zc::Vector<identity::DefId> fields;
  zc::Vector<identity::DefId> variants;
  zc::Vector<identity::DefId> members;
  for (const auto contentNode : tree.list(contentNodes)) {
    auto memberDefinition = input.boundModule.definitions().definitionAt(contentNode);
    if (memberDefinition == zc::none) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, contentNode.value));
    }
    ZC_IF_SOME(value, memberDefinition) {
      auto member = materializedDefinition(input.boundModule.definitions(), value);
      if (member == zc::none) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, contentNode.value));
      }
      ZC_IF_SOME(entry, member) {
        if (entry.record.kind() == identity::DefinitionKind::Field) {
          fields.add(value);
        } else if (entry.record.kind() == identity::DefinitionKind::EnumVariant) {
          variants.add(value);
        } else {
          members.add(value);
        }
      }
    }
  }
  // Capture the stored fields in source declaration order before the
  // canonical digest sort below reorders `fields`. This is a permutation of
  // `fields` carried as non-canonical metadata (the encoder never reads it).
  zc::Vector<identity::DefId> declaredFields = clonePlainVector<identity::DefId>(fields.asPtr());
  if (!sortUniqueDefinitionIds(fields, input.boundModule.definitions()) ||
      !sortUniqueDefinitionIds(variants, input.boundModule.definitions()) ||
      !sortUniqueDefinitionIds(members, input.boundModule.definitions())) {
    return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, module,
                                        definition.node.value));
  }
  built.add(BuiltSignature{
      SemanticSignature{
          definition.definition, definitionKind, zc::mv(scope), zc::Vector<SignatureModifier>(),
          zc::Vector<NormalizedAttributeFact>(),
          SemanticSignaturePayload(NominalSignature{
              zc::mv(genericParameters), zc::mv(base), zc::Vector<InterfaceInstantiation>(),
              zc::mv(fields), zc::mv(declaredFields), zc::mv(variants), zc::mv(members)}),
          bound.source.clone()},
      SignatureDefinitionRequirement{definition.definition, definitionKind, zc::Array<uint8_t>()},
      definition.key.encode()});
  return zc::none;
}

zc::Maybe<SignatureFactsInvariantRejected> DefinitionSignatureBuilder::buildField(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const binder::DefinitionFact& bound) {
  const auto definitionKind = definition.record.kind();
  auto owner =
      enclosingDefinitionOwner(definition, input.boundModule.definitions(), input.identities);
  if (!tree.contains(definition.node) ||
      tree.node(definition.node).kind != ast::SyntaxKind::FieldDecl || owner == zc::none) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
  }
  const auto& syntax = tree.node(definition.node);
  identity::DefId ownerDefinition;
  ZC_IF_SOME(value, owner) { ownerDefinition = value; }
  auto ownerGenerics = buildSourceGenericParameters(input, genericIndex, ownerDefinition);
  bool ownerGenericsRejected = false;
  auto ownerGenericValues =
      takeListBuildValue(ownerGenerics, sourceFailures, ownerGenericsRejected);
  if (ownerGenericValues == zc::none) {
    if (ownerGenericsRejected) { return zc::none; }
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  zc::Vector<identity::GenericParameterId> genericParameterIds =
      zc::mv(ZC_ASSERT_NONNULL(ownerGenericValues).identities);
  zc::Maybe<identity::SemanticTypeId> fieldTaskHandleType;
  if (input.intrinsicRoleRegistry != nullptr) {
    fieldTaskHandleType =
        input.intrinsicRoleRegistry->handleTypeOf(ast::CoreIntrinsicRole::TaskSpawn);
  }
  SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                genericParameterIds.asPtr(), sourceFailures, zc::none,
                                fieldTaskHandleType, input.importedSignatures, false,
                                &input.markerShapes);
  const ast::NodeId typeNode(syntax.payload.words[ast::kFieldDeclTyWord]);
  auto builtType = typeBuilder.build(typeNode);
  if (builtType == zc::none) {
    if (!sourceFailures.empty()) { return zc::none; }
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, typeNode.value));
  }
  identity::SemanticTypeId fieldType;
  ZC_IF_SOME(value, builtType) { fieldType = value.type; }
  zc::Vector<SignatureModifier> modifiers;
  if (syntax.payload.words[ast::kFieldDeclIsStaticWord] != 0) {
    modifiers.add(SignatureModifier::Static);
  }
  zc::Maybe<CanonicalConstValue> noConstant;
  zc::Maybe<ExternAbi> noAbi;
  if (bound.memberVisibility == zc::none) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  MemberVisibility visibility = MemberVisibility::Private;
  ZC_IF_SOME(value, bound.memberVisibility) {
    switch (value) {
      case binder::MemberVisibility::Public:
        visibility = MemberVisibility::Public;
        break;
      case binder::MemberVisibility::Protected:
        visibility = MemberVisibility::Protected;
        break;
      case binder::MemberVisibility::Private:
        visibility = MemberVisibility::Private;
        break;
    }
  }
  SignatureScope fieldScope(MemberSignatureScope{ownerDefinition, visibility});
  built.add(BuiltSignature{
      SemanticSignature{
          definition.definition, definitionKind, zc::mv(fieldScope), zc::mv(modifiers),
          zc::Vector<NormalizedAttributeFact>(),
          SemanticSignaturePayload(ValueSignature{
              fieldType,
              syntax.payload.words[ast::kFieldDeclIsMutWord] != 0 ? Mutability::Mutable
                                                                  : Mutability::Const,
              tree.contains(ast::NodeId(syntax.payload.words[ast::kFieldDeclInitWord])),
              zc::mv(noConstant), zc::mv(noAbi)}),
          bound.source.clone()},
      SignatureDefinitionRequirement{definition.definition, definitionKind, zc::Array<uint8_t>()},
      definition.key.encode()});
  return zc::none;
}

zc::Maybe<SignatureFactsInvariantRejected> DefinitionSignatureBuilder::buildEnumVariant(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const binder::DefinitionFact& bound) {
  const auto definitionKind = definition.record.kind();
  auto owner =
      enclosingDefinitionOwner(definition, input.boundModule.definitions(), input.identities);
  if (!tree.contains(definition.node) || owner == zc::none) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
  }
  identity::DefId ownerDefinition;
  ZC_IF_SOME(value, owner) { ownerDefinition = value; }
  auto ownerGenerics = buildSourceGenericParameters(input, genericIndex, ownerDefinition);
  bool ownerGenericsRejected = false;
  auto ownerGenericValues =
      takeListBuildValue(ownerGenerics, sourceFailures, ownerGenericsRejected);
  if (ownerGenericValues == zc::none) {
    if (ownerGenericsRejected) { return zc::none; }
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  zc::Vector<identity::GenericParameterId> genericParameterIds =
      zc::mv(ZC_ASSERT_NONNULL(ownerGenericValues).identities);
  SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                genericParameterIds.asPtr(), sourceFailures, zc::none, zc::none,
                                input.importedSignatures, false, &input.markerShapes);
  const auto& syntax = tree.node(definition.node);
  zc::Vector<identity::SemanticTypeId> payload;
  ast::NodeId discriminantNode;
  bool variantTypeRejected = false;
  if (syntax.kind == ast::SyntaxKind::UnitVariant) {
    discriminantNode = ast::NodeId(syntax.payload.words[ast::kUnitVariantDiscriminantWord]);
  } else if (syntax.kind == ast::SyntaxKind::TupleVariant) {
    const ast::NodeList typeNodes{syntax.payload.words[ast::kTupleVariantTysFirstWord],
                                  syntax.payload.words[ast::kTupleVariantTysSizeWord]};
    if (!tree.contains(typeNodes)) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
    }
    for (const auto typeNode : tree.list(typeNodes)) {
      auto builtType = typeBuilder.build(typeNode);
      if (builtType == zc::none) {
        if (!sourceFailures.empty()) {
          variantTypeRejected = true;
          break;
        }
        return buildReject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, typeNode.value));
      }
      ZC_IF_SOME(value, builtType) { payload.add(value.type); }
    }
    discriminantNode = ast::NodeId(syntax.payload.words[ast::kTupleVariantDiscriminantWord]);
  } else {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
  }
  if (variantTypeRejected) { return zc::none; }
  zc::Maybe<CanonicalInteger> writtenDiscriminant;
  if (tree.contains(discriminantNode)) {
    // Only integer-literal discriminants (`A = 10`) are admitted; a
    // general const expression keeps the ZOM4128 drain until the enum
    // surface evaluates them.
    writtenDiscriminant = scalar_literal::integerLiteralNodeValue(tree, discriminantNode);
    if (writtenDiscriminant == zc::none) {
      auto failure =
          signatureSourceFailure(SignatureSourceDiagnostic::EnumDiscriminantSemanticsUnavailable,
                                 input.boundModule, definition.node, definition.node);
      if (failure == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                            definition.node.value));
      }
      ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
      return zc::none;
    }
  }
  // The variant's resolved discriminant travels with the signature: a
  // written value where the source has one, otherwise its zero-based
  // source order. An importer cannot re-derive either, because the
  // canonical variant list is sorted by identity digest.
  auto sourceIndex = enumVariantSourceIndex(tree, input.boundModule.definitions(), ownerDefinition,
                                            definition.definition);
  if (sourceIndex == zc::none) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
  }
  EnumVariantDiscriminant resolvedDiscriminant = EnumVariantDiscriminant{
      CanonicalInteger::fromScalar(IntegerSign::NonNegative, ZC_ASSERT_NONNULL(sourceIndex)),
      false};
  if (writtenDiscriminant != zc::none) {
    ZC_IF_SOME(value, writtenDiscriminant) {
      resolvedDiscriminant =
          EnumVariantDiscriminant{CanonicalInteger{value.sign, value.magnitude.asPtr()}, true};
    }
  }
  SignatureScope variantScope(EnclosedSignatureScope{ownerDefinition});
  built.add(BuiltSignature{
      SemanticSignature{definition.definition, definitionKind, zc::mv(variantScope),
                        zc::Vector<SignatureModifier>(), zc::Vector<NormalizedAttributeFact>(),
                        SemanticSignaturePayload(
                            EnumVariantSignature{zc::mv(payload), zc::mv(resolvedDiscriminant)}),
                        bound.source.clone()},
      SignatureDefinitionRequirement{definition.definition, definitionKind, zc::Array<uint8_t>()},
      definition.key.encode()});
  return zc::none;
}

zc::Maybe<SignatureFactsInvariantRejected> DefinitionSignatureBuilder::buildInterface(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const binder::DefinitionFact& bound, SignatureScope&& scope) {
  const auto definitionKind = definition.record.kind();
  for (const auto failed : failedHeritageDeclarations) {
    if (failed == definition.node) {
      failedInterfaces.add(definition.definition);
      return zc::none;
    }
  }
  auto shape = input.markerShapes.shape(definition.definition);
  if (shape == zc::none || !tree.contains(definition.node)) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  const auto& syntax = tree.node(definition.node);
  if (syntax.kind != ast::SyntaxKind::InterfaceDecl) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
  }
  const ast::NodeId generics(syntax.payload.words[ast::kInterfaceDeclTypeParamsIdWord]);
  InterfaceMarkerShape interfaceShape = InterfaceMarkerShape::Behavior;
  ZC_IF_SOME(value, shape) { interfaceShape = value; }
  if (interfaceShape == InterfaceMarkerShape::GenericMarkerShape) {
    if (!tree.contains(generics) || tree.node(generics).kind != ast::SyntaxKind::GenericParams) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
    }
    const auto& genericSyntax = tree.node(generics);
    const ast::NodeList parameters{genericSyntax.payload.words[ast::kGenericParamsParamsFirstWord],
                                   genericSyntax.payload.words[ast::kGenericParamsParamsSizeWord]};
    if (!tree.contains(parameters) || parameters.empty()) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
    }
    auto failure =
        signatureSourceFailure(SignatureSourceDiagnostic::GenericMarkerInterfaceNotAllowed,
                               input.boundModule, definition.node, tree.list(parameters)[0]);
    if (failure == zc::none) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
    }
    ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
    failedInterfaces.add(definition.definition);
    return zc::none;
  }

  auto builtGenerics = buildSourceGenericParameters(input, genericIndex, definition.definition);
  bool builtGenericsRejected = false;
  auto builtGenericParams =
      takeListBuildValue(builtGenerics, sourceFailures, builtGenericsRejected);
  if (builtGenericParams == zc::none) {
    if (builtGenericsRejected) {
      failedInterfaces.add(definition.definition);
      return zc::none;
    }
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  zc::Vector<identity::GenericParameterId> genericParameterIds =
      zc::mv(ZC_ASSERT_NONNULL(builtGenericParams).identities);
  zc::Vector<GenericParameterSignature> genericParameters =
      zc::mv(ZC_ASSERT_NONNULL(builtGenericParams).signatures);
  SourceTypeBuilder interfaceTypeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                         genericParameterIds.asPtr(), sourceFailures,
                                         definition.definition, zc::none, input.importedSignatures,
                                         false, &input.markerShapes);

  struct BuiltInterface final {
    InterfaceInstantiation interface;
    zc::Array<uint8_t> record;
  };
  zc::Vector<BuiltInterface> builtParents;
  bool parentRejected = false;
  const ast::NodeId parentsNode(syntax.payload.words[ast::kInterfaceDeclIfacesIdWord]);
  if (tree.contains(parentsNode)) {
    const auto& parentSyntax = tree.node(parentsNode);
    if (parentSyntax.kind != ast::SyntaxKind::ImplIfaceList) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, parentsNode.value));
    }
    const ast::NodeList parents{parentSyntax.payload.words[ast::kImplIfaceListIfacesFirstWord],
                                parentSyntax.payload.words[ast::kImplIfaceListIfacesSizeWord]};
    if (!tree.contains(parents)) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, parentsNode.value));
    }
    for (const auto parent : tree.list(parents)) {
      auto parentInterface = interfaceTypeBuilder.buildInterface(parent);
      if (parentInterface == zc::none) {
        if (!sourceFailures.empty()) {
          failedInterfaces.add(definition.definition);
          parentRejected = true;
          break;
        }
        return buildReject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, parent.value));
      }
      ZC_IF_SOME(value, parentInterface) {
        auto record = SignatureFactsCanonicalCodec::encodeInterfaceInstantiation(
            value, input.boundModule.module(), input.identities, input.semanticTypes);
        if (record == zc::none) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, module, parent.value));
        }
        ZC_IF_SOME(bytes, record) {
          builtParents.add(BuiltInterface{zc::mv(value), zc::mv(bytes)});
        }
      }
    }
  }
  if (parentRejected) { return zc::none; }
  basic::stableSort(builtParents.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.record.asPtr(), right.record.asPtr());
  });
  for (size_t index = 1; index < builtParents.size(); ++index) {
    if (sameBytes(builtParents[index - 1].record.asPtr(), builtParents[index].record.asPtr())) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, parentsNode.value));
    }
  }
  zc::Vector<InterfaceInstantiation> parents(builtParents.size());
  for (auto& parent : builtParents) { parents.add(zc::mv(parent.interface)); }

  struct BuiltDefinitionRef final {
    identity::DefId definition;
    zc::Array<uint8_t> key;
  };
  zc::Vector<BuiltDefinitionRef> memberRefs;
  zc::Vector<BuiltDefinitionRef> associatedRefs;
  const ast::NodeId membersNode(syntax.payload.words[ast::kInterfaceDeclMembersIdWord]);
  if (tree.contains(membersNode)) {
    const auto& memberSyntax = tree.node(membersNode);
    if (memberSyntax.kind != ast::SyntaxKind::ClassMemberList) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, membersNode.value));
    }
    const ast::NodeList members{memberSyntax.payload.words[ast::kClassMemberListMembersFirstWord],
                                memberSyntax.payload.words[ast::kClassMemberListMembersSizeWord]};
    if (!tree.contains(members)) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, membersNode.value));
    }
    for (const auto member : tree.list(members)) {
      auto memberDefinition = input.boundModule.definitions().definitionAt(member);
      if (memberDefinition == zc::none) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, member.value));
      }
      ZC_IF_SOME(value, memberDefinition) {
        auto entry = materializedDefinition(input.boundModule.definitions(), value);
        if (entry == zc::none) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, member.value));
        }
        ZC_IF_SOME(definition, entry) {
          identity::CanonicalEncoder encoder;
          definition.key.encode(encoder);
          BuiltDefinitionRef reference{value, encoder.finish()};
          if (tree.contains(member) &&
              tree.node(member).kind == ast::SyntaxKind::AssociatedTypeDecl) {
            associatedRefs.add(zc::mv(reference));
          } else {
            memberRefs.add(zc::mv(reference));
          }
        }
      }
    }
  }
  const auto sortDefinitionRefs = [](zc::Vector<BuiltDefinitionRef>& values) {
    basic::stableSort(values.asPtr(), [](const auto& left, const auto& right) {
      return lessBytes(left.key.asPtr(), right.key.asPtr());
    });
  };
  sortDefinitionRefs(memberRefs);
  sortDefinitionRefs(associatedRefs);
  zc::Vector<identity::DefId> members(memberRefs.size());
  zc::Vector<identity::DefId> associatedTypes(associatedRefs.size());
  for (const auto& member : memberRefs) { members.add(member.definition); }
  for (const auto& associated : associatedRefs) { associatedTypes.add(associated.definition); }
  auto analyzedCauses = interfaceTypeBuilder.analyzeInterfaceObjectSafety(
      definition.node, genericParameterIds.asPtr());
  if (analyzedCauses == zc::none) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
  }
  zc::Vector<ObjectSafetyCause> objectSafetyCauses;
  ZC_IF_SOME(causes, analyzedCauses) { objectSafetyCauses = zc::mv(causes); }
  built.add(BuiltSignature{
      SemanticSignature{
          definition.definition, definitionKind, zc::mv(scope), zc::Vector<SignatureModifier>(),
          zc::Vector<NormalizedAttributeFact>(),
          SemanticSignaturePayload(InterfaceSignature{
              zc::mv(genericParameters), zc::mv(parents), zc::mv(members), zc::mv(associatedTypes),
              interfaceShape == InterfaceMarkerShape::ClosedMarker, zc::mv(objectSafetyCauses)}),
          bound.source.clone()},
      SignatureDefinitionRequirement{definition.definition, definitionKind, zc::Array<uint8_t>()},
      definition.key.encode()});
  return zc::none;
}

}  // namespace detail

}  // namespace zomlang::compiler::checker::signature
