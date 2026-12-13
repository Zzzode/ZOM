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
#include "compiler/basic/extern-contract.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts-build-internal.h"

namespace zomlang::compiler::checker::signature {

namespace detail {

namespace {

zc::OneOf<identity::SemanticTypeId, identity::IdentityInvariant> internUnitType(
    type::SemanticTypeStore& semanticTypes) {
  auto admitted = semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Unit}));
  if (admitted.is<identity::IdentityInvariant>()) {
    return zc::mv(admitted.get<identity::IdentityInvariant>());
  }
  auto interned = semanticTypes.intern(zc::mv(admitted.get<type::semantic::CanonicalTypeData>()));
  if (interned.is<identity::IdentityInvariant>()) {
    return zc::mv(interned.get<identity::IdentityInvariant>());
  }
  return interned.get<type::SemanticTypeInterned>().id;
}

/// \brief The single edition that admits declaration-level intrinsics. The
/// gate is fail-closed: an absent edition cannot reach this phase because the
/// manifest parser rejects a missing edition key, an unsupported edition is
/// rejected at parse time, and any future edition must be admitted explicitly
/// by changing this exact comparison rather than inheriting admission.
constexpr uint32_t kIntrinsicEditionYear = 2026;

/// \brief True only for the trusted core toolchain crate on the exact
/// intrinsic-admitting edition; the component and edition gate is fail-closed
/// with no default-allow path that a later change could tighten.
bool admitsIntrinsic(const identity::CrateKey& crate) {
  return crate.unit().kind() == identity::CompilationUnitKind::Toolchain &&
         crate.unit().toolchain().component() == identity::ToolchainComponent::Core &&
         crate.semanticOptions().editionYear() == kIntrinsicEditionYear;
}

/// \brief Inverse of the binder producer's +1 canonical offset: canonical
/// tags start at 0x01 while the ast enum keeps a None=0 zero value.
ast::CoreIntrinsicRole astRoleFromCanonical(identity::CoreIntrinsicRole canonical) {
  return static_cast<ast::CoreIntrinsicRole>(static_cast<uint8_t>(canonical));
}

/// \brief True when `type` is the i64 primitive, the single RFC 0066 task
/// carrier width. The check is a direct structural inspection of the interned
/// type, so it needs no pattern-matching engine or expected-type construction.
bool isI64SemanticType(const type::SemanticTypeStore& semanticTypes,
                       identity::SemanticTypeId type) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  return data.is<type::semantic::PrimitiveTypeData>() &&
         data.get<type::semantic::PrimitiveTypeData>().kind == type::semantic::PrimitiveKind::I64;
}

/// \brief Verifies one core intrinsic declaration against the closed contract
/// registered for its role. The two task roles are the only enumerators, and
/// both admit only the i64 carrier:
///   task_join  : (handle: i64) -> i64
///   task_spawn : (entry: fn(i64) -> i64, argument: i64) -> <one-i64-arg nominal>
/// The spawn handle nominal is not pinned by DefId: the role registry already
/// guarantees this single core declaration is the task spawn, so the contract
/// pins its shape (a nominal over one ground i64 argument), which is the
/// width-mismatch bug class ZOM4138 exists to catch. Receiver, raises, ABI,
/// method generics, and non-value parameter modes are all rejected.
bool intrinsicRoleContractMatches(ast::CoreIntrinsicRole role,
                                  zc::ArrayPtr<const ParameterSignature> parameters,
                                  zc::ArrayPtr<const GenericParameterSignature> genericParameters,
                                  const zc::Maybe<ReceiverSignature>& receiver,
                                  identity::SemanticTypeId success,
                                  const zc::Maybe<identity::SemanticTypeId>& raises,
                                  const type::SemanticTypeStore& semanticTypes) {
  if (receiver != zc::none || raises != zc::none || genericParameters.size() != 0) return false;
  for (const auto& parameter : parameters) {
    if (parameter.mode != ParameterMode::Value) return false;
  }
  if (role == ast::CoreIntrinsicRole::TaskJoin) {
    return parameters.size() == 1 && isI64SemanticType(semanticTypes, parameters[0].type) &&
           isI64SemanticType(semanticTypes, success);
  }
  if (role == ast::CoreIntrinsicRole::TaskSpawn) {
    if (parameters.size() != 2 || !isI64SemanticType(semanticTypes, parameters[1].type)) {
      return false;
    }
    auto entryLookup = semanticTypes.get(parameters[0].type);
    if (!entryLookup.is<type::SemanticTypeLookup>()) return false;
    const auto& entryData = entryLookup.get<type::SemanticTypeLookup>().data();
    if (!entryData.is<type::semantic::FunctionTypeData>()) return false;
    const auto& entry = entryData.get<type::semantic::FunctionTypeData>();
    if (entry.raises != zc::none || entry.parameters.size() != 1 ||
        !isI64SemanticType(semanticTypes, entry.parameters[0]) ||
        !isI64SemanticType(semanticTypes, entry.success)) {
      return false;
    }
    auto handleLookup = semanticTypes.get(success);
    if (!handleLookup.is<type::SemanticTypeLookup>()) return false;
    const auto& handleData = handleLookup.get<type::SemanticTypeLookup>().data();
    if (!handleData.is<type::semantic::NominalTypeData>()) return false;
    const auto& handle = handleData.get<type::semantic::NominalTypeData>();
    return handle.arguments.size() == 1 && isI64SemanticType(semanticTypes, handle.arguments[0]);
  }
  return false;
}

