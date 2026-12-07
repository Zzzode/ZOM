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
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/checker/facts/signature-facts-build-internal.h"

namespace zomlang::compiler::checker::signature {

namespace detail {

namespace {

/// \brief True when a parameter declaration carries `#[zom::param::move]`.
bool parameterDeclaresMove(const ast::Tree& tree, ast::NodeId parameterNode) {
  if (!tree.contains(parameterNode) ||
      tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl) {
    return false;
  }
  const ast::NodeId attrs(
      tree.node(parameterNode).payload.words[ast::kFunctionParameterDeclAttrsWord]);
  if (!tree.contains(attrs) || tree.node(attrs).kind != ast::SyntaxKind::AttributeList) {
    return false;
  }
  const ast::NodeList attrNodes{tree.node(attrs).payload.words[ast::kAttributeListAttrsFirstWord],
                                tree.node(attrs).payload.words[ast::kAttributeListAttrsSizeWord]};
  if (!tree.contains(attrNodes)) return false;
  for (const auto attributeNode : tree.list(attrNodes)) {
    if (!tree.contains(attributeNode) ||
        tree.node(attributeNode).kind != ast::SyntaxKind::Attribute) {
      continue;
    }
    const ast::NodeId path(tree.node(attributeNode).payload.words[ast::kAttributePathWord]);
    if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::AttributePath) {
      continue;
    }
    const auto& pathSyntax = tree.node(path);
    if (pathSyntax.payload.words[ast::kAttributePathLeadingWord] != 0) continue;
    const ast::IdentList segments{pathSyntax.payload.words[ast::kAttributePathSegmentsFirstWord],
                                  pathSyntax.payload.words[ast::kAttributePathSegmentsSizeWord]};
    if (!tree.contains(segments) || segments.size != 3) continue;
    const auto names = tree.identList(segments);
    if (tree.ident(names[0]) == "zom"_zc && tree.ident(names[1]) == "param"_zc &&
        tree.ident(names[2]) == "move"_zc) {
      return true;
    }
  }
  return false;
}

/// \brief True when a parameter name word names the `this` receiver parameter.
///
/// The name word stores an ast::IdentId into the tree identifier table (the
/// parser interns the receiver token through internIdent), not a syntax
/// NodeId. Reading it as a NodeId and comparing the node kind against
/// ThisKeyword never matched: ThisKeyword is a lexical token, while node
/// payloads only carry node kinds, so the OS-3 move-self detector was dead.
bool isReceiverName(const ast::Tree& tree, uint32_t nameWord) {
  const ast::IdentId name(nameWord);
  return tree.contains(name) && tree.ident(name) == "this"_zc;
}

bool isMarkerSignature(const SemanticSignature& signature) {
  const auto& payload = signature.payload.variant();
  return payload.is<InterfaceSignature>() && payload.get<InterfaceSignature>().markerOnly;
}

}  // namespace

/// \brief True when a type expression is a bare contextual `Self` reference.
bool SourceTypeBuilder::isBareSelfTypeExpr(const ast::Tree& tree, ast::NodeId type) {
  if (!tree.contains(type)) return false;
  const auto& syntax = tree.node(type);
  if (syntax.kind != ast::SyntaxKind::NamedTypeExpr) return false;
  return isBareSelfPath(tree, ast::NodeId(syntax.payload.words[ast::kNamedTypeExprPathWord]));
}

/// \brief Read the direct super-interface instantiations of a local interface.
zc::Maybe<zc::Vector<InterfaceInstantiation>> SourceTypeBuilder::directSuperInterfaces(
    ast::NodeId interfaceNode) {
  const auto& tree = boundModule.tree();
  zc::Vector<InterfaceInstantiation> parents;
  const ast::NodeId parentsNode(
      tree.node(interfaceNode).payload.words[ast::kInterfaceDeclIfacesIdWord]);
  if (!tree.contains(parentsNode)) return zc::mv(parents);
  const auto& parentSyntax = tree.node(parentsNode);
  if (parentSyntax.kind != ast::SyntaxKind::ImplIfaceList) return zc::none;
  const ast::NodeList parentList{parentSyntax.payload.words[ast::kImplIfaceListIfacesFirstWord],
                                 parentSyntax.payload.words[ast::kImplIfaceListIfacesSizeWord]};
  if (!tree.contains(parentList)) return zc::none;
  for (const auto parent : tree.list(parentList)) {
    auto built = buildInterface(parent);
    if (built == zc::none) return zc::none;
    ZC_IF_SOME(value, built) { parents.add(zc::mv(value)); }
  }
  return zc::mv(parents);
}

/// \brief Enumerate the associated-type definitions declared directly on a
/// local interface node (not including inherited types).
zc::Maybe<zc::Vector<identity::DefId>> SourceTypeBuilder::directAssociatedDefinitions(
    ast::NodeId interfaceNode) {
  const auto& tree = boundModule.tree();
  zc::Vector<identity::DefId> result;
  const ast::NodeId membersNode(
      tree.node(interfaceNode).payload.words[ast::kInterfaceDeclMembersIdWord]);
  if (!tree.contains(membersNode)) return zc::mv(result);
  const auto& memberSyntax = tree.node(membersNode);
  if (memberSyntax.kind != ast::SyntaxKind::ClassMemberList) return zc::none;
  const ast::NodeList members{memberSyntax.payload.words[ast::kClassMemberListMembersFirstWord],
                              memberSyntax.payload.words[ast::kClassMemberListMembersSizeWord]};
  if (!tree.contains(members)) return zc::none;
  for (const auto member : tree.list(members)) {
    if (tree.contains(member) && tree.node(member).kind == ast::SyntaxKind::AssociatedTypeDecl) {
      auto def = boundModule.definitions().definitionAt(member);
      if (def == zc::none) return zc::none;
      result.add(ZC_ASSERT_NONNULL(def));
    }
  }
  return zc::mv(result);
}

SignatureSourceArgument SourceTypeBuilder::definitionArg(identity::DefId definition) {
  return SignatureSourceArgument(SignatureDefinitionDisplayArg{definition});
}

SignatureSourceArgument SourceTypeBuilder::identifierArg(identity::SemanticIdentifier identifier) {
  return SignatureSourceArgument(SignatureIdentifierDisplayArg{zc::mv(identifier)});
}

SignatureSourceArgument SourceTypeBuilder::typeArg(identity::SemanticTypeId type) {
  return SignatureSourceArgument(SignatureTypeDisplayArg{type});
}

/// \brief Record one two-definition object-safety failure.
bool SourceTypeBuilder::emitDynFailure(SignatureSourceDiagnostic diagnostic, ast::NodeId site,
                                       identity::DefId first, zc::Maybe<identity::DefId> second) {
  zc::Vector<SignatureSourceArgument> arguments;
  arguments.add(definitionArg(first));
  ZC_IF_SOME(value, second) { arguments.add(definitionArg(value)); }
  recordSourceFailure(diagnostic, site, zc::mv(arguments));
  return true;
}

/// \brief Select the first intrinsic object-safety cause by RFC 0005 flowchart
/// priority (OS-1, OS-2, OS-3, OS-5, OS-6; OS-7 is checked separately).
bool SourceTypeBuilder::selectIntrinsicCause(ast::NodeId site, identity::DefId interface,
                                             zc::ArrayPtr<const ObjectSafetyCause> causes) {
  for (const auto& cause : causes) {
    const auto& value = cause.variant();
    if (value.is<GenericMethodCause>()) {
      return emitDynFailure(SignatureSourceDiagnostic::DynGenericMethod, site, interface,
                            value.get<GenericMethodCause>().method);
    }
  }
  for (const auto& cause : causes) {
    const auto& value = cause.variant();
    if (value.is<ReturnsSelfCause>()) {
      return emitDynFailure(SignatureSourceDiagnostic::DynSelfReturn, site, interface,
                            value.get<ReturnsSelfCause>().method);
    }
  }
  for (const auto& cause : causes) {
    const auto& value = cause.variant();
    if (value.is<MovesSelfCause>()) {
      return emitDynFailure(SignatureSourceDiagnostic::DynMoveSelf, site, interface,
                            value.get<MovesSelfCause>().method);
    }
  }
  for (const auto& cause : causes) {
    const auto& value = cause.variant();
    if (value.is<StaticMethodCause>()) {
      return emitDynFailure(SignatureSourceDiagnostic::DynStaticMethod, site, interface);
    }
  }
  for (const auto& cause : causes) {
    const auto& value = cause.variant();
    if (value.is<GenericAssociatedTypeCause>()) {
      return emitDynFailure(SignatureSourceDiagnostic::DynGatNotAllowed, site, interface,
                            value.get<GenericAssociatedTypeCause>().associated);
    }
  }
  for (const auto& cause : causes) {
    const auto& value = cause.variant();
    if (value.is<UnsizedParameterCause>()) {
      const auto& unsized = value.get<UnsizedParameterCause>();
      zc::Vector<SignatureSourceArgument> arguments;
      arguments.add(definitionArg(interface));
      arguments.add(definitionArg(unsized.method));
      arguments.add(typeArg(unsized.type));
      recordSourceFailure(SignatureSourceDiagnostic::DynUnsizedParameter, site, zc::mv(arguments));
      return true;
    }
  }
  return false;
}

/// \brief When a dyn principal type path resolves to a non-interface
/// definition, record ZOM4110 at the principal node. Returns false for an
/// unresolvable path (binder owns that error) and true for a definition of
/// any kind.
bool SourceTypeBuilder::recordNonInterfacePrincipal(ast::NodeId principalNode) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(principalNode) ||
      tree.node(principalNode).kind != ast::SyntaxKind::NamedTypeExpr) {
    return false;
  }
  auto definition = resolvedDefinition(
      ast::NodeId(tree.node(principalNode).payload.words[ast::kNamedTypeExprPathWord]));
  if (definition == zc::none) { return false; }
  ZC_IF_SOME(record, identities.definition(ZC_ASSERT_NONNULL(definition))) {
    // Type aliases resolve to their target through buildNamedDefinition,
    // but buildInterface only admits interfaces directly. Leave the alias
    // to the buildInterface none-return path instead of mislabeling the
    // alias target as a non-interface principal.
    if (record.record().kind() == identity::DefinitionKind::Interface ||
        record.record().kind() == identity::DefinitionKind::TypeAlias) {
      return true;
    }
  } else {
    return false;
  }
  zc::Vector<SignatureSourceArgument> arguments;
  arguments.add(definitionArg(ZC_ASSERT_NONNULL(definition)));
  recordSourceFailure(SignatureSourceDiagnostic::DynPrincipalNotInterface, principalNode,
                      zc::mv(arguments));
  return true;
}

