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
#include "compiler/checker/facts/signature-facts-build-internal.h"
#include "compiler/identity/canonical/canonical-encoder.h"

namespace zomlang::compiler::checker::signature {

namespace detail {

namespace {

ast::NodeId declarationGenerics(const ast::Node& syntax) {
  switch (syntax.kind) {
    case ast::SyntaxKind::FunctionDecl:
      return ast::NodeId(syntax.payload.words[ast::kFunctionDeclTypeParamsIdWord]);
    case ast::SyntaxKind::ClassDecl:
      return ast::NodeId(syntax.payload.words[ast::kClassDeclTypeParamsIdWord]);
    case ast::SyntaxKind::StructDecl:
      return ast::NodeId(syntax.payload.words[ast::kStructDeclTypeParamsIdWord]);
    default:
      return ast::NodeId();
  }
}

zc::Maybe<ast::IdentId> whereParameterName(const ast::Tree& tree, ast::NodeId subject) {
  if (!tree.contains(subject)) return zc::none;
  const auto& type = tree.node(subject);
  if (type.kind != ast::SyntaxKind::NamedTypeExpr ||
      type.payload.words[ast::kNamedTypeExprArgsSizeWord] != 0) {
    return zc::none;
  }
  const ast::NodeId path(type.payload.words[ast::kNamedTypeExprPathWord]);
  if (!tree.contains(path)) return zc::none;
  const auto& syntax = tree.node(path);
  if (syntax.kind != ast::SyntaxKind::ModulePath ||
      syntax.payload.words[ast::kModulePathRootWord] != 0) {
    return zc::none;
  }
  const ast::IdentList segments{syntax.payload.words[ast::kModulePathSegmentsFirstWord],
                                syntax.payload.words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size != 1) return zc::none;
  return tree.identList(segments)[0];
}

}  // namespace

zc::Maybe<identity::GenericParameterKey> materializedGenericParameterKey(
    const CheckerIdentityAuthority& identities,
    const binder::MaterializedGenericParameterInventoryEntry& parameter) {
  auto materialized = identities.genericParameter(parameter.parameter);
  ZC_IF_SOME(entry, materialized) { return entry.key().clone(); }
  return zc::none;
}

zc::Maybe<identity::CallableParameterKey> materializedCallableParameterKey(
    const CheckerIdentityAuthority& identities,
    const binder::MaterializedCallableParameterInventoryEntry& parameter) {
  auto materialized = identities.callableParameter(parameter.parameter);
  ZC_IF_SOME(entry, materialized) { return entry.key().clone(); }
  return zc::none;
}

SourceGenericParameterIndex::SourceGenericParameterIndex(
    const binder::ImmutableDefinitionInventory& inventory) {
  const auto entries = inventory.genericParameters();
  for (size_t position = 0; position < entries.size(); ++position) {
    const auto& entry = entries[position];
    valid &= entry.record.kind() == identity::GenericParameterKind::Type;
    ZC_IF_SOME(owner, entry.record.owner().definitionKey()) {
      const auto key = owner.bytes();
      byOwner.findOrCreate(key, [&] { return decltype(byOwner)::Entry{key, {}}; }).add(position);
    }
  }
}

zc::ArrayPtr<const size_t> SourceGenericParameterIndex::parameters(
    const identity::DefinitionKey& owner) const noexcept {
  ZC_IF_SOME(entries, byOwner.find(owner.bytes())) { return entries.asPtr(); }
  return {};
}

zc::Maybe<SourceGenericParametersBuildResult> buildSourceGenericParameters(
    const SignatureFactsBuildInput& input, const SourceGenericParameterIndex& genericIndex,
    identity::DefId owner) {
  const auto ownerDefinition = materializedDefinition(input.boundModule.definitions(), owner);
  if (ownerDefinition == zc::none || !genericIndex.isValid()) return zc::none;

  struct ParameterEntry final {
    identity::GenericParameterId parameter;
    identity::GenericParameterKey key;
    ast::NodeId node;
    uint32_t ordinal;
  };
  const auto parameters = genericIndex.parameters(ZC_ASSERT_NONNULL(ownerDefinition).key);
  zc::Vector<ParameterEntry> entries(parameters.size());
  for (const auto parameter : parameters) {
    const auto& entry = input.boundModule.definitions().genericParameters()[parameter];
    auto registeredKey = materializedGenericParameterKey(input.identities, entry);
    if (registeredKey == zc::none) return zc::none;
    ZC_IF_SOME(key, registeredKey) {
      entries.add(ParameterEntry{entry.parameter, zc::mv(key), entry.node, entry.record.ordinal()});
    }
  }
  basic::stableSort(entries.asPtr(), [](const auto& left, const auto& right) {
    return left.ordinal < right.ordinal;
  });
  if (entries.size() > UINT32_MAX) return zc::none;
  for (size_t index = 0; index < entries.size(); ++index) {
    if (entries[index].ordinal != index) return zc::none;
  }

  zc::Vector<identity::GenericParameterId> identities(entries.size());
  for (const auto& entry : entries) { identities.add(entry.parameter); }
  zc::Vector<SignatureSourceFailureRef> listFailures;
  SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                identities.asPtr(), listFailures, zc::none, zc::none,
                                input.importedSignatures, false, &input.markerShapes);
  const bool isAlias =
      ZC_ASSERT_NONNULL(ownerDefinition).record.kind() == identity::DefinitionKind::TypeAlias;
  if (isAlias) typeBuilder.seedAlias(owner);
  zc::Vector<GenericParameterSignature> signatures(entries.size());
  const auto& tree = input.boundModule.tree();
  zc::Vector<zc::Vector<ast::NodeId>> whereBounds(entries.size());
  const auto declaration = ZC_ASSERT_NONNULL(ownerDefinition).node;
  const auto genericNode = declarationGenerics(tree.node(declaration));
  if (tree.contains(genericNode)) {
    const ast::NodeId whereClause(
        tree.node(genericNode).payload.words[ast::kGenericParamsWhereWord]);
    if (tree.contains(whereClause)) {
      const auto& where = tree.node(whereClause);
      const ast::NodeList predicates{where.payload.words[ast::kWhereClausePredsFirstWord],
                                     where.payload.words[ast::kWhereClausePredsSizeWord]};
      if (where.kind != ast::SyntaxKind::WhereClause || !tree.contains(predicates)) {
        return zc::none;
      }
      zc::HashMap<uint32_t, size_t> indices;
      for (size_t index = 0; index < entries.size(); ++index) {
        const auto& parameter = tree.node(entries[index].node);
        indices.insert(parameter.payload.words[ast::kGenericTypeParamNameWord], index);
        whereBounds.add(zc::Vector<ast::NodeId>());
      }
      for (const auto predicate : tree.list(predicates)) {
        const auto& syntax = tree.node(predicate);
        if (syntax.kind != ast::SyntaxKind::WherePred ||
            syntax.payload.words[ast::kWherePredKindWord] !=
                static_cast<uint32_t>(ast::WhereBoundKind::Implements)) {
          return zc::none;
        }
        const ast::NodeId subject(syntax.payload.words[ast::kWherePredTyWord]);
        const ast::NodeId bound(syntax.payload.words[ast::kWherePredBoundWord]);
        ZC_IF_SOME(parameter, whereParameterName(tree, subject)) {
          ZC_IF_SOME(index, indices.find(parameter.value)) {
            const auto& boundSyntax = tree.node(bound);
            // Declaration signatures publish resolved where predicates on
            // their own generic parameters.
            if (boundSyntax.kind == ast::SyntaxKind::NamedTypeExpr &&
                typeBuilder.definitionAtPath(ast::NodeId(
                    boundSyntax.payload.words[ast::kNamedTypeExprPathWord])) == zc::none) {
              continue;
            }
            whereBounds[index].add(bound);
          }
        }
      }
    }
  }
  for (size_t index = 0; index < entries.size(); ++index) {
    const auto& entry = entries[index];
    if (!tree.contains(entry.node) ||
        tree.node(entry.node).kind != ast::SyntaxKind::GenericTypeParam) {
      return zc::none;
    }
    const auto& syntax = tree.node(entry.node);
    zc::Vector<InterfaceInstantiation> bounds;
    zc::Vector<identity::DefId> markerBounds;
    zc::Vector<ast::NodeId> parameterBounds;
    const ast::NodeId boundListNode(syntax.payload.words[ast::kGenericTypeParamBoundsIdWord]);
    if (tree.contains(boundListNode)) {
      const auto& boundListSyntax = tree.node(boundListNode);
      if (boundListSyntax.kind != ast::SyntaxKind::TypeParameterBoundList) return zc::none;
      const ast::NodeList boundNodes{
          boundListSyntax.payload.words[ast::kTypeParameterBoundListBoundsFirstWord],
          boundListSyntax.payload.words[ast::kTypeParameterBoundListBoundsSizeWord]};
      if (!tree.contains(boundNodes) || boundNodes.empty()) return zc::none;
      parameterBounds.addAll(tree.list(boundNodes));
    }
    if (!whereBounds.empty()) parameterBounds.addAll(whereBounds[index].asPtr());
    for (const auto boundNode : parameterBounds) {
      auto boundInterface = typeBuilder.buildGenericBound(boundNode);
      if (boundInterface == zc::none) {
        if (!listFailures.empty()) {
          return SourceGenericParametersBuildResult(SourceListRejected{zc::mv(listFailures)});
        }
        return zc::none;
      }
      ZC_IF_SOME(value, boundInterface) {
        auto shape = input.markerShapes.shape(value.interface);
        if (shape == zc::none) return zc::none;
        ZC_IF_SOME(kind, shape) {
          if (kind == InterfaceMarkerShape::ClosedMarker) {
            if (!value.arguments.empty()) return zc::none;
            bool duplicateMarker = false;
            for (const auto existing : markerBounds) {
              if (existing == value.interface) {
                duplicateMarker = true;
                break;
              }
            }
            if (duplicateMarker) {
              auto failure =
                  signatureSourceFailure(SignatureSourceDiagnostic::DuplicateInterfaceBound,
                                         input.boundModule, entry.node, boundNode);
              if (failure == zc::none) return zc::none;
              ZC_IF_SOME(duplicate, failure) {
                duplicate.arguments.add(
                    SignatureSourceArgument(SignatureDefinitionDisplayArg{value.interface}));
                listFailures.add(zc::mv(duplicate));
              }
              continue;
            }
            markerBounds.add(value.interface);
          } else if (kind == InterfaceMarkerShape::Behavior) {
            bool duplicateBound = false;
            for (const auto& existing : bounds) {
              if (existing.interface == value.interface) {
                duplicateBound = true;
                break;
              }
            }
            if (duplicateBound) {
              auto failure =
                  signatureSourceFailure(SignatureSourceDiagnostic::DuplicateInterfaceBound,
                                         input.boundModule, entry.node, boundNode);
              if (failure == zc::none) return zc::none;
              ZC_IF_SOME(duplicate, failure) {
                duplicate.arguments.add(
                    SignatureSourceArgument(SignatureDefinitionDisplayArg{value.interface}));
                listFailures.add(zc::mv(duplicate));
              }
              continue;
            }
            bounds.add(zc::mv(value));
          } else {
            // The interface definition emits the generic-marker diagnostic.
            // Suppress this dependent signature until that failure is drained.
            return SourceGenericParametersBuildResult(SourceListRejected{zc::mv(listFailures)});
          }
        }
      }
    }
    if (!listFailures.empty()) {
      return SourceGenericParametersBuildResult(SourceListRejected{zc::mv(listFailures)});
    }
    zc::Maybe<identity::SemanticTypeId> defaultType;
    const ast::NodeId defaultNode(syntax.payload.words[ast::kGenericTypeParamDefaultTyWord]);
    if (tree.contains(defaultNode)) {
      auto builtDefault = isAlias ? typeBuilder.buildAliasDefault(defaultNode, index)
                                  : typeBuilder.build(defaultNode);
      if (builtDefault == zc::none) {
        if (!listFailures.empty()) {
          return SourceGenericParametersBuildResult(SourceListRejected{zc::mv(listFailures)});
        }
        return zc::none;
      }
      ZC_IF_SOME(value, builtDefault) { defaultType = value.type; }
    }
    // Canonical encoding requires the behavior bounds in ascending canonical
    // order; the source `A + B` order is arbitrary. Marker bounds are sorted by
    // their definition key with the same comparator.
    struct SortedParameterBound final {
      InterfaceInstantiation instantiation;
      zc::Array<uint8_t> record;
    };
    zc::Vector<SortedParameterBound> sortedBounds(bounds.size());
    for (auto& bound : bounds) {
      auto record = SignatureFactsCanonicalCodec::encodeInterfaceInstantiation(
          bound, input.boundModule.module(), input.identities, input.semanticTypes);
      if (record == zc::none) { return zc::none; }
      sortedBounds.add(SortedParameterBound{zc::mv(bound), zc::mv(ZC_ASSERT_NONNULL(record))});
    }
    basic::stableSort(sortedBounds.asPtr(), [](const auto& left, const auto& right) {
      return lessBytes(left.record.asPtr(), right.record.asPtr());
    });
    bounds = zc::Vector<InterfaceInstantiation>(sortedBounds.size());
    for (auto& bound : sortedBounds) { bounds.add(zc::mv(bound.instantiation)); }
    struct SortedParameterMarker final {
      identity::DefId marker;
      zc::Array<uint8_t> key;
    };
    zc::Vector<SortedParameterMarker> sortedMarkers(markerBounds.size());
    for (const auto marker : markerBounds) {
      auto markerEntry = input.identities.definition(marker);
      if (markerEntry == zc::none) { return zc::none; }
      identity::CanonicalEncoder markerEncoder;
      ZC_ASSERT_NONNULL(markerEntry).key().encode(markerEncoder);
      sortedMarkers.add(SortedParameterMarker{marker, markerEncoder.finish()});
    }
    basic::stableSort(sortedMarkers.asPtr(), [](const auto& left, const auto& right) {
      return lessBytes(left.key.asPtr(), right.key.asPtr());
    });
    markerBounds = zc::Vector<identity::DefId>(sortedMarkers.size());
    for (const auto& marker : sortedMarkers) { markerBounds.add(marker.marker); }
    signatures.add(GenericParameterSignature{entry.key.clone(), static_cast<uint32_t>(index),
                                             zc::mv(bounds), zc::mv(markerBounds),
                                             zc::mv(defaultType)});
  }
  return SourceGenericParametersBuildResult(
      BuiltSourceGenericParameters{zc::mv(identities), zc::mv(signatures)});
}

zc::Maybe<SourceCallableParametersBuildResult> buildCallableParameters(
    const SignatureFactsBuildInput& input, identity::DefId owner, ast::NodeId parameterListNode,
    zc::ArrayPtr<const identity::GenericParameterId> genericParameters,
    zc::Maybe<identity::DefId> contextualInterface) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(parameterListNode) ||
      tree.node(parameterListNode).kind != ast::SyntaxKind::FunctionParameterList) {
    return zc::none;
  }
  const auto& parameterListSyntax = tree.node(parameterListNode);
  const ast::NodeList parameterNodes{
      parameterListSyntax.payload.words[ast::kFunctionParameterListParamsFirstWord],
      parameterListSyntax.payload.words[ast::kFunctionParameterListParamsSizeWord]};
  if (!tree.contains(parameterNodes) || parameterNodes.size > UINT32_MAX) return zc::none;

  zc::Maybe<const identity::DefinitionKey&> ownerKey;
  zc::Maybe<ast::NodeId> ownerNode;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.definition != owner) continue;
    if (ownerKey != zc::none) return zc::none;
    ownerKey = definition.key;
    ownerNode = definition.node;
  }
  if (ownerKey == zc::none) return zc::none;

  struct ParameterEntry final {
    identity::CallableParameterKey key;
    ast::NodeId node;
    uint32_t ordinal;
  };
  zc::Vector<ParameterEntry> entries;
  ZC_IF_SOME(expectedOwner, ownerKey) {
    for (const auto& entry : input.boundModule.definitions().callableParameters()) {
      if (entry.record.position().kind() != identity::CallableParameterPositionKind::Ordinary ||
          entry.record.owner() != expectedOwner) {
        continue;
      }
      auto key = materializedCallableParameterKey(input.identities, entry);
      auto ordinal = entry.record.position().ordinal();
      if (key == zc::none || ordinal == zc::none) return zc::none;
      ZC_IF_SOME(value, key) {
        ZC_IF_SOME(position, ordinal) {
          entries.add(ParameterEntry{zc::mv(value), entry.node, position});
        }
      }
    }
  }
  if (entries.size() > parameterNodes.size || parameterNodes.size - entries.size() > 1) {
    return zc::none;
  }
  const size_t receiverCount = parameterNodes.size - entries.size();
  basic::stableSort(entries.asPtr(), [](const auto& left, const auto& right) {
    return left.ordinal < right.ordinal;
  });
  for (size_t index = 0; index < entries.size(); ++index) {
    if (entries[index].ordinal != index ||
        entries[index].node != tree.list(parameterNodes)[receiverCount + index]) {
      return zc::none;
    }
  }

  zc::Vector<SignatureSourceFailureRef> listFailures;
  // The task handle is a capability gate in every signature position, not only
  // in returns and fields: the i64-only task slice admits the handle only where
  // the spawn/join rail produces it, so a parameter that names it must be
  // declined as a concurrency gap rather than admitted as an ordinary nominal.
  zc::Maybe<identity::SemanticTypeId> parameterTaskHandleType;
  if (input.intrinsicRoleRegistry != nullptr) {
    parameterTaskHandleType =
        input.intrinsicRoleRegistry->handleTypeOf(ast::CoreIntrinsicRole::TaskSpawn);
  }
  SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                genericParameters, listFailures, contextualInterface,
                                parameterTaskHandleType, input.importedSignatures, false,
                                &input.markerShapes);
  zc::Vector<ParameterSignature> parameters(entries.size());
  for (const auto& entry : entries) {
    if (!tree.contains(entry.node) ||
        tree.node(entry.node).kind != ast::SyntaxKind::FunctionParameterDecl) {
      return zc::none;
    }
    const auto& syntax = tree.node(entry.node);
    if (tree.contains(ast::NodeId(syntax.payload.words[ast::kFunctionParameterDeclDefaultWord]))) {
      // Default argument values are grammar the signature layer accepts but the
      // lowered surface does not implement yet. Drain the owning callable as
      // ZOM4099 on the defaulted parameter instead of returning a structural
      // none that becomes a MissingRequiredFact invariant.
      ZC_IF_SOME(owner, ownerNode) {
        auto failure =
            signatureSourceFailure(SignatureSourceDiagnostic::FunctionBodySemanticsUnavailable,
                                   input.boundModule, owner, entry.node);
        if (failure == zc::none) return zc::none;
        ZC_IF_SOME(value, failure) { listFailures.add(zc::mv(value)); }
      }
      return SourceCallableParametersBuildResult(SourceListRejected{zc::mv(listFailures)});
    }
    auto label = identity::SemanticIdentifier::fromCanonical(
        tree.ident(ast::IdentId(syntax.payload.words[ast::kFunctionParameterDeclNameWord])));
    auto type =
        typeBuilder.build(ast::NodeId(syntax.payload.words[ast::kFunctionParameterDeclTyWord]));
    if (label == zc::none || type == zc::none) {
      if (!listFailures.empty()) {
        return SourceCallableParametersBuildResult(SourceListRejected{zc::mv(listFailures)});
      }
      return zc::none;
    }
    ZC_IF_SOME(labelValue, label) {
      ZC_IF_SOME(typeValue, type) {
        ParameterMode mode = ParameterMode::Value;
        auto typeData = input.semanticTypes.get(typeValue.type);
        if (!typeData.is<type::SemanticTypeLookup>()) return zc::none;
        const auto& semanticType = typeData.get<type::SemanticTypeLookup>().data();
        if (semanticType.is<type::semantic::ReferenceTypeData>()) {
          mode = semanticType.get<type::semantic::ReferenceTypeData>().mutability ==
                         type::semantic::Mutability::Mutable
                     ? ParameterMode::MutableReference
                     : ParameterMode::SharedReference;
        }
        parameters.add(
            ParameterSignature{entry.key.clone(), zc::mv(labelValue), typeValue.type, mode, false});
      }
    }
  }
  return SourceCallableParametersBuildResult(zc::mv(parameters));
}