// Only direct references reach the borrow checker, which diagnoses their
// missing extern contract before body checking. Raw pointers carry no region.
bool admitsExternType(const ast::Tree& tree, ast::NodeId node, bool result) {
  if (!tree.contains(node)) return result;
  const auto& syntax = tree.node(node);
  if (syntax.kind == ast::SyntaxKind::ReferenceTypeExpr) return true;
  if (syntax.kind == ast::SyntaxKind::TupleTypeExpr) {
    return result && syntax.payload.words[ast::kTupleTypeExprElemsSizeWord] == 0;
  }
  while (tree.contains(node) && tree.node(node).kind == ast::SyntaxKind::RawPointerTypeExpr) {
    node = ast::NodeId(tree.node(node).payload.words[ast::kRawPointerTypeExprElemWord]);
    result = false;
  }
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::PredefinedTypeExpr) {
    return false;
  }
  auto kind = SourceTypeBuilder::primitiveKindForWord(
      tree.node(node).payload.words[ast::kPredefinedTypeExprKindWord]);
  ZC_IF_SOME(primitive, kind) {
    switch (primitive) {
      case PrimitiveKind::I8:
      case PrimitiveKind::I16:
      case PrimitiveKind::I32:
      case PrimitiveKind::I64:
      case PrimitiveKind::U8:
      case PrimitiveKind::U16:
      case PrimitiveKind::U32:
      case PrimitiveKind::U64:
      case PrimitiveKind::F32:
      case PrimitiveKind::F64:
      case PrimitiveKind::Bool:
      case PrimitiveKind::Char:
        return true;
      case PrimitiveKind::Unit:
        return result;
      default:
        return false;
    }
  }
  return false;
}

bool admitsExternFunction(const ast::Tree& tree, const ast::Node& declaration,
                          ast::NodeList parameters, ast::NodeId returnType,
                          ast::NodeId raisesType) {
  const auto symbol = tree.ident(ast::IdentId(declaration.payload.words[ast::kExternDeclNameWord]));
  if (!basic::isCIdentifier(symbol) || symbol.startsWith(basic::kRuntimeReferenceDomain) ||
      parameters.size > basic::kMaxExternCallArguments ||
      static_cast<ast::Abi>(declaration.payload.words[ast::kExternDeclAbiWord]) !=
          ast::Abi::Cdecl ||
      tree.contains(raisesType) || !admitsExternType(tree, returnType, true)) {
    return false;
  }
  for (const auto node : tree.list(parameters)) {
    const auto& parameter = tree.node(node);
    if (parameter.kind != ast::SyntaxKind::FunctionParameterDecl ||
        tree.contains(
            ast::NodeId(parameter.payload.words[ast::kFunctionParameterDeclDefaultWord])) ||
        !admitsExternType(
            tree, ast::NodeId(parameter.payload.words[ast::kFunctionParameterDeclTyWord]), false)) {
      return false;
    }
  }
  return true;
}

