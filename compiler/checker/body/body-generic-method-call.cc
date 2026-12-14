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
// See the License for the specific language governing permissions and
// limitations under the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/body/body-generic-bounds.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::body::detail {

namespace {

using signature::CallableSignature;
using signature::ImplHead;
using signature::ReceiverMode;

struct GenericMethodCandidate final {
  identity::DefId method;
  const CallableSignature* callable;
  zc::Maybe<identity::ImplId> impl;
};

/// \brief Finds the unique method definition owned by one implementation
/// authority and carrying \p memberName. The scan mirrors
/// `implMethodCallShapeForImpl`: impl methods are module-scope definitions
/// matched through the stable implementation owner chain.
zc::Maybe<identity::DefId> findImplMethod(const BodyCheckingInput& input, identity::ImplId impl,
                                          zc::StringPtr memberName) {
  auto implEntry = input.identities.implementation(impl);
  if (implEntry == zc::none) return zc::none;
  const auto& implKey = ZC_ASSERT_NONNULL(implEntry).key();
  zc::Maybe<identity::DefId> selected;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.record.kind() != identity::DefinitionKind::Method ||
        definition.record.name() != memberName) {
      continue;
    }
    bool ownedByImpl = false;
    for (const auto& owner : definition.record.owners()) {
      if (owner.kind() == identity::EnclosingStableOwnerKind::Implementation) {
        ZC_IF_SOME(ownerImplKey, owner.implKey()) {
          if (ownerImplKey == implKey) ownedByImpl = true;
        }
      }
    }
    if (!ownedByImpl) continue;
    if (selected != zc::none) return zc::none;
    selected = definition.definition;
  }
  return selected;
}

/// \brief Looks up a module-scope callable signature for an impl method,
/// consulting local facts first and the requester-scoped imported view second.
const CallableSignature* findMethodCallable(const BodyCheckingInput& input,
                                            identity::DefId method) {
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != method ||
        !semanticSignature.payload.variant().is<CallableSignature>()) {
      continue;
    }
    return &semanticSignature.payload.variant().get<CallableSignature>();
  }
  auto imported = input.importedSignatures.lookupDefinition(method);
  if (imported != zc::none &&
      ZC_ASSERT_NONNULL(imported).payload.variant().is<CallableSignature>()) {
    return &ZC_ASSERT_NONNULL(imported).payload.variant().get<CallableSignature>();
  }
  return nullptr;
}

void addCandidate(zc::Vector<GenericMethodCandidate>& candidates, identity::DefId method,
                  const CallableSignature* callable, zc::Maybe<identity::ImplId> impl) {
  if (callable == nullptr || callable->genericParameters.empty() ||
      callable->receiver == zc::none) {
    return;
  }
  for (const auto& existing : candidates) {
    if (existing.method == method) return;
  }
  candidates.add(GenericMethodCandidate{method, callable, zc::mv(impl)});
}

bool methodSurfaceAdmitted(const CallableSignature& callable) {
  if (callable.receiver == zc::none || callable.raises != zc::none || callable.abi != zc::none ||
      callable.genericParameters.empty()) {
    return false;
  }
  ZC_IF_SOME(receiver, callable.receiver) {
    // The closed-receiver mono slice lowers borrowed receivers (&S / &mut S).
    if (receiver.mode != ReceiverMode::Shared && receiver.mode != ReceiverMode::Mutable) {
      return false;
    }
  }
  for (const auto& generic : callable.genericParameters) {
    if (generic.defaultType != zc::none) return false;
  }
  for (const auto& parameter : callable.parameters) {
    if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value) return false;
  }
  return true;
}

