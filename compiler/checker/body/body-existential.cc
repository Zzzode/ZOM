// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::body::detail {
namespace {

template <typename Signature>
zc::Maybe<const Signature&> lookupSignature(const BodyCheckingInput& input,
                                            identity::DefId definition) {
  if (input.identities.definition(definition) == zc::none) return zc::none;
  for (const auto& local : input.signatureFacts.signatures()) {
    if (local.definition != definition) continue;
    const auto& payload = local.payload.variant();
    if (payload.is<Signature>()) return payload.get<Signature>();
    return zc::none;
  }
  ZC_IF_SOME(imported, importedDefinitionSignature(input, definition)) {
    const auto& payload = imported.payload.variant();
    if (payload.is<Signature>()) return payload.get<Signature>();
  }
  return zc::none;
}

zc::Maybe<const signature::InterfaceSignature&> lookupInterface(const BodyCheckingInput& input,
                                                                identity::DefId definition) {
  return lookupSignature<signature::InterfaceSignature>(input, definition);
}

using TypeArguments = zc::Vector<identity::SemanticTypeId>;
using Substitutions = zc::Vector<type::semantic::TypeSubstitution>;

zc::Maybe<Substitutions> interfaceSubstitutions(
    const signature::InterfaceSignature& signature,
    zc::ArrayPtr<const identity::SemanticTypeId> arguments) {
  if (signature.genericParameters.size() != arguments.size()) return zc::none;
  Substitutions substitutions;
  for (const auto& parameter : signature.genericParameters) {
    if (parameter.index >= arguments.size()) return zc::none;
    substitutions.add(
        type::semantic::TypeSubstitution{parameter.parameter.clone(), arguments[parameter.index]});
  }
  return zc::mv(substitutions);
}

zc::Maybe<TypeArguments> substituteArguments(const BodyCheckingInput& input,
                                             const TypeArguments& arguments,
                                             const Substitutions& substitutions) {
  TypeArguments result(arguments.size());
  for (const auto argument : arguments) {
    auto type =
        type::semantic::substituteType(input.semanticTypes, argument, substitutions.asPtr());
    if (!type.is<identity::SemanticTypeId>()) return zc::none;
    result.add(type.get<identity::SemanticTypeId>());
  }
  return zc::mv(result);
}

struct DynPathFrame final {
  identity::DefId definition;
  const signature::InterfaceSignature& signature;
  size_t nextParent = 0;
};

zc::Maybe<zc::Vector<identity::DefId>> uniquePrincipalPath(
    const BodyCheckingInput& input, identity::DefId source,
    const signature::InterfaceSignature& sourceSignature, identity::DefId target) {
  zc::Vector<DynPathFrame> stack;
  stack.add(DynPathFrame{source, sourceSignature});
  zc::HashSet<identity::DefId> active;
  active.insert(source);
  zc::HashSet<identity::DefId> deadEnds;
  zc::HashSet<identity::DefId> firstPathDefinitions;
  zc::Vector<identity::DefId> path;
  while (!stack.empty()) {
    auto& frame = stack.back();
    if (frame.definition == target) {
      for (const auto& step : stack) {
        path.add(step.definition);
        firstPathDefinitions.insert(step.definition);
      }
    }
    if (frame.definition == target || frame.nextParent == frame.signature.parents.size()) {
      if (!firstPathDefinitions.contains(frame.definition)) deadEnds.insert(frame.definition);
      active.eraseMatch(frame.definition);
      stack.removeLast();
      continue;
    }
    const auto parent = frame.signature.parents[frame.nextParent++].interface;
    // A second route to any definition on the first path also reaches the
    // target. Memoize dead ends so shared ancestors need only one visit.
    if (active.contains(parent) || firstPathDefinitions.contains(parent)) return zc::none;
    if (deadEnds.contains(parent)) continue;
    ZC_IF_SOME(signature, lookupInterface(input, parent)) {
      active.insert(parent);
      stack.add(DynPathFrame{parent, signature});
    } else {
      return zc::none;
    }
  }
  if (path.empty()) return zc::none;
  return zc::mv(path);
}

bool principalArgumentsMatch(const BodyCheckingInput& input,
                             const type::semantic::ExistentialInterfaceData& source,
                             const type::semantic::ExistentialInterfaceData& target,
                             zc::ArrayPtr<const identity::DefId> path) {
  TypeArguments arguments;
  arguments.addAll(source.arguments.asPtr());
  for (size_t index = 0; index + 1 < path.size(); ++index) {
    auto current = lookupInterface(input, path[index]);
    if (current == zc::none) return false;
    const auto& signature = ZC_ASSERT_NONNULL(current);
    auto substitutions = interfaceSubstitutions(signature, arguments.asPtr());
    if (substitutions == zc::none) return false;
    zc::Maybe<const signature::InterfaceInstantiation&> selectedParent;
    for (const auto& parent : signature.parents) {
      if (parent.interface == path[index + 1]) {
        selectedParent = parent;
        break;
      }
    }
    if (selectedParent == zc::none) return false;
    auto parentArguments = substituteArguments(input, ZC_ASSERT_NONNULL(selectedParent).arguments,
                                               ZC_ASSERT_NONNULL(substitutions));
    if (parentArguments == zc::none) return false;
    arguments = zc::mv(ZC_ASSERT_NONNULL(parentArguments));
  }
  return arguments.asPtr() == target.arguments.asPtr();
}

bool markersImplied(const BodyCheckingInput& input,
                    const type::semantic::ExistentialTypeData& source,
                    const type::semantic::ExistentialTypeData& target) {
  zc::HashSet<identity::DefId> missing;
  for (const auto marker : target.markers) {
    if (!source.markers.contains(marker)) missing.insert(marker);
  }
  if (missing.size() == 0) return true;

  zc::HashSet<identity::DefId> seen;
  zc::Vector<identity::DefId> pending;
  const auto enqueue = [&](identity::DefId definition) {
    if (seen.contains(definition)) return;
    seen.insert(definition);
    pending.add(definition);
  };
  enqueue(source.principal.definition);
  for (const auto marker : source.markers) { enqueue(marker); }
  for (size_t index = 0; index < pending.size(); ++index) {
    ZC_IF_SOME(signature, lookupInterface(input, pending[index])) {
      for (const auto& parent : signature.parents) {
        missing.eraseMatch(parent.interface);
        if (missing.size() == 0) return true;
        enqueue(parent.interface);
      }
    } else {
      return false;
    }
  }
  return false;
}

struct DynMethodDeclaration final {
  identity::DefId interface;
  identity::DefId method;
  Substitutions substitutions;
};

bool selectDynMethod(const BodyCheckingInput& input, const signature::InterfaceSignature& signature,
                     identity::DefId interface, zc::StringPtr name,
                     const Substitutions& substitutions,
                     zc::Maybe<DynMethodDeclaration>& selected) {
  if (!signature.objectSafetyCauses.empty()) return false;
  for (const auto member : signature.members) {
    auto identity = input.identities.definition(member);
    if (identity == zc::none) return false;
    const auto& record = ZC_ASSERT_NONNULL(identity).record();
    if (record.kind() != identity::DefinitionKind::Method || record.name() != name) continue;
    // Each instantiated interface is visited once. Another declaration here
    // denotes a different method or a different instantiation of its owner.
    if (selected != zc::none) return false;
    Substitutions methodSubstitutions(substitutions.size());
    for (const auto& substitution : substitutions) {
      methodSubstitutions.add(
          type::semantic::TypeSubstitution{substitution.parameter.clone(), substitution.argument});
    }
    selected = DynMethodDeclaration{interface, member, zc::mv(methodSubstitutions)};
  }
  return true;
}

struct DynMethodFrame final {
  identity::DefId interface;
  const signature::InterfaceSignature& signature;
  Substitutions substitutions;
  size_t nextParent = 0;
};

zc::Maybe<DynMethodDeclaration> findDynMethod(
    const BodyCheckingInput& input, const type::semantic::ExistentialInterfaceData& principal,
    zc::StringPtr name) {
  auto principalSignature = lookupInterface(input, principal.definition);
  if (principalSignature == zc::none) return zc::none;
  const auto& signature = ZC_ASSERT_NONNULL(principalSignature);
  auto substitutions = interfaceSubstitutions(signature, principal.arguments.asPtr());
  zc::Maybe<DynMethodDeclaration> selected;
  if (substitutions == zc::none || !selectDynMethod(input, signature, principal.definition, name,
                                                    ZC_ASSERT_NONNULL(substitutions), selected)) {
    return zc::none;
  }
  if (selected != zc::none) return selected;

  zc::Vector<DynMethodFrame> stack;
  stack.add(
      DynMethodFrame{principal.definition, signature, zc::mv(ZC_ASSERT_NONNULL(substitutions))});
  zc::HashSet<identity::DefId> active;
  active.insert(principal.definition);
  zc::HashMap<identity::DefId, zc::Vector<TypeArguments>> visited;
  while (!stack.empty()) {
    auto& frame = stack.back();
    if (frame.nextParent == frame.signature.parents.size()) {
      active.eraseMatch(frame.interface);
      stack.removeLast();
      continue;
    }
    const auto& parent = frame.signature.parents[frame.nextParent++];
    if (active.contains(parent.interface)) return zc::none;
    auto arguments = substituteArguments(input, parent.arguments, frame.substitutions);
    if (arguments == zc::none) return zc::none;
    auto& instances = visited.findOrCreate(
        parent.interface, [&] { return decltype(visited)::Entry{parent.interface, {}}; });
    auto& parentArguments = ZC_ASSERT_NONNULL(arguments);
    bool visitedInstance = false;
    for (const auto& instance : instances) {
      if (instance.asPtr() == parentArguments.asPtr()) {
        visitedInstance = true;
        break;
      }
    }
    if (visitedInstance) continue;
    auto parentSignature = lookupInterface(input, parent.interface);
    if (parentSignature == zc::none) return zc::none;
    const auto& inherited = ZC_ASSERT_NONNULL(parentSignature);
    auto parentSubstitutions = interfaceSubstitutions(inherited, parentArguments.asPtr());
    if (parentSubstitutions == zc::none ||
        !selectDynMethod(input, inherited, parent.interface, name,
                         ZC_ASSERT_NONNULL(parentSubstitutions), selected)) {
      return zc::none;
    }
    instances.add(zc::mv(parentArguments));
    active.insert(parent.interface);
    stack.add(DynMethodFrame{parent.interface, inherited,
                             zc::mv(ZC_ASSERT_NONNULL(parentSubstitutions))});
  }
  return selected;
}

zc::Maybe<identity::SemanticTypeId> internDynCallType(type::SemanticTypeStore& store,
                                                      type::semantic::TypeData&& type) {
  auto canonical = store.canonicalizeClosed(zc::mv(type));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto result = store.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!result.is<type::SemanticTypeInterned>()) return zc::none;
  return result.get<type::SemanticTypeInterned>().id;
}

}  // namespace