bool isCallableDeclaration(const ast::Tree& tree, ast::NodeId declaration,
                           identity::DefinitionKind definitionKind, ast::NodeList& parameterList,
                           ast::NodeId& returnType, ast::NodeId& raisesType) {
  if (!tree.contains(declaration)) { return false; }
  const auto& syntax = tree.node(declaration);
  if (definitionKind == identity::DefinitionKind::Function &&
      syntax.kind == ast::SyntaxKind::ExternDecl) {
    parameterList = ast::NodeList{syntax.payload.words[ast::kExternDeclParamsFirstWord],
                                  syntax.payload.words[ast::kExternDeclParamsSizeWord]};
    returnType = ast::NodeId(syntax.payload.words[ast::kExternDeclRetTyWord]);
    raisesType = ast::NodeId(syntax.payload.words[ast::kExternDeclRaisesTyWord]);
    return tree.contains(parameterList);
  }
  ast::NodeId parameters;
  raisesType = ast::NodeId();
  if (definitionKind == identity::DefinitionKind::Function &&
      syntax.kind == ast::SyntaxKind::FunctionDecl) {
    if (tree.contains(ast::NodeId(syntax.payload.words[ast::kFunctionDeclRaisesTyWord]))) {
      raisesType = ast::NodeId(syntax.payload.words[ast::kFunctionDeclRaisesTyWord]);
    }
    parameters = ast::NodeId(syntax.payload.words[ast::kFunctionDeclParamsIdWord]);
    returnType = ast::NodeId(syntax.payload.words[ast::kFunctionDeclRetTyWord]);
  } else if (definitionKind == identity::DefinitionKind::Method &&
             syntax.kind == ast::SyntaxKind::MethodDecl) {
    if (tree.contains(ast::NodeId(syntax.payload.words[ast::kMethodDeclRaisesTyWord]))) {
      raisesType = ast::NodeId(syntax.payload.words[ast::kMethodDeclRaisesTyWord]);
    }
    parameters = ast::NodeId(syntax.payload.words[ast::kMethodDeclParamsIdWord]);
    returnType = ast::NodeId(syntax.payload.words[ast::kMethodDeclRetTyWord]);
  } else if (definitionKind == identity::DefinitionKind::Constructor &&
             syntax.kind == ast::SyntaxKind::ConstructorDecl) {
    if (tree.contains(ast::NodeId(syntax.payload.words[ast::kConstructorDeclRaisesTyWord]))) {
      raisesType = ast::NodeId(syntax.payload.words[ast::kConstructorDeclRaisesTyWord]);
    }
    parameters = ast::NodeId(syntax.payload.words[ast::kConstructorDeclParamsIdWord]);
  } else if (definitionKind == identity::DefinitionKind::Destructor &&
             syntax.kind == ast::SyntaxKind::DestructorDecl) {
    if (tree.contains(ast::NodeId(syntax.payload.words[ast::kDestructorDeclRaisesTyWord]))) {
      raisesType = ast::NodeId(syntax.payload.words[ast::kDestructorDeclRaisesTyWord]);
    }
    parameters = ast::NodeId(syntax.payload.words[ast::kDestructorDeclParamsIdWord]);
  } else if (definitionKind == identity::DefinitionKind::Closure &&
             (syntax.kind == ast::SyntaxKind::LambdaExpression ||
              syntax.kind == ast::SyntaxKind::FunctionExpression)) {
    // Both closure spellings bind as DefinitionKind::Closure: the paren-arrow
    // lambda and the `fn` function expression. The function expression also
    // carries type-parameter and capture-clause slots; those are read through
    // their own inventories, not through the parameter/return mapping here.
    const bool isFunctionExpression = syntax.kind == ast::SyntaxKind::FunctionExpression;
    const auto raisesWord = isFunctionExpression ? ast::kFunctionExpressionRaisesTyWord
                                                 : ast::kLambdaExpressionRaisesTyWord;
    const auto paramsWord = isFunctionExpression ? ast::kFunctionExpressionParamsIdWord
                                                 : ast::kLambdaExpressionParamsIdWord;
    const auto returnWord =
        isFunctionExpression ? ast::kFunctionExpressionRetTyWord : ast::kLambdaExpressionRetTyWord;
    if (tree.contains(ast::NodeId(syntax.payload.words[raisesWord]))) {
      raisesType = ast::NodeId(syntax.payload.words[raisesWord]);
    }
    parameters = ast::NodeId(syntax.payload.words[paramsWord]);
    returnType = ast::NodeId(syntax.payload.words[returnWord]);
  } else {
    return false;
  }
  if (!tree.contains(parameters)) { return false; }
  const auto& parameterSyntax = tree.node(parameters);
  if (parameterSyntax.kind != ast::SyntaxKind::FunctionParameterList) { return false; }
  parameterList =
      ast::NodeList{parameterSyntax.payload.words[ast::kFunctionParameterListParamsFirstWord],
                    parameterSyntax.payload.words[ast::kFunctionParameterListParamsSizeWord]};
  return tree.contains(parameterList);
}

}  // namespace