/// \brief Build an existential `dyn I<...>` type, validating object safety
/// (OS-0..OS-7) and the head associated-type bindings. On any object-safety
/// failure the failure is recorded on the builder sink and none is returned.
zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildDyn(ast::NodeId node) {
  const auto& tree = boundModule.tree();
  const auto& syntax = tree.node(node);
  const ast::NodeId principalNode(syntax.payload.words[ast::kDynTypeExprPrincipalWord]);
  if (!recordNonInterfacePrincipal(principalNode)) {
    // A non-path principal is structurally impossible; an unresolvable
    // principal path is the same unknown type name as any other type
    // position, so close it with ZOM4120 instead of an invariant.
    recordUnresolvedTypeName(principalNode);
    return zc::none;
  }
  auto principalInterface = buildInterface(principalNode);
  if (principalInterface == zc::none) return zc::none;
  auto principalPattern = buildPatternInterface(principalNode);
  if (principalPattern == zc::none) return zc::none;
  identity::DefId interfaceDef = ZC_ASSERT_NONNULL(principalInterface).interface;
  zc::Vector<identity::SemanticTypeId> interfaceArgs;
  ZC_IF_SOME(value, principalInterface) {
    for (const auto argument : value.arguments) { interfaceArgs.add(argument); }
  }
  zc::Vector<TypeKeyPattern> interfaceArgPatterns;
  ZC_IF_SOME(value, principalPattern) {
    for (auto& argument : value.arguments) { interfaceArgPatterns.add(zc::mv(argument)); }
  }

  auto interfaceNode = localDefinitionNode(interfaceDef);
  if (interfaceNode == zc::none) {
    // Imported principal: object safety cannot be re-analyzed from local
    // syntax in this slice.
    return zc::none;
  }

  // OS-0: the super-interface closure must itself be object safe.
  {
    auto parents = directSuperInterfaces(ZC_ASSERT_NONNULL(interfaceNode));
    if (parents == zc::none) return zc::none;
    ZC_IF_SOME(supers, parents) {
      for (const auto& super : supers) {
        auto superNode = localDefinitionNode(super.interface);
        if (superNode == zc::none) continue;
        auto superCauses =
            analyzeInterfaceObjectSafety(ZC_ASSERT_NONNULL(superNode), genericParameters);
        if (superCauses == zc::none) continue;
        if (ZC_ASSERT_NONNULL(superCauses).size() != 0) {
          zc::Vector<SignatureSourceArgument> arguments;
          arguments.add(definitionArg(interfaceDef));
          arguments.add(definitionArg(super.interface));
          recordSourceFailure(SignatureSourceDiagnostic::DynSuperNotObjectSafe, node,
                              zc::mv(arguments));
          return zc::none;
        }
      }
    }
  }

  auto causes = analyzeInterfaceObjectSafety(ZC_ASSERT_NONNULL(interfaceNode), genericParameters);
  if (causes == zc::none) { return zc::none; }
  if (selectIntrinsicCause(node, interfaceDef, ZC_ASSERT_NONNULL(causes).asPtr())) {
    return zc::none;
  }

  // Collect the principal's associated-type names and validate head bindings.
  zc::Vector<AssociatedBinding> bindings =
      readAssociatedBindings(node, ZC_ASSERT_NONNULL(interfaceNode), interfaceDef);
  if (bindings.size() == 0 && hasAssociatedBindingList(syntax)) {
    return zc::none;  // malformed binding list (reported for unknown/duplicate names)
  }
  // OS-4: every non-generic associated type must be bound in the dyn head.
  {
    auto ownAssociated = directAssociatedDefinitions(ZC_ASSERT_NONNULL(interfaceNode));
    if (ownAssociated == zc::none) return zc::none;
    ZC_IF_SOME(associated, ownAssociated) {
      for (const auto associatedDef : associated) {
        if (isGenericAssociatedType(associatedDef)) continue;  // handled as OS-6 above
        bool bound = false;
        for (const auto& binding : bindings) {
          if (binding.associated == associatedDef) { bound = true; }
        }
        if (!bound) {
          zc::Vector<SignatureSourceArgument> arguments;
          arguments.add(definitionArg(interfaceDef));
          arguments.add(definitionArg(associatedDef));
          recordSourceFailure(SignatureSourceDiagnostic::DynUnassociatedType, node,
                              zc::mv(arguments));
          return zc::none;
        }
      }
    }
  }

  ZC_IF_SOME(markerDefinitions, readDynMarkers(syntax)) {
    return internExistential(interfaceDef, zc::mv(interfaceArgs), zc::mv(interfaceArgPatterns),
                             zc::mv(bindings), zc::mv(markerDefinitions));
  }
  return zc::none;
}