zc::Maybe<const type::semantic::ExistentialTypeData&> existentialType(
    const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::ExistentialTypeData>()) return zc::none;
  return data.get<type::semantic::ExistentialTypeData>();
}

zc::Maybe<ConcreteMethodCallShape> resolveExtendedDynMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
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
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  auto source = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  if (source == zc::none) source = callableParameterReferenceType(input, receiverNode);
  if (source == zc::none) return zc::none;
  const auto sourceType = ZC_ASSERT_NONNULL(source);
  auto existential = existentialType(input.semanticTypes, sourceType);
  if (existential == zc::none || !ZC_ASSERT_NONNULL(existential).additionalInterfaces.empty()) {
    return zc::none;
  }

  const auto name =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != name ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value || !fact.genericArguments.empty()) {
      continue;
    }
    if (deferredMember) return zc::none;
    deferredMember = true;
  }
  if (!deferredMember) return zc::none;

  auto declaration = findDynMethod(input, ZC_ASSERT_NONNULL(existential).principal, name);
  if (declaration == zc::none) return zc::none;
  const auto& selected = ZC_ASSERT_NONNULL(declaration);
  auto method = lookupSignature<signature::CallableSignature>(input, selected.method);
  if (method == zc::none) return zc::none;
  const auto& callable = ZC_ASSERT_NONNULL(method);
  if (!callable.genericParameters.empty() || callable.receiver == zc::none ||
      callable.raises != zc::none || callable.abi != zc::none) {
    return zc::none;
  }
  const auto mode = ZC_ASSERT_NONNULL(callable.receiver).mode;
  if (mode != signature::ReceiverMode::Shared && mode != signature::ReceiverMode::Mutable) {
    return zc::none;
  }
  TypeArguments parameters(callable.parameters.size());
  for (const auto& parameter : callable.parameters) {
    if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value) return zc::none;
    auto type = type::semantic::substituteType(input.semanticTypes, parameter.type,
                                               selected.substitutions.asPtr());
    if (!type.is<identity::SemanticTypeId>()) return zc::none;
    parameters.add(type.get<identity::SemanticTypeId>());
  }
  auto result = type::semantic::substituteType(input.semanticTypes, callable.success,
                                               selected.substitutions.asPtr());
  if (!result.is<identity::SemanticTypeId>()) return zc::none;
  const auto success = result.get<identity::SemanticTypeId>();
  const auto mutability = mode == signature::ReceiverMode::Mutable
                              ? type::semantic::Mutability::Mutable
                              : type::semantic::Mutability::Const;
  auto receiver = internDynCallType(
      input.semanticTypes,
      type::semantic::TypeData(type::semantic::ReferenceTypeData{mutability, sourceType}));
  TypeArguments functionParameters(parameters.size());
  functionParameters.addAll(parameters.asPtr());
  auto function = internDynCallType(input.semanticTypes,
                                    type::semantic::TypeData(type::semantic::FunctionTypeData{
                                        zc::mv(functionParameters), success, zc::none}));
  if (receiver == zc::none || function == zc::none) return zc::none;
  return ConcreteMethodCallShape{receiverNode,
                                 selected.method,
                                 sourceType,
                                 ZC_ASSERT_NONNULL(receiver),
                                 ZC_ASSERT_NONNULL(function),
                                 success,
                                 mode,
                                 zc::mv(parameters),
                                 zc::none,
                                 selected.interface};
}