zc::Maybe<SignatureFactsInvariantRejected> DefinitionSignatureBuilder::buildCallable(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const binder::DefinitionFact& bound, SignatureScope&& scope) {
  const auto definitionKind = definition.record.kind();
  ast::NodeList parameters{};
  ast::NodeId returnType;
  ast::NodeId raisesType;
  if ((definitionKind != identity::DefinitionKind::Function &&
       definitionKind != identity::DefinitionKind::Method &&
       definitionKind != identity::DefinitionKind::Constructor &&
       definitionKind != identity::DefinitionKind::Destructor) ||
      !isCallableDeclaration(tree, definition.node, definitionKind, parameters, returnType,
                             raisesType)) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  const auto& declaration = tree.node(definition.node);
  const bool external = declaration.kind == ast::SyntaxKind::ExternDecl;
  if (external && !admitsExternFunction(tree, declaration, parameters, returnType, raisesType)) {
    auto failure =
        signatureSourceFailure(SignatureSourceDiagnostic::ExternDeclarationSemanticsUnavailable,
                               input.boundModule, definition.node, definition.node);
    if (failure == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                          definition.node.value));
    }
    ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
    return zc::none;
  }
  // A concrete method supplied by a standalone `impl` block ALWAYS publishes its
  // signature here, even when its body is outside the lowered surface. Coherence
  // (orphan/conflicting-impl detection) is a signature-level fact and must observe the
  // complete impl, including receiverless trait methods (`impl I for T { fn act() ... }`)
  // and receiver-bearing ones. An unsupported BODY is drained later (ZOM4099) by the
  // checker body / HIR stage; suppressing the signature here would hide those impls from
  // coherence.
  auto callableGenerics = buildSourceGenericParameters(input, genericIndex, definition.definition);
  bool callableGenericsRejected = false;
  auto callableGenericParams =
      takeListBuildValue(callableGenerics, sourceFailures, callableGenericsRejected);
  if (callableGenericParams == zc::none) {
    if (callableGenericsRejected) { return zc::none; }
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  zc::Vector<identity::GenericParameterId> genericParameterIds =
      zc::mv(ZC_ASSERT_NONNULL(callableGenericParams).identities);
  zc::Vector<GenericParameterSignature> genericParameterSignatures =
      zc::mv(ZC_ASSERT_NONNULL(callableGenericParams).signatures);
  // RFC 0066 G1: a callable that is a member of a generic nominal sees the
  // owner's type parameters in its own signature types, the same visibility
  // the field and enum-variant paths already provide. The published
  // generic-parameter list stays method-only; owner parameters only extend
  // the local type-builder visibility set. Semantic type identity is
  // canonical, so a type that does not mention an owner parameter interns
  // to the same id and every pre-existing signature stays byte-identical.
  zc::Vector<identity::GenericParameterId> visibleGenericParameterIds;
  for (const auto& parameter : genericParameterIds) { visibleGenericParameterIds.add(parameter); }
  {
    auto owner =
        enclosingDefinitionOwner(definition, input.boundModule.definitions(), input.identities);
    if (owner != zc::none) {
      auto ownerRecord = input.identities.definition(ZC_ASSERT_NONNULL(owner));
      if (ownerRecord != zc::none) {
        const auto ownerKind = ZC_ASSERT_NONNULL(ownerRecord).record().kind();
        const bool ownerIsGenericNominal = ownerKind == identity::DefinitionKind::Class ||
                                           ownerKind == identity::DefinitionKind::Struct ||
                                           ownerKind == identity::DefinitionKind::Interface ||
                                           ownerKind == identity::DefinitionKind::Enum ||
                                           ownerKind == identity::DefinitionKind::Error;
        if (ownerIsGenericNominal) {
          auto ownerGenerics =
              buildSourceGenericParameters(input, genericIndex, ZC_ASSERT_NONNULL(owner));
          bool ownerGenericsRejected = false;
          auto ownerGenericValues =
              takeListBuildValue(ownerGenerics, sourceFailures, ownerGenericsRejected);
          if (ownerGenericValues == zc::none) {
            if (ownerGenericsRejected) { return zc::none; }
            return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                definition.node.value));
          }
          zc::Vector<identity::GenericParameterId> combined;
          for (const auto& parameter : ZC_ASSERT_NONNULL(ownerGenericValues).identities) {
            combined.add(parameter);
          }
          for (const auto& parameter : genericParameterIds) { combined.add(parameter); }
          visibleGenericParameterIds = zc::mv(combined);
        }
      }
    }
  }
  zc::ArrayPtr<const identity::GenericParameterId> visibleGenericParameters =
      visibleGenericParameterIds.asPtr();
  // An interface method may mention contextual `Self`; thread the owning
  // interface into the source type builder so bare `Self` resolves.
  zc::Maybe<identity::DefId> contextualInterface;
  if (definitionKind == identity::DefinitionKind::Method) {
    auto ownerEntry =
        materializedDefinition(input.boundModule.definitions(), definition.definition);
    if (ownerEntry != zc::none) {
      auto owner = enclosingDefinitionOwner(ZC_ASSERT_NONNULL(ownerEntry),
                                            input.boundModule.definitions(), input.identities);
      if (owner != zc::none) {
        auto ownerRecord = input.identities.definition(ZC_ASSERT_NONNULL(owner));
        if (ownerRecord != zc::none &&
            ZC_ASSERT_NONNULL(ownerRecord).record().kind() == identity::DefinitionKind::Interface) {
          contextualInterface = owner;
        }
      }
    }
  }
  auto callableParameters = buildCallableParameters(input, definition.definition, parameters,
                                                    visibleGenericParameters, contextualInterface);
  bool callableParametersRejected = false;
  auto callableParameterValues =
      takeListBuildValue(callableParameters, sourceFailures, callableParametersRejected);
  if (callableParameterValues == zc::none) {
    if (callableParametersRejected) { return zc::none; }
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  zc::Vector<ParameterSignature> callableParameterSignatures =
      zc::mv(ZC_ASSERT_NONNULL(callableParameterValues));
  zc::Maybe<identity::SemanticTypeId> returnSemanticType;
  if (tree.contains(returnType)) {
    zc::Maybe<identity::SemanticTypeId> taskHandleType;
    if (input.intrinsicRoleRegistry != nullptr) {
      taskHandleType = input.intrinsicRoleRegistry->handleTypeOf(ast::CoreIntrinsicRole::TaskSpawn);
    }
    SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                  visibleGenericParameters, sourceFailures, contextualInterface,
                                  taskHandleType, input.importedSignatures, false,
                                  &input.markerShapes);
    auto builtReturn = typeBuilder.build(returnType);
    if (builtReturn == zc::none) {
      if (!sourceFailures.empty()) { return zc::none; }
      return buildReject(
          checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, returnType.value));
    }
    ZC_IF_SOME(value, builtReturn) { returnSemanticType = value.type; }
  } else {
    if (unitType == zc::none) {
      auto resolved = internUnitType(input.semanticTypes);
      if (resolved.is<identity::IdentityInvariant>()) {
        return buildReject(zc::mv(resolved.get<identity::IdentityInvariant>()));
      }
      unitType = resolved.get<identity::SemanticTypeId>();
    }
    ZC_IF_SOME(value, unitType) { returnSemanticType = value; }
  }
  ZC_IF_SOME(success, returnSemanticType) {
    auto receiver = buildCallableReceiver(input, definition.definition);
    zc::Maybe<identity::SemanticTypeId> raisesSemanticType;
    if (tree.contains(raisesType)) {
      SourceTypeBuilder raisesTypeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                          visibleGenericParameters, sourceFailures,
                                          contextualInterface, zc::none, input.importedSignatures,
                                          false, &input.markerShapes);
      auto builtRaises = raisesTypeBuilder.build(raisesType);
      if (builtRaises == zc::none) {
        if (!sourceFailures.empty()) { return zc::none; }
        return buildReject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, raisesType.value));
      }
      ZC_IF_SOME(value, builtRaises) { raisesSemanticType = value.type; }
    }
    zc::Maybe<ExternAbi> abi;
    if (external) abi = ExternAbi::Cdecl;
    // RFC 0066: read the binder-normalized intrinsic role, enforce the
    // fail-closed core component gate, and project it into the
    // checker-side declaration. A rejection here is a source diagnostic,
    // never an invariant, and skips publication of this definition.
    zc::Maybe<IntrinsicDeclaration> intrinsicDeclaration;
    {
      auto authority = input.identities.definitionAuthority(definition.definition);
      if (authority != zc::none && ZC_ASSERT_NONNULL(authority).verify()) {
        auto overload = ZC_ASSERT_NONNULL(authority).overloadHeaderAuthority();
        if (overload != zc::none) {
          auto canonicalRole = ZC_ASSERT_NONNULL(overload).header().intrinsicRole();
          if (canonicalRole != zc::none) {
            auto definitionEntry = input.identities.definition(definition.definition);
            if (definitionEntry == zc::none ||
                !admitsIntrinsic(ZC_ASSERT_NONNULL(definitionEntry).record().module().crate())) {
              ZC_IF_SOME(failure, signatureSourceFailure(
                                      SignatureSourceDiagnostic::IntrinsicDeclarationOutsideCore,
                                      input.boundModule, definition.node, definition.node)) {
                sourceFailures.add(zc::mv(failure));
              }
              return zc::none;
            }
            const auto range = tree.node(definition.node).range;
            const auto astRole = astRoleFromCanonical(ZC_ASSERT_NONNULL(canonicalRole));
            auto priorOwner = roleRegistry.occupy(astRole, definition.definition, success);
            if (priorOwner != zc::none) {
              ZC_IF_SOME(failure, signatureSourceFailure(
                                      SignatureSourceDiagnostic::IntrinsicRoleConflict,
                                      input.boundModule, definition.node, definition.node)) {
                sourceFailures.add(zc::mv(failure));
              }
              return zc::none;
            }
            // RFC 0066 G3: verify the declaration against the role's
            // closed structural contract before trusting it. A width,
            // mode, receiver, raises, or handle-shape mismatch is a
            // source failure on the signature rail, never an invariant.
            if (!intrinsicRoleContractMatches(astRole, callableParameterSignatures.asPtr(),
                                              genericParameterSignatures.asPtr(), receiver, success,
                                              raisesSemanticType, input.semanticTypes)) {
              ZC_IF_SOME(failure, signatureSourceFailure(
                                      SignatureSourceDiagnostic::IntrinsicRoleSignatureMismatch,
                                      input.boundModule, definition.node, definition.node)) {
                sourceFailures.add(zc::mv(failure));
              }
              return zc::none;
            }
            intrinsicDeclaration = IntrinsicDeclaration{astRole, range};
          }
        }
      }
    }
    zc::Vector<ParameterSignature> parameterSignatures = zc::mv(callableParameterSignatures);
    built.add(BuiltSignature{
        SemanticSignature{
            definition.definition, definitionKind, zc::mv(scope), zc::Vector<SignatureModifier>(),
            zc::Vector<NormalizedAttributeFact>(),
            SemanticSignaturePayload(CallableSignature{
                zc::mv(genericParameterSignatures), zc::mv(receiver), zc::mv(parameterSignatures),
                success, zc::mv(raisesSemanticType), zc::mv(abi), zc::mv(intrinsicDeclaration)}),
            bound.source.clone()},
        SignatureDefinitionRequirement{definition.definition, definitionKind, zc::Array<uint8_t>()},
        definition.key.encode()});
  }
  return zc::none;
}