bool SourceTypeBuilder::classifyDynMarkerInterface(identity::DefId definition) {
  if (markerShapes != nullptr) {
    ZC_IF_SOME(shape, markerShapes->shape(definition)) {
      return shape == InterfaceMarkerShape::ClosedMarker;
    }
  } else {
    ZC_IF_SOME(signatures, localSignatures) {
      for (const auto& signature : signatures) {
        if (signature.definition == definition) return isMarkerSignature(signature);
      }
    }
  }
  if (importedSignatures != nullptr) {
    ZC_IF_SOME(signature, importedSignatures->lookupDefinition(definition)) {
      return isMarkerSignature(signature);
    }
    ZC_IF_SOME(signature, importedSignatures->supportDefinition(definition)) {
      return isMarkerSignature(signature);
    }
  }
  if (markerShapes != nullptr || localSignatures != zc::none) return false;
  zc::Vector<identity::DefId> active;
  zc::Vector<identity::DefId> verified;
  return hasLocalMarkerShape(definition, active, verified);
}

bool SourceTypeBuilder::hasLocalMarkerShape(identity::DefId definition,
                                            zc::Vector<identity::DefId>& active,
                                            zc::Vector<identity::DefId>& verified) {
  for (const auto marker : verified) {
    if (marker == definition) return true;
  }
  for (const auto marker : active) {
    if (marker == definition) return false;
  }
  const auto& tree = boundModule.tree();
  auto node = localDefinitionNode(definition);
  if (node == zc::none || !tree.contains(ZC_ASSERT_NONNULL(node))) return false;
  const auto& syntax = tree.node(ZC_ASSERT_NONNULL(node));
  if (syntax.kind != ast::SyntaxKind::InterfaceDecl ||
      syntax.payload.words[ast::kInterfaceDeclTypeParamsIdWord] != 0) {
    return false;
  }
  const ast::NodeId members(syntax.payload.words[ast::kInterfaceDeclMembersIdWord]);
  if (members &&
      (!tree.contains(members) || tree.node(members).kind != ast::SyntaxKind::ClassMemberList ||
       tree.node(members).payload.words[ast::kClassMemberListMembersSizeWord] != 0)) {
    return false;
  }
  const ast::NodeId parents(syntax.payload.words[ast::kInterfaceDeclIfacesIdWord]);
  if (parents) {
    if (!tree.contains(parents) || tree.node(parents).kind != ast::SyntaxKind::ImplIfaceList) {
      return false;
    }
    const auto& parentSyntax = tree.node(parents);
    const ast::NodeList parentList{parentSyntax.payload.words[ast::kImplIfaceListIfacesFirstWord],
                                   parentSyntax.payload.words[ast::kImplIfaceListIfacesSizeWord]};
    if (!tree.contains(parentList)) return false;
    active.add(definition);
    for (const auto parent : tree.list(parentList)) {
      if (!tree.contains(parent)) return false;
      const auto& parentType = tree.node(parent);
      if (parentType.kind != ast::SyntaxKind::NamedTypeExpr ||
          parentType.payload.words[ast::kNamedTypeExprArgsSizeWord] != 0) {
        return false;
      }
      auto parentDefinition =
          resolvedDefinition(ast::NodeId(parentType.payload.words[ast::kNamedTypeExprPathWord]));
      if (parentDefinition == zc::none ||
          !hasLocalMarkerShape(ZC_ASSERT_NONNULL(parentDefinition), active, verified)) {
        return false;
      }
    }
    active.removeLast();
  }
  verified.add(definition);
  return true;
}