zc::Maybe<ReceiverSignature> buildCallableReceiver(const SignatureFactsBuildInput& input,
                                                   identity::DefId owner) {
  auto authority = input.identities.definitionAuthority(owner);
  if (authority == zc::none) return zc::none;
  ZC_IF_SOME(value, authority) {
    if (!value.verify()) return zc::none;
    auto overload = value.overloadHeaderAuthority();
    if (overload == zc::none || !ZC_ASSERT_NONNULL(overload).verify()) return zc::none;
    auto receiverShape = ZC_ASSERT_NONNULL(overload).header().receiver();

    zc::Maybe<const identity::DefinitionKey&> ownerKey;
    for (const auto& definition : input.boundModule.definitions().definitions()) {
      if (definition.definition != owner) continue;
      if (ownerKey != zc::none) return zc::none;
      ownerKey = definition.key;
    }
    if (ownerKey == zc::none) return zc::none;

    zc::Maybe<identity::CallableParameterKey> receiver;
    ZC_IF_SOME(expectedOwner, ownerKey) {
      for (const auto& parameter : input.boundModule.definitions().callableParameters()) {
        if (parameter.record.owner() != expectedOwner ||
            parameter.record.position().kind() !=
                identity::CallableParameterPositionKind::Receiver) {
          continue;
        }
        if (receiver != zc::none) return zc::none;
        receiver = materializedCallableParameterKey(input.identities, parameter);
        if (receiver == zc::none) return zc::none;
      }
    }
    if (receiverShape == zc::none) {
      if (receiver != zc::none) return zc::none;
      return zc::none;
    }
    if (receiver == zc::none) return zc::none;

    ZC_IF_SOME(shape, receiverShape) {
      ZC_IF_SOME(parameter, receiver) {
        switch (shape) {
          case identity::ReceiverShape::Shared:
            return ReceiverSignature{zc::mv(parameter), ReceiverMode::Shared};
          case identity::ReceiverShape::Mutable:
            return ReceiverSignature{zc::mv(parameter), ReceiverMode::Mutable};
          case identity::ReceiverShape::Move:
            return ReceiverSignature{zc::mv(parameter), ReceiverMode::Move};
        }
      }
    }
  }
  ZC_UNREACHABLE
}

}  // namespace detail

}  // namespace zomlang::compiler::checker::signature