// Reads the existential payload of `type` when it is in the erasable slice
// shape, or none for every other type form.
zc::Maybe<const type::semantic::ExistentialTypeData&> erasableExistentialType(
    type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type) {
  ZC_IF_SOME(existential, existentialType(semanticTypes, type)) {
    if (existential.principal.arguments.empty() && existential.additionalInterfaces.empty() &&
        existential.markers.empty()) {
      return existential;
    }
  }
  return zc::none;
}

zc::Maybe<zc::Vector<identity::DefId>> resolveDynUpcastPath(
    const BodyCheckingInput& input, const type::semantic::ExistentialTypeData& source,
    const type::semantic::ExistentialTypeData& target) {
  if (!source.additionalInterfaces.empty() || !target.additionalInterfaces.empty()) {
    return zc::none;
  }
  auto sourceSignature = lookupInterface(input, source.principal.definition);
  auto targetSignature = lookupInterface(input, target.principal.definition);
  if (sourceSignature == zc::none || targetSignature == zc::none ||
      source.principal.arguments.size() !=
          ZC_ASSERT_NONNULL(sourceSignature).genericParameters.size() ||
      target.principal.arguments.size() !=
          ZC_ASSERT_NONNULL(targetSignature).genericParameters.size()) {
    return zc::none;
  }
  for (const auto& required : target.associatedBindings) {
    bool found = false;
    for (const auto& provided : source.associatedBindings) {
      if (provided.associated == required.associated && provided.type == required.type) {
        found = true;
        break;
      }
    }
    if (!found) return zc::none;
  }
  auto path = uniquePrincipalPath(input, source.principal.definition,
                                  ZC_ASSERT_NONNULL(sourceSignature), target.principal.definition);
  if (path == zc::none ||
      !principalArgumentsMatch(input, source.principal, target.principal,
                               ZC_ASSERT_NONNULL(path).asPtr()) ||
      !markersImplied(input, source, target)) {
    return zc::none;
  }
  return path;
}