zc::Maybe<zc::Vector<identity::DefId>> SourceTypeBuilder::readDynMarkers(const ast::Node& syntax) {
  zc::Vector<identity::DefId> markers;
  const ast::NodeId listNode(syntax.payload.words[ast::kDynTypeExprMarkersIdWord]);
  if (!listNode) return markers;
  const auto& tree = boundModule.tree();
  if (!tree.contains(listNode) || tree.node(listNode).kind != ast::SyntaxKind::DynTypeMarkerList) {
    return zc::none;
  }
  const auto& list = tree.node(listNode);
  const ast::NodeList paths{list.payload.words[ast::kDynTypeMarkerListMarkersFirstWord],
                            list.payload.words[ast::kDynTypeMarkerListMarkersSizeWord]};
  if (!tree.contains(paths) || paths.size == 0) { return zc::none; }

  struct KeyedMarker final {
    identity::DefId definition;
    zc::Array<uint8_t> key;
  };
  zc::Vector<KeyedMarker> resolved(paths.size);
  for (const auto path : tree.list(paths)) {
    auto definition = resolveDynMarkerPath(path);
    if (definition == zc::none) {
      recordUnresolvedMarkerPath(path);
      continue;
    }
    const auto marker = ZC_ASSERT_NONNULL(definition);
    auto record = identities.definition(marker);
    if (record == zc::none) {
      recordUnresolvedMarkerPath(path);
      continue;
    }
    const auto& entry = ZC_ASSERT_NONNULL(record);
    const auto kind = entry.record().kind();
    if (kind == identity::DefinitionKind::TypeAlias) {
      recordSourceFailure(SignatureSourceDiagnostic::TypeAliasTargetUnsupported, path, {});
      continue;
    }
    if (kind != identity::DefinitionKind::Interface || !classifyDynMarkerInterface(marker)) {
      emitDynFailure(SignatureSourceDiagnostic::DynMarkerNotMarkerInterface, path, marker,
                     zc::none);
      continue;
    }
    bool repeated = false;
    for (const auto& prior : resolved) {
      if (prior.definition == marker) {
        repeated = true;
        break;
      }
    }
    if (repeated) {
      emitDynFailure(SignatureSourceDiagnostic::DuplicateInterfaceBound, path, marker, zc::none);
      continue;
    }
    resolved.add(KeyedMarker{marker, entry.key().encode()});
  }
  if (resolved.size() != paths.size) return zc::none;
  basic::stableSort(resolved.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.key.asPtr(), right.key.asPtr());
  });
  for (const auto& marker : resolved) { markers.add(marker.definition); }
  return markers;
}