zc::Maybe<SignatureFactsInvariantRejected> buildClosureSignatures(
    const SignatureFactsBuildInput& input, zc::Vector<SignatureSourceFailureRef>& sourceFailures,
    zc::Vector<BuiltSignature>& built, zc::Vector<BuiltSignatureCensusEntry>& closureCensus) {
  const auto& tree = input.boundModule.tree();
  const auto module = input.boundModule.module();
  // Closure signature and parameter keys are content-addressed from the
  // frozen closure definition rather than from module skeleton declarations.
  for (const auto& closure : input.boundModule.definitions().closureDefinitions()) {
    if (!tree.contains(closure.node)) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, closure.node.value));
    }
    const auto& closureSyntax = tree.node(closure.node);
    const bool isFunctionExpression = closureSyntax.kind == ast::SyntaxKind::FunctionExpression;
    if (closureSyntax.kind != ast::SyntaxKind::LambdaExpression && !isFunctionExpression) {
      continue;
    }
    if (isFunctionExpression &&
        tree.contains(
            ast::NodeId(closureSyntax.payload.words[ast::kFunctionExpressionTypeParamsIdWord]))) {
      continue;
    }
    const auto raisesWord = isFunctionExpression ? ast::kFunctionExpressionRaisesTyWord
                                                 : ast::kLambdaExpressionRaisesTyWord;
    const auto paramsWord = isFunctionExpression ? ast::kFunctionExpressionParamsIdWord
                                                 : ast::kLambdaExpressionParamsIdWord;
    const auto returnWord =
        isFunctionExpression ? ast::kFunctionExpressionRetTyWord : ast::kLambdaExpressionRetTyWord;
    if (tree.contains(ast::NodeId(closureSyntax.payload.words[raisesWord]))) { continue; }
    const ast::NodeId parameterList(closureSyntax.payload.words[paramsWord]);
    if (!tree.contains(parameterList) ||
        tree.node(parameterList).kind != ast::SyntaxKind::FunctionParameterList) {
      continue;
    }
    const ast::NodeList parameterNodes{
        tree.node(parameterList).payload.words[ast::kFunctionParameterListParamsFirstWord],
        tree.node(parameterList).payload.words[ast::kFunctionParameterListParamsSizeWord]};
    if (!tree.contains(parameterNodes)) { continue; }
    zc::Vector<ParameterSignature> closureParameters;
    bool closureParametersAdmitted = true;
    for (size_t parameterIndex = 0; parameterIndex < parameterNodes.size; ++parameterIndex) {
      const ast::NodeId parameterNode = tree.list(parameterNodes)[parameterIndex];
      if (!tree.contains(parameterNode) ||
          tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl) {
        closureParametersAdmitted = false;
        break;
      }
      const auto& parameterSyntax = tree.node(parameterNode);
      if (tree.contains(
              ast::NodeId(parameterSyntax.payload.words[ast::kFunctionParameterDeclDefaultWord]))) {
        closureParametersAdmitted = false;
        break;
      }
      const ast::NodeId annotation(
          parameterSyntax.payload.words[ast::kFunctionParameterDeclTyWord]);
      if (!tree.contains(annotation)) {
        closureParametersAdmitted = false;
        break;
      }
      auto label = identity::SemanticIdentifier::fromCanonical(tree.ident(
          ast::IdentId(parameterSyntax.payload.words[ast::kFunctionParameterDeclNameWord])));
      SourceTypeBuilder parameterTypeBuilder(
          input.boundModule, input.identities, input.semanticTypes,
          zc::ArrayPtr<const identity::GenericParameterId>{}, sourceFailures, zc::none, zc::none,
          input.importedSignatures, false, &input.markerShapes);
      auto builtParameterType = parameterTypeBuilder.build(annotation);
      if (label == zc::none || builtParameterType == zc::none) {
        closureParametersAdmitted = false;
        break;
      }
      const auto parameterType = ZC_ASSERT_NONNULL(builtParameterType).type;
      auto parameterTypeLookup = input.semanticTypes.get(parameterType);
      if (!parameterTypeLookup.is<type::SemanticTypeLookup>()) {
        closureParametersAdmitted = false;
        break;
      }
      ParameterMode parameterMode = ParameterMode::Value;
      const auto& parameterTypeData = parameterTypeLookup.get<type::SemanticTypeLookup>().data();
      if (parameterTypeData.is<type::semantic::ReferenceTypeData>()) {
        const auto& reference = parameterTypeData.get<type::semantic::ReferenceTypeData>();
        parameterMode = reference.mutability == type::semantic::Mutability::Mutable
                            ? ParameterMode::MutableReference
                            : ParameterMode::SharedReference;
      }
      auto parameterRecord = identity::CallableParameterIdentityRecord::from(
          closure.key.clone(), identity::CallableParameterPosition::ordinary(parameterIndex));
      identity::CallableParameterKey parameterKey =
          identity::CallableParameterKey::compute(parameterRecord);
      closureParameters.add(ParameterSignature{zc::mv(parameterKey),
                                               zc::mv(ZC_ASSERT_NONNULL(label)), parameterType,
                                               parameterMode, false});
    }
    if (!closureParametersAdmitted) { continue; }
    const ast::NodeId returnType(closureSyntax.payload.words[returnWord]);
    identity::SemanticTypeId closureReturnType;
    if (tree.contains(returnType)) {
      SourceTypeBuilder closureTypeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                           zc::ArrayPtr<const identity::GenericParameterId>{},
                                           sourceFailures, zc::none, zc::none,
                                           input.importedSignatures, false, &input.markerShapes);
      auto closureReturn = closureTypeBuilder.build(returnType);
      if (closureReturn == zc::none) {
        if (sourceFailures.empty()) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              returnType.value));
        }
        continue;
      }
      closureReturnType = ZC_ASSERT_NONNULL(closureReturn).type;
    } else {
      const auto bodyWord =
          isFunctionExpression ? ast::kFunctionExpressionBodyWord : ast::kLambdaExpressionBodyWord;
      const ast::NodeId body(closureSyntax.payload.words[bodyWord]);
      if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::BlockStmt) continue;
      auto resolved = internUnitType(input.semanticTypes);
      if (resolved.is<identity::IdentityInvariant>()) {
        return buildReject(zc::mv(resolved.get<identity::IdentityInvariant>()));
      }
      closureReturnType = resolved.get<identity::SemanticTypeId>();
    }
    SignatureScope closureScope(ModuleDefinitionSignatureScope{});
    if (closure.record.owners().size() != 0) {
      const auto& enclosing = closure.record.owners()[closure.record.owners().size() - 1];
      if (enclosing.kind() != identity::EnclosingStableOwnerKind::Definition ||
          enclosing.definitionKey() == zc::none) {
        continue;
      }
      auto ownerEntry = input.identities.definition(ZC_ASSERT_NONNULL(enclosing.definitionKey()));
      if (ownerEntry == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            closure.node.value));
      }
      closureScope = SignatureScope(EnclosedSignatureScope{ZC_ASSERT_NONNULL(ownerEntry).handle()});
    }
    zc::Maybe<ExternAbi> noAbi;
    zc::Maybe<IntrinsicDeclaration> noIntrinsic;
    built.add(BuiltSignature{
        SemanticSignature{
            closure.definition, identity::DefinitionKind::Closure, zc::mv(closureScope),
            zc::Vector<SignatureModifier>(), zc::Vector<NormalizedAttributeFact>(),
            SemanticSignaturePayload(CallableSignature{
                zc::Vector<GenericParameterSignature>(), zc::Maybe<ReceiverSignature>{},
                zc::mv(closureParameters), closureReturnType, zc::Maybe<identity::SemanticTypeId>{},
                zc::mv(noAbi), zc::mv(noIntrinsic)}),
            closure.source.clone()},
        SignatureDefinitionRequirement{closure.definition, identity::DefinitionKind::Closure,
                                       zc::Array<uint8_t>()},
        closure.key.encode()});
    closureCensus.add(BuiltSignatureCensusEntry{
        SignatureDefinitionCensusEntry{closure.definition, identity::DefinitionKind::Closure},
        closure.key.encode()});
  }

  return zc::none;
}

}  // namespace detail

}  // namespace zomlang::compiler::checker::signature