// Resolves the return type annotation of a function definition, or none when
// the definition is not a function declaration with a return annotation.
zc::Maybe<identity::SemanticTypeId> functionReturnType(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes, identity::DefId function,
    const cross_module::ImportedSignatureView* importedSignatures) {
  const auto& tree = boundModule.tree();
  zc::Maybe<ast::NodeId> functionNode;
  for (const auto& definition : boundModule.definitions().definitions()) {
    if (definition.definition == function) {
      functionNode = definition.node;
      break;
    }
  }
  if (functionNode == zc::none || !tree.contains(ZC_ASSERT_NONNULL(functionNode)) ||
      tree.node(ZC_ASSERT_NONNULL(functionNode)).kind != ast::SyntaxKind::FunctionDecl) {
    return zc::none;
  }
  const ast::NodeId returnAnnotation(
      tree.node(ZC_ASSERT_NONNULL(functionNode)).payload.words[ast::kFunctionDeclRetTyWord]);
  if (!tree.contains(returnAnnotation)) { return zc::none; }
  return probeSourceType(boundModule, identities, semanticTypes, returnAnnotation,
                         importedSignatures);
}

// Resolves the return type of a direct call's callee, or none when the callee
// is not a resolvable function declaration.
zc::Maybe<identity::SemanticTypeId> directCallReturnType(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes, ast::NodeId callNode,
    const cross_module::ImportedSignatureView* importedSignatures) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const ast::NodeId callee(tree.node(callNode).payload.words[ast::kCallExpressionCalleeWord]);
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  auto callable = resolvedDefinition(boundModule.bindings(), callee);
  if (callable == zc::none) { return zc::none; }
  return functionReturnType(boundModule, identities, semanticTypes, ZC_ASSERT_NONNULL(callable),
                            importedSignatures);
}