/// \brief Infers the method substitution, solves bounds, and builds the ground
/// receiver-call shape for one selected generic method.
zc::Maybe<zc::OneOf<ConcreteMethodCallShape, checked::CheckedFactsSourceRejected>>
resolveAdmittedMethod(const BodyCheckingInput& input, const BodyProductionSite& diagnosticSite,
                      uint32_t ownerOrdinal,
                      zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
                      ast::NodeId callNode, ast::NodeId receiverNode,
                      identity::SemanticTypeId concreteType, const CallableSignature& callable,
                      identity::DefId method, zc::Maybe<identity::ImplId> impl) {
  const auto& tree = input.boundModule.tree();
  const auto& call = tree.node(callNode);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  const auto argumentNodes = tree.list(arguments);
  const auto typeArgumentNodes = tree.list(typeArguments);
  if (argumentNodes.size() != callable.parameters.size()) {
    return zc::OneOf<ConcreteMethodCallShape, checked::CheckedFactsSourceRejected>(
        rejectCallArgumentCount(diagnosticSite, ownerOrdinal, callable.parameters.size(),
                                argumentNodes.size()));
  }

  zc::Vector<identity::SemanticTypeId> binding;
  binding.reserve(callable.genericParameters.size());
  for (size_t index = 0; index < callable.genericParameters.size(); ++index) {
    binding.add(identity::SemanticTypeId{});
  }
  auto genericIndex = [&](const identity::GenericParameterKey& key) -> zc::Maybe<size_t> {
    for (size_t index = 0; index < callable.genericParameters.size(); ++index) {
      if (callable.genericParameters[index].parameter == key) return index;
    }
    return zc::none;
  };
  auto bindGround =
      [&](size_t generic,
          identity::SemanticTypeId ground) -> zc::Maybe<checked::CheckedFactsSourceRejected> {
    if (binding[generic].isValid()) {
      if (binding[generic] != ground) {
        return zc::Maybe<checked::CheckedFactsSourceRejected>(
            rejectCannotUnifyTypes(diagnosticSite, ownerOrdinal, binding[generic], ground));
      }
    } else {
      binding[generic] = ground;
    }
    return zc::none;
  };

  if (!typeArguments.empty()) {
    if (typeArgumentNodes.size() != callable.genericParameters.size()) {
      return zc::OneOf<ConcreteMethodCallShape, checked::CheckedFactsSourceRejected>(
          rejectExplicitTypeArgumentCount(diagnosticSite, ownerOrdinal,
                                          callable.genericParameters.size(),
                                          typeArgumentNodes.size()));
    }
    for (size_t index = 0; index < typeArgumentNodes.size(); ++index) {
      auto resolved = probeSourceType(input.boundModule, input.identities, input.semanticTypes,
                                      typeArgumentNodes[index], &input.importedSignatures);
      if (resolved == zc::none) return zc::none;
      binding[index] = ZC_ASSERT_NONNULL(resolved);
    }
  } else {
    // Every value parameter that is a bare method type parameter contributes
    // an inference constraint from its argument's resolved node type.
    for (size_t index = 0; index < callable.parameters.size(); ++index) {
      const auto parameterData = lookupTypeData(input, callable.parameters[index].type);
      if (parameterData == zc::none) return zc::none;
      const auto& data = ZC_ASSERT_NONNULL(parameterData);
      if (!data.is<type::semantic::TypeParameterTypeData>()) continue;
      const auto generic =
          genericIndex(data.get<type::semantic::TypeParameterTypeData>().parameter);
      if (generic == zc::none) return zc::none;
      const auto argumentNode = argumentNodes[index];
      zc::Maybe<identity::SemanticTypeId> produced;
      for (const auto& entry : nodeTypes) {
        if (entry.key == argumentNode) {
          produced = entry.value;
          break;
        }
      }
      if (produced == zc::none && tree.contains(argumentNode) &&
          tree.node(argumentNode).kind == ast::SyntaxKind::IdentExpr) {
        // A scalar local argument is inferred from its binding/initializer
        // even when the reference node type has not been produced yet.
        produced = ownerLocalReferenceType(input, argumentNode, nodeTypes);
      }
      if (produced == zc::none && tree.contains(argumentNode) &&
          tree.node(argumentNode).kind == ast::SyntaxKind::IdentExpr) {
        // An enclosing callable parameter is resolved from its signature.
        produced = callableParameterReferenceType(input, argumentNode);
      }
      if (produced == zc::none) return zc::none;
      ZC_IF_SOME(conflict, bindGround(ZC_ASSERT_NONNULL(generic), ZC_ASSERT_NONNULL(produced))) {
        return zc::OneOf<ConcreteMethodCallShape, checked::CheckedFactsSourceRejected>(
            zc::mv(conflict));
      }
    }
  }

  for (size_t index = 0; index < binding.size(); ++index) {
    if (binding[index].isValid()) continue;
    const auto& key = callable.genericParameters[index].parameter;
    auto parametric = internTypeData(
        input, type::semantic::TypeData(type::semantic::TypeParameterTypeData{key.clone()}));
    if (parametric == zc::none) return zc::none;
    return zc::OneOf<ConcreteMethodCallShape, checked::CheckedFactsSourceRejected>(
        rejectCannotInferTypeParameter(diagnosticSite, ownerOrdinal,
                                       ZC_ASSERT_NONNULL(parametric)));
  }

  zc::Vector<type::semantic::TypeSubstitution> substitutions;
  zc::Vector<identity::GenericParameterKey> parameterKeys;
  bool carrierAdmitted = true;
  for (size_t index = 0; index < binding.size(); ++index) {
    const auto argument = lookupTypeData(input, binding[index]);
    if (argument == zc::none) return zc::none;
    if (!isMonoSliceCarrier(ZC_ASSERT_NONNULL(argument))) carrierAdmitted = false;
    parameterKeys.add(callable.genericParameters[index].parameter.clone());
    substitutions.add(type::semantic::TypeSubstitution{
        callable.genericParameters[index].parameter.clone(), binding[index]});
  }

  auto boundsResolution = solveGenericCallBounds(input, callable, binding.asPtr());
  if (boundsResolution == zc::none) return zc::none;
  GenericBoundsSolution boundsSolution = zc::mv(ZC_ASSERT_NONNULL(boundsResolution));

  zc::Vector<identity::SemanticTypeId> substitutedParameters;
  for (const auto& parameter : callable.parameters) {
    auto substituted =
        type::semantic::substituteType(input.semanticTypes, parameter.type, substitutions.asPtr());
    if (!substituted.template is<identity::SemanticTypeId>()) return zc::none;
    substitutedParameters.add(substituted.template get<identity::SemanticTypeId>());
  }
  auto substitutedSuccess =
      type::semantic::substituteType(input.semanticTypes, callable.success, substitutions.asPtr());
  if (!substitutedSuccess.template is<identity::SemanticTypeId>()) return zc::none;
  const auto successId = substitutedSuccess.template get<identity::SemanticTypeId>();
  {
    const auto successData = lookupTypeData(input, successId);
    if (successData == zc::none) return zc::none;
    carrierAdmitted =
        isMonoSliceCarrier(ZC_ASSERT_NONNULL(successData), /*unitResult=*/true) && carrierAdmitted;
  }

  const auto receiverMode = ZC_ASSERT_NONNULL(callable.receiver).mode;
  const auto receiverMutability = receiverMode == ReceiverMode::Mutable
                                      ? type::semantic::Mutability::Mutable
                                      : type::semantic::Mutability::Const;
  auto canonicalReceiver = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{receiverMutability, concreteType}));
  if (!canonicalReceiver.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto receiverParameter = input.semanticTypes.intern(
      zc::mv(canonicalReceiver).get<type::semantic::CanonicalTypeData>());
  if (!receiverParameter.is<type::SemanticTypeInterned>()) return zc::none;
  const auto receiverParameterType = receiverParameter.get<type::SemanticTypeInterned>().id;

  zc::Vector<identity::SemanticTypeId> canonicalParameters;
  for (const auto parameter : substitutedParameters) canonicalParameters.add(parameter);
  zc::Maybe<identity::SemanticTypeId> noRaises;
  auto canonicalCallee = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::FunctionTypeData{zc::mv(canonicalParameters), successId, zc::mv(noRaises)}));
  if (!canonicalCallee.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto internedCallee =
      input.semanticTypes.intern(zc::mv(canonicalCallee).get<type::semantic::CanonicalTypeData>());
  if (!internedCallee.is<type::SemanticTypeInterned>()) return zc::none;

  checked::SubstitutionData substitutionData{zc::mv(parameterKeys), zc::mv(binding)};
  ConcreteMethodCallShape shape{receiverNode,
                                method,
                                concreteType,
                                receiverParameterType,
                                internedCallee.get<type::SemanticTypeInterned>().id,
                                successId,
                                receiverMode,
                                zc::mv(substitutedParameters),
                                zc::mv(impl),
                                zc::Maybe<identity::DefId>(),
                                zc::Maybe<checked::SubstitutionData>(zc::mv(substitutionData)),
                                zc::mv(boundsSolution.witnesses),
                                carrierAdmitted,
                                boundsSolution.disposition,
                                boundsSolution.missingBound,
                                boundsSolution.missingSubject};
  return zc::OneOf<ConcreteMethodCallShape, checked::CheckedFactsSourceRejected>(zc::mv(shape));
}

}  // namespace