bool SourceTypeBuilder::isGenericAssociatedType(identity::DefId associatedDef) {
  ZC_IF_SOME(node, localDefinitionNode(associatedDef)) {
    const auto& tree = boundModule.tree();
    if (tree.contains(node) && tree.node(node).kind == ast::SyntaxKind::AssociatedTypeDecl) {
      return tree.contains(
          ast::NodeId(tree.node(node).payload.words[ast::kAssociatedTypeDeclTypeParamsIdWord]));
    }
  }
  return false;
}

bool SourceTypeBuilder::hasAssociatedBindingList(const ast::Node& dynSyntax) const {
  return boundModule.tree().contains(
      ast::NodeId(dynSyntax.payload.words[ast::kDynTypeExprAssocBindingsIdWord]));
}

/// \brief Read and resolve the `<Name = T>` bindings of a dyn head, emitting
/// ZOM4055 for a duplicate. Names must resolve to associated types declared by
/// the principal interface.
/// \brief Whether an associated-type name is declared by a super-interface in
/// the principal's heritage closure. Direct members are resolved separately.
/// Returns false when a parent cannot be resolved locally; the heritage rail
/// rejects that malformation on its own. Used to distinguish an inherited
/// name (4109 unsupported) from a genuinely unknown name (4108).
bool SourceTypeBuilder::isInheritedAssociatedName(ast::NodeId principalNode, ast::IdentId nameId) {
  const auto& tree = boundModule.tree();
  zc::Vector<ast::NodeId> pending;
  zc::Vector<ast::NodeId> visited;
  auto enqueue = [&](ast::NodeId node) {
    for (const auto prior : visited) {
      if (prior == node) { return; }
    }
    visited.add(node);
    pending.add(node);
  };
  auto seedParents = directSuperInterfaces(principalNode);
  if (seedParents == zc::none) { return false; }
  ZC_IF_SOME(supers, seedParents) {
    for (const auto& super : supers) {
      auto superNode = localDefinitionNode(super.interface);
      if (superNode != zc::none) { enqueue(ZC_ASSERT_NONNULL(superNode)); }
    }
  }
  for (size_t head = 0; head < pending.size(); ++head) {
    const auto current = pending[head];
    auto associated = directAssociatedDefinitions(current);
    if (associated != zc::none) {
      ZC_IF_SOME(defs, associated) {
        for (const auto def : defs) {
          auto defNode = localDefinitionNode(def);
          if (defNode == zc::none) { continue; }
          const auto candidateName =
              ast::IdentId(tree.node(ZC_ASSERT_NONNULL(defNode))
                               .payload.words[ast::kAssociatedTypeDeclNameWord]);
          if (tree.ident(candidateName) == tree.ident(nameId)) { return true; }
        }
      }
    }
    auto parents = directSuperInterfaces(current);
    if (parents == zc::none) { continue; }
    ZC_IF_SOME(supers, parents) {
      for (const auto& super : supers) {
        auto superNode = localDefinitionNode(super.interface);
        if (superNode != zc::none) { enqueue(ZC_ASSERT_NONNULL(superNode)); }
      }
    }
  }
  return false;
}