// Statically decides whether an identifier initializer already carries the
// declared erasable existential, making the assignment an identity copy that
// needs no DynErase. It mirrors the producer's identifier type resolution
// without depending on facts produced later, reading every terminal type from
// its closed source annotation (the same resolver that produces `declared`,
// so equal annotations intern to equal type ids):
//   - a callable parameter contributes its parameter annotation;
//   - an annotated owner local contributes its annotation;
//   - an unannotated local transparently follows its initializer chain (a bare
//     reference, direct call, or guaranteed cast to the declared type).
// Returns true only on a proven same-existential source; every unprovable
// shape is treated as a potential erasure so the requirement never under-counts
// a coercion the producer actually records.
bool isIdentityExistentialInitializer(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes, ast::NodeId node, identity::SemanticTypeId declared,
    unsigned depth, const cross_module::ImportedSignatureView* importedSignatures) {
  constexpr unsigned kMaxChainDepth = 64;
  if (depth > kMaxChainDepth) { return false; }
  const auto& tree = boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::IdentExpr) { return false; }

  // Callable parameter terminal: read the parameter declaration annotation.
  auto parameter = resolvedCallableParameter(boundModule.bindings(), node);
  if (parameter != zc::none) {
    ZC_IF_SOME(handle, parameter) {
      for (const auto& entry : boundModule.definitions().callableParameters()) {
        if (entry.parameter != handle) { continue; }
        if (!tree.contains(entry.node) ||
            tree.node(entry.node).kind != ast::SyntaxKind::FunctionParameterDecl) {
          return false;
        }
        const ast::NodeId annotation(
            tree.node(entry.node).payload.words[ast::kFunctionParameterDeclTyWord]);
        if (!tree.contains(annotation)) { return false; }
        auto parameterType =
            probeSourceType(boundModule, identities, semanticTypes, annotation, importedSignatures);
        return parameterType != zc::none && ZC_ASSERT_NONNULL(parameterType) == declared;
      }
    }
    return false;
  }

  // Owner-local terminal: an annotated local contributes its annotation; an
  // unannotated one is transparent and the chain continues through its
  // initializer.
  auto binding = resolvedOwnerLocal(boundModule.bindings(), node);
  if (binding == zc::none) { return false; }
  ZC_IF_SOME(ownerLocal, binding) {
    const auto initializer = ownerLocalInitializer(boundModule, ownerLocal);
    if (initializer == zc::none) { return false; }
    const ast::NodeId initializerNode = ZC_ASSERT_NONNULL(initializer);
    auto annotated = ownerLocalInitializerDeclaredType(boundModule, identities, semanticTypes,
                                                       initializerNode, importedSignatures);
    if (annotated != zc::none) { return ZC_ASSERT_NONNULL(annotated) == declared; }
    if (!tree.contains(initializerNode)) { return false; }
    const bool followsBinding = tree.node(initializerNode).kind == ast::SyntaxKind::IdentExpr;
    return isIdentityExistentialReturn(boundModule, identities, semanticTypes, initializerNode,
                                       declared, depth + (followsBinding ? 1u : 0u),
                                       importedSignatures);
  }
  return false;
}