zc::Maybe<zc::OneOf<ConcreteMethodCallShape, checked::CheckedFactsSourceRejected>>
resolveGenericMethodCall(const BodyCheckingInput& input, ast::NodeId callNode,
                         const BodyProductionSite& diagnosticSite, uint32_t ownerOrdinal,
                         zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
                         zc::Maybe<ast::NodeId>* immutableReceiver) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId calleeNode(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(calleeNode) ||
      tree.node(calleeNode).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !tree.contains(arguments)) {
    return zc::none;
  }
  const auto& member = tree.node(calleeNode);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) == zc::none) {
    return zc::none;
  }
  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  const auto receiverSourceType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  if (receiverSourceType == zc::none) return zc::none;
  auto receiverLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverSourceType));
  if (!receiverLookup.is<type::SemanticTypeLookup>() ||
      !receiverLookup.get<type::SemanticTypeLookup>()
           .data()
           .is<type::semantic::NominalTypeData>()) {
    return zc::none;
  }
  const auto& nominal =
      receiverLookup.get<type::SemanticTypeLookup>().data().get<type::semantic::NominalTypeData>();
  // This slice admits a closed concrete receiver nominal only. A generic
  // nominal (`Box<T>`) keeps the existing narrow Move-self rail or drain.
  if (!nominal.arguments.empty()) return zc::none;
  const identity::SemanticTypeId concreteType = ZC_ASSERT_NONNULL(receiverSourceType);
  const bool receiverLocalIsMutable = isMutableOwnerLocal(input.boundModule, receiverNode);

  auto checkMutability = [&](const CallableSignature& callable) -> bool {
    ZC_IF_SOME(receiver, callable.receiver) {
      if (receiver.mode == ReceiverMode::Mutable && !receiverLocalIsMutable) {
        // The genuine mutability error is projected by the caller as ZOM4024.
        if (immutableReceiver != nullptr) *immutableReceiver = receiverNode;
        return false;
      }
    }
    return true;
  };

  // An inherent method declared on the nominal always wins over a same-named
  // trait-impl method, matching the non-generic cascade precedence.
  zc::Vector<GenericMethodCandidate> inherent;
  if (const auto* nominalFacts = lookupNominalSignature(input, nominal.definition)) {
    for (const auto candidate : nominalFacts->members) {
      if (!memberIsNamedMethod(input, candidate, memberName)) continue;
      const auto* callable = lookupMemberCallable(input, candidate, nominal.definition);
      addCandidate(inherent, candidate, callable, zc::Maybe<identity::ImplId>());
    }
  }
  if (!inherent.empty()) {
    if (inherent.size() > 1) return zc::none;
    const auto& selected = inherent[0];
    const CallableSignature& callable = *selected.callable;
    if (!methodSurfaceAdmitted(callable) || !checkMutability(callable)) return zc::none;
    return resolveAdmittedMethod(input, diagnosticSite, ownerOrdinal, nodeTypes, callNode,
                                 receiverNode, concreteType, callable, selected.method,
                                 selected.impl);
  }

  // No inherent candidate: resolve the unique generic trait/impl method for
  // this concrete receiver.
  zc::Vector<GenericMethodCandidate> candidates;
  for (const ImplHead& head : input.coherence.implHeads()) {
    if (head.selfType != concreteType || !head.genericParameters.empty()) continue;
    if (!implDeclaresMethod(input, head.impl, memberName)) continue;
    ZC_IF_SOME(method, findImplMethod(input, head.impl, memberName)) {
      addCandidate(candidates, method, findMethodCallable(input, method),
                   zc::Maybe<identity::ImplId>(head.impl));
    }
  }
  if (candidates.size() == 0 || candidates.size() > 1) return zc::none;
  const auto& selected = candidates[0];
  const CallableSignature& callable = *selected.callable;
  if (!methodSurfaceAdmitted(callable) || !checkMutability(callable)) return zc::none;

  return resolveAdmittedMethod(input, diagnosticSite, ownerOrdinal, nodeTypes, callNode,
                               receiverNode, concreteType, callable, selected.method,
                               selected.impl);
}

}  // namespace zomlang::compiler::checker::body::detail