zc::Vector<SourceTypeBuilder::AssociatedBinding> SourceTypeBuilder::readAssociatedBindings(
    ast::NodeId dynNode, ast::NodeId interfaceNode, identity::DefId interfaceDef) {
  const auto& tree = boundModule.tree();
  zc::Vector<AssociatedBinding> bindings;
  const ast::NodeId listNode(
      tree.node(dynNode).payload.words[ast::kDynTypeExprAssocBindingsIdWord]);
  if (!tree.contains(listNode)) return bindings;
  if (tree.node(listNode).kind != ast::SyntaxKind::DynTypeAssocBindingList) return bindings;
  const ast::NodeList bindingNodes{
      tree.node(listNode).payload.words[ast::kDynTypeAssocBindingListBindingsFirstWord],
      tree.node(listNode).payload.words[ast::kDynTypeAssocBindingListBindingsSizeWord]};
  if (!tree.contains(bindingNodes)) return bindings;
  auto ownAssociated = directAssociatedDefinitions(interfaceNode);
  bool listRejected = false;
  for (const auto bindingNode : tree.list(bindingNodes)) {
    if (!tree.contains(bindingNode) ||
        tree.node(bindingNode).kind != ast::SyntaxKind::DynTypeAssocBinding) {
      bindings.clear();
      return bindings;
    }
    const auto& bindingSyntax = tree.node(bindingNode);
    const auto nameId =
        ast::IdentId(bindingSyntax.payload.words[ast::kDynTypeAssocBindingNameWord]);
    const ast::NodeId bindingType(bindingSyntax.payload.words[ast::kDynTypeAssocBindingTyWord]);
    identity::DefId associated;
    bool resolved = false;
    ZC_IF_SOME(candidates, ownAssociated) {
      for (const auto candidate : candidates) {
        auto candidateNode = localDefinitionNode(candidate);
        if (candidateNode == zc::none) continue;
        const auto candidateName =
            ast::IdentId(tree.node(ZC_ASSERT_NONNULL(candidateNode))
                             .payload.words[ast::kAssociatedTypeDeclNameWord]);
        if (tree.ident(candidateName) == tree.ident(nameId)) {
          associated = candidate;
          resolved = true;
          break;
        }
      }
    }
    if (!resolved) {
      // Keep scanning the remaining bindings so a later unknown/duplicate
      // name is reported in the same pass, then fail the whole list.
      listRejected = true;
      auto name = identity::SemanticIdentifier::fromSource(tree.ident(nameId));
      if (name != zc::none) {
        zc::Vector<SignatureSourceArgument> arguments;
        arguments.add(identifierArg(ZC_ASSERT_NONNULL(zc::mv(name))));
        arguments.add(definitionArg(interfaceDef));
        const auto diagnostic =
            isInheritedAssociatedName(interfaceNode, nameId)
                ? SignatureSourceDiagnostic::DynInheritedAssociatedTypeBindingUnsupported
                : SignatureSourceDiagnostic::DynUnknownAssociatedTypeBinding;
        recordSourceFailure(diagnostic, bindingNode, zc::mv(arguments));
      }
      continue;
    }
    for (const auto& existing : bindings) {
      if (existing.associated == associated) {
        zc::Vector<SignatureSourceArgument> arguments;
        arguments.add(definitionArg(associated));
        arguments.add(definitionArg(interfaceDef));
        recordSourceFailure(SignatureSourceDiagnostic::DynDuplicateAssociatedTypeBinding,
                            bindingNode, zc::mv(arguments));
        bindings.clear();
        return bindings;
      }
    }
    auto builtType = build(bindingType);
    if (builtType == zc::none) {
      bindings.clear();
      return bindings;
    }
    ZC_IF_SOME(value, builtType) {
      bindings.add(AssociatedBinding{associated, value.type, zc::mv(value.pattern)});
    }
  }
  if (listRejected) {
    bindings.clear();
    return bindings;
  }
  return bindings;
}