// Statically decides whether a return expression already carries the enclosing
// function's erasable existential return type, making the return an identity
// copy that needs no DynErase. Reuses the identifier-chain identity test for
// identifier returns and extends it to direct call and guaranteed cast results.
bool isIdentityExistentialReturn(const CheckerBoundModuleView& boundModule,
                                 const CheckerIdentityAuthority& identities,
                                 type::SemanticTypeStore& semanticTypes, ast::NodeId node,
                                 identity::SemanticTypeId declared, unsigned depth,
                                 const cross_module::ImportedSignatureView* importedSignatures) {
  constexpr unsigned kMaxChainDepth = 64;
  if (depth > kMaxChainDepth) { return false; }
  const auto& tree = boundModule.tree();
  if (!tree.contains(node)) { return false; }
  const auto& syntax = tree.node(node);
  if (syntax.kind == ast::SyntaxKind::IdentExpr) {
    return isIdentityExistentialInitializer(boundModule, identities, semanticTypes, node, declared,
                                            depth, importedSignatures);
  }
  if (syntax.kind == ast::SyntaxKind::CallExpression) {
    auto returnType =
        directCallReturnType(boundModule, identities, semanticTypes, node, importedSignatures);
    return returnType != zc::none && ZC_ASSERT_NONNULL(returnType) == declared;
  }
  if (syntax.kind == ast::SyntaxKind::CastExpression &&
      syntax.payload.words[ast::kCastExpressionModeWord] == 0) {
    const ast::NodeId target(syntax.payload.words[ast::kCastExpressionTyWord]);
    return probeSourceType(boundModule, identities, semanticTypes, target, importedSignatures) ==
           declared;
  }
  return false;
}