/// \brief Intern an existential type with the principal argument patterns.
zc::Maybe<BuiltSourceType> SourceTypeBuilder::internExistential(
    identity::DefId interfaceDef, zc::Vector<identity::SemanticTypeId>&& interfaceArgs,
    zc::Vector<TypeKeyPattern>&& interfaceArgPatterns, zc::Vector<AssociatedBinding>&& bindings,
    zc::Vector<identity::DefId>&& markers) {
  zc::Vector<type::semantic::AssociatedTypeBindingData> dataBindings(bindings.size());
  zc::Vector<PatternAssociatedTypeBinding> patternBindings(bindings.size());
  for (auto& binding : bindings) {
    dataBindings.add(type::semantic::AssociatedTypeBindingData{binding.associated, binding.type});
    patternBindings.add(PatternAssociatedTypeBinding{binding.associated, zc::mv(binding.pattern)});
  }
  zc::Vector<identity::DefId> patternMarkers(markers.size());
  for (const auto marker : markers) { patternMarkers.add(marker); }
  return intern(type::semantic::TypeData(type::semantic::ExistentialTypeData{
                    type::semantic::ExistentialInterfaceData{interfaceDef, zc::mv(interfaceArgs)},
                    zc::Vector<type::semantic::ExistentialInterfaceData>(), zc::mv(markers),
                    zc::mv(dataBindings)}),
                TypeKeyPattern::existential(PatternExistentialType{
                    PatternExistentialInterface{interfaceDef, zc::mv(interfaceArgPatterns)},
                    zc::Vector<PatternExistentialInterface>(), zc::mv(patternMarkers),
                    zc::mv(patternBindings)}));
}

zc::Maybe<ast::NodeList> SourceTypeBuilder::methodParameterList(const ast::Tree& tree,
                                                                ast::NodeId methodNode) {
  if (!tree.contains(methodNode) || tree.node(methodNode).kind != ast::SyntaxKind::MethodDecl) {
    return zc::none;
  }
  const ast::NodeId list(tree.node(methodNode).payload.words[ast::kMethodDeclParamsIdWord]);
  if (!tree.contains(list) || tree.node(list).kind != ast::SyntaxKind::FunctionParameterList) {
    return zc::none;
  }
  return ast::NodeList{tree.node(list).payload.words[ast::kFunctionParameterListParamsFirstWord],
                       tree.node(list).payload.words[ast::kFunctionParameterListParamsSizeWord]};
}

zc::Maybe<ast::NodeId> SourceTypeBuilder::receiverParameter(const ast::Tree& tree,
                                                            const ast::NodeList& parameters) {
  if (!tree.contains(parameters) || parameters.size == 0) return zc::none;
  const ast::NodeId first = tree.list(parameters)[0];
  if (!tree.contains(first) || tree.node(first).kind != ast::SyntaxKind::FunctionParameterDecl) {
    return zc::none;
  }
  const uint32_t nameWord = tree.node(first).payload.words[ast::kFunctionParameterDeclNameWord];
  if (!isReceiverName(tree, nameWord)) return zc::none;
  return first;
}

zc::Maybe<identity::CallableParameterKey> SourceTypeBuilder::parameterKeyForNode(
    ast::NodeId parameterNode) {
  for (const auto& entry : boundModule.definitions().callableParameters()) {
    if (entry.node != parameterNode) continue;
    return materializedCallableParameterKey(identities, entry);
  }
  return zc::none;
}

/// \brief Collect intrinsic object-safety causes (OS-1/2/3/5/6/7) of one local
/// interface from its member declarations.
zc::Maybe<zc::Vector<ObjectSafetyCause>> SourceTypeBuilder::analyzeInterfaceObjectSafety(
    ast::NodeId interfaceNode, zc::ArrayPtr<const identity::GenericParameterId> interfaceGenerics) {
  const auto& tree = boundModule.tree();
  const ast::NodeId membersNode(
      tree.node(interfaceNode).payload.words[ast::kInterfaceDeclMembersIdWord]);
  zc::Vector<ObjectSafetyCause> causes;
  if (!tree.contains(membersNode)) return zc::mv(causes);
  const auto& memberSyntax = tree.node(membersNode);
  if (memberSyntax.kind != ast::SyntaxKind::ClassMemberList) return zc::none;
  const ast::NodeList members{memberSyntax.payload.words[ast::kClassMemberListMembersFirstWord],
                              memberSyntax.payload.words[ast::kClassMemberListMembersSizeWord]};
  if (!tree.contains(members)) return zc::none;
  for (const auto member : tree.list(members)) {
    if (!tree.contains(member)) return zc::none;
    if (tree.node(member).kind == ast::SyntaxKind::MethodDecl) {
      analyzeMethodObjectSafety(member, interfaceGenerics, causes);
    } else if (tree.node(member).kind == ast::SyntaxKind::AssociatedTypeDecl) {
      auto def = boundModule.definitions().definitionAt(member);
      if (def == zc::none) return zc::none;
      const ast::NodeId typeParams(
          tree.node(member).payload.words[ast::kAssociatedTypeDeclTypeParamsIdWord]);
      if (tree.contains(typeParams)) {
        causes.add(ObjectSafetyCause(GenericAssociatedTypeCause{ZC_ASSERT_NONNULL(def)}));
      }
    }
  }
  return zc::mv(causes);
}

void SourceTypeBuilder::analyzeMethodObjectSafety(
    ast::NodeId methodNode, zc::ArrayPtr<const identity::GenericParameterId> interfaceGenerics,
    zc::Vector<ObjectSafetyCause>& causes) {
  const auto& tree = boundModule.tree();
  auto methodDef = boundModule.definitions().definitionAt(methodNode);
  if (methodDef == zc::none) return;
  identity::DefId method = ZC_ASSERT_NONNULL(methodDef);
  const auto& syntax = tree.node(methodNode);

  // OS-1: a method that introduces its own type parameters.
  if (tree.contains(ast::NodeId(syntax.payload.words[ast::kMethodDeclTypeParamsIdWord]))) {
    causes.add(ObjectSafetyCause(GenericMethodCause{method}));
    return;
  }

  const uint8_t mode = syntax.payload.words[ast::kMethodDeclModeWord];
  auto parameters = methodParameterList(tree, methodNode);

  // OS-5: a static method has no dispatch target in the vtable. Interface
  // methods carry an implicit receiver, so absence of `this` does not make a
  // method static; only the declared method mode does.
  if (mode == 1) {
    causes.add(ObjectSafetyCause(StaticMethodCause{method}));
    return;
  }

  ZC_IF_SOME(params, parameters) {
    const auto receiverNode = receiverParameter(tree, params);
    // OS-3: a move-consumed self receiver.
    ZC_IF_SOME(receiver, receiverNode) {
      if (parameterDeclaresMove(tree, receiver)) {
        causes.add(ObjectSafetyCause(MovesSelfCause{method}));
      }
    }
    // OS-7: every explicit ordinary parameter type must be sized.
    const size_t ordinaryStart = receiverNode == zc::none ? 0 : 1;
    for (size_t index = ordinaryStart; index < params.size; ++index) {
      const ast::NodeId parameterNode = tree.list(params)[index];
      if (!tree.contains(parameterNode) ||
          tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl) {
        continue;
      }
      const ast::NodeId type(
          tree.node(parameterNode).payload.words[ast::kFunctionParameterDeclTyWord]);
      if (!tree.contains(type) || tree.node(type).kind != ast::SyntaxKind::SliceArrayTypeExpr) {
        continue;
      }
      auto built = build(type);
      auto key = parameterKeyForNode(parameterNode);
      if (built == zc::none || key == zc::none) continue;
      ZC_IF_SOME(typeValue, built) {
        ZC_IF_SOME(parameterKey, key) {
          causes.add(ObjectSafetyCause(
              UnsizedParameterCause{method, zc::mv(parameterKey), typeValue.type}));
        }
      }
    }
  }

  // OS-2: an instance method returning bare Self (`Self?` stays admissible).
  const ast::NodeId returnType(syntax.payload.words[ast::kMethodDeclRetTyWord]);
  if (tree.contains(returnType) && isBareSelfTypeExpr(tree, returnType)) {
    causes.add(ObjectSafetyCause(ReturnsSelfCause{method}));
  }
}

}  // namespace detail

}  // namespace zomlang::compiler::checker::signature