// Selects the unique non-generic impl that erases `concrete` to the
// existential's principal interface. Returns none when no impl applies; the
// frozen coherent view guarantees at most one impl for a concrete self type.
zc::Maybe<identity::ImplId> selectDynEraseImpl(
    const BodyCheckingInput& input, identity::SemanticTypeId concrete,
    const type::semantic::ExistentialTypeData& existential) {
  auto concreteLookup = input.semanticTypes.get(concrete);
  if (!concreteLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& concreteData = concreteLookup.get<type::SemanticTypeLookup>().data();
  // The concrete type must be a closed type, i.e. one with no type arguments to
  // substitute into the impl. A nominal with arguments is generic; a primitive
  // is closed by construction and reaches the impl-head match below like any
  // other closed self type.
  if (concreteData.is<type::semantic::NominalTypeData>()) {
    if (!concreteData.get<type::semantic::NominalTypeData>().arguments.empty()) return zc::none;
  } else if (!concreteData.is<type::semantic::PrimitiveTypeData>()) {
    return zc::none;
  }
  zc::Maybe<identity::ImplId> selected;
  for (const auto& head : input.coherence.implHeads()) {
    if (head.selfType != concrete) { continue; }
    if (head.genericParameters.size() != 0) { continue; }
    if (signature::SignatureFactsCanonicalCodec::implPatternInterface(head.pattern) !=
        existential.principal.definition) {
      continue;
    }
    bool bindingsMatch = head.associatedBindings.size() == existential.associatedBindings.size();
    if (bindingsMatch) {
      for (const auto& required : existential.associatedBindings) {
        bool found = false;
        for (const auto& provided : head.associatedBindings) {
          if (provided.associated == required.associated && provided.type == required.type) {
            found = true;
            break;
          }
        }
        if (!found) {
          bindingsMatch = false;
          break;
        }
      }
    }
    if (!bindingsMatch) { continue; }
    if (selected != zc::none) { return zc::none; }
    selected = head.impl;
  }
  return selected;
}

// True when coherence already has an impl of the existential's principal
// interface for the concrete nominal's definition, regardless of whether the
// concrete type or impl is generic. Used to tell a genuine missing obligation
// (no impl exists -> ZOM4018) apart from an impl that the non-generic erasure
// slice cannot lower yet (-> a semantics-unavailable diagnostic).
bool hasImplForErasureOutsideSlice(const BodyCheckingInput& input,
                                   identity::SemanticTypeId concrete,
                                   const type::semantic::ExistentialTypeData& existential) {
  auto concreteLookup = input.semanticTypes.get(concrete);
  if (!concreteLookup.is<type::SemanticTypeLookup>()) { return false; }
  const auto& concreteData = concreteLookup.get<type::SemanticTypeLookup>().data();
  // A nominal concrete type matches an impl whose self type names the same
  // definition, so a generic impl head (`impl<T> I for Box<T>`) still counts.
  // A primitive carries no definition and no arguments, so its head matches
  // only by exact identity.
  const bool concreteIsNominal = concreteData.is<type::semantic::NominalTypeData>();
  if (!concreteIsNominal && !concreteData.is<type::semantic::PrimitiveTypeData>()) { return false; }
  if (!concreteIsNominal) {
    for (const auto& head : input.coherence.implHeads()) {
      if (signature::SignatureFactsCanonicalCodec::implPatternInterface(head.pattern) !=
          existential.principal.definition) {
        continue;
      }
      if (head.selfType == concrete) { return true; }
    }
    return false;
  }
  const auto concreteDefinition = concreteData.get<type::semantic::NominalTypeData>().definition;
  for (const auto& head : input.coherence.implHeads()) {
    if (signature::SignatureFactsCanonicalCodec::implPatternInterface(head.pattern) !=
        existential.principal.definition) {
      continue;
    }
    auto selfLookup = input.semanticTypes.get(head.selfType);
    if (!selfLookup.is<type::SemanticTypeLookup>()) { continue; }
    const auto& selfData = selfLookup.get<type::SemanticTypeLookup>().data();
    if (!selfData.is<type::semantic::NominalTypeData>()) { continue; }
    if (selfData.get<type::semantic::NominalTypeData>().definition == concreteDefinition) {
      return true;
    }
  }
  return false;
}

}  // namespace zomlang::compiler::checker::body::detail
