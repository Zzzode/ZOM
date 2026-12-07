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
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts-build-internal.h"

namespace zomlang::compiler::checker::signature {

namespace detail {

namespace {

zc::Maybe<identity::DefId> resolvedDefinitionAtNode(
    const binder::ImmutableBindingMetadata& metadata, ast::NodeId node) {
  zc::Maybe<identity::DefId> result;
  for (const auto& resolution : metadata.nodeBindings()) {
    if (resolution.node != node || !resolution.value.is<binder::BoundNameResolution>()) {
      continue;
    }
    const auto& target =
        resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
    if (!target.is<binder::DefinitionBindingTarget>() || result != zc::none) return zc::none;
    result = target.get<binder::DefinitionBindingTarget>().definition;
  }
  return result;
}

/// \brief Resolve a bare relative single-segment type path to a unique local
/// named-type definition.
///
/// The binder resolves names only inside detached declaration and member
/// bodies, so an interface heritage header (`interface Child : Base`) never
/// gets a node binding for the parent path. This mirrors the fallback the
/// expression type builder uses: a relative one-segment path names a unique
/// Class/Struct/Enum/Error/Interface definition in the type namespace. It
/// returns none on ambiguity, on any qualified/rooted path, or when the node
/// is not a single-segment ModulePath.
zc::Maybe<identity::DefId> resolveLocalTypePath(const ast::Tree& tree,
                                                const binder::ImmutableBindingMetadata& metadata,
                                                ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::ModulePath ||
      tree.node(node).payload.words[ast::kModulePathRootWord] != 0) {
    return zc::none;
  }
  const ast::IdentList segments{tree.node(node).payload.words[ast::kModulePathSegmentsFirstWord],
                                tree.node(node).payload.words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size != 1) return zc::none;
  const auto name = tree.ident(tree.identList(segments)[0]);
  zc::Maybe<identity::DefId> result;
  for (const auto& definition : metadata.definitions()) {
    const auto kind = definition.kind;
    const bool isNamedType =
        kind == identity::DefinitionKind::Class || kind == identity::DefinitionKind::Struct ||
        kind == identity::DefinitionKind::Enum || kind == identity::DefinitionKind::Error ||
        kind == identity::DefinitionKind::Interface;
    if (!isNamedType || definition.nameSpace != binder::Namespace::Type ||
        definition.name.text() != name) {
      continue;
    }
    // A name shared by two type definitions is ambiguous; fail closed rather
    // than silently keeping the first definition in inventory order.
    if (result != zc::none) { return zc::none; }
    result = definition.identity;
  }
  return result;
}

/// \brief Resolve a heritage parent type expression to its definition.
///
/// Prefer the binder's node binding; fall back to the local type-path scan for
/// interface heritage headers, which the binder does not resolve. A non-path
/// principal stays unresolved.
}  // namespace

zc::Maybe<identity::DefId> resolveHeritageParent(const ast::Tree& tree,
                                                 const binder::ImmutableBindingMetadata& metadata,
                                                 ast::NodeId parentTypeNode) {
  if (!tree.contains(parentTypeNode) ||
      tree.node(parentTypeNode).kind != ast::SyntaxKind::NamedTypeExpr) {
    return zc::none;
  }
  const ast::NodeId path(tree.node(parentTypeNode).payload.words[ast::kNamedTypeExprPathWord]);
  auto resolved = resolvedDefinitionAtNode(metadata, path);
  if (resolved != zc::none) return resolved;
  return resolveLocalTypePath(tree, metadata, path);
}

zc::Maybe<identity::DefId> authorityDefinitionId(
    const binder::ImmutableDefinitionInventory& definitions,
    const CheckerIdentityAuthority& identities, identity::DefId definition) {
  zc::Maybe<identity::DefId> result;
  for (const auto& candidate : definitions.definitions()) {
    if (candidate.definition != definition) continue;
    auto entry = identities.definition(candidate.key);
    if (entry == zc::none || result != zc::none) return zc::none;
    ZC_IF_SOME(value, entry) { result = value.handle(); }
  }
  if (result != zc::none) return result;
  auto entry = identities.definition(definition);
  ZC_IF_SOME(value, entry) { return value.handle(); }
  return zc::none;
}

namespace {

/// \brief Whether a single-segment heritage path names a generic parameter of
/// the interface being declared.
bool heritageParentIsGenericParameter(const ast::Tree& tree, ast::NodeId interfaceNode,
                                      ast::NodeId parentNode) {
  if (!tree.contains(parentNode) || tree.node(parentNode).kind != ast::SyntaxKind::NamedTypeExpr) {
    return false;
  }
  const ast::NodeId path(tree.node(parentNode).payload.words[ast::kNamedTypeExprPathWord]);
  if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::ModulePath ||
      tree.node(path).payload.words[ast::kModulePathRootWord] != 0) {
    return false;
  }
  const ast::IdentList segments{tree.node(path).payload.words[ast::kModulePathSegmentsFirstWord],
                                tree.node(path).payload.words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size != 1) { return false; }
  const auto name = tree.ident(tree.identList(segments)[0]);
  const ast::NodeId generics(
      tree.node(interfaceNode).payload.words[ast::kInterfaceDeclTypeParamsIdWord]);
  if (!tree.contains(generics) || tree.node(generics).kind != ast::SyntaxKind::GenericParams) {
    return false;
  }
  const ast::NodeList parameters{
      tree.node(generics).payload.words[ast::kGenericParamsParamsFirstWord],
      tree.node(generics).payload.words[ast::kGenericParamsParamsSizeWord]};
  if (!tree.contains(parameters)) { return false; }
  for (const auto parameter : tree.list(parameters)) {
    if (!tree.contains(parameter) ||
        tree.node(parameter).kind != ast::SyntaxKind::GenericTypeParam) {
      continue;
    }
    const auto parameterName =
        ast::IdentId(tree.node(parameter).payload.words[ast::kGenericTypeParamNameWord]);
    if (tree.contains(parameterName) && tree.ident(parameterName) == name) { return true; }
  }
  return false;
}

}  // namespace

}  // namespace detail

using detail::authorityDefinitionId;
using detail::buildReject;
using detail::checkerInvariant;
using detail::heritageParentIsGenericParameter;
using detail::resolveHeritageParent;
using detail::signatureSourceFailure;

zc::OneOf<ValidatedInterfaceHeritage, SignatureFactsInvariantRejected>
InterfaceHeritageValidator::validate(const CheckerBoundModuleView& boundModule,
                                     const CheckerIdentityAuthority& identities) {
  const auto& tree = boundModule.tree();
  const auto& metadata = boundModule.bindings();
  const auto& definitions = boundModule.definitions();
  zc::Vector<SignatureSourceFailureRef> failures;
  zc::Vector<ast::NodeId> failedDeclarations;

  struct InterfaceHeritage final {
    identity::DefId interface;
    ast::NodeId declaration;
    zc::Vector<ast::NodeId> parentNodes;
    zc::Vector<identity::DefId> parents;
  };
  zc::Vector<InterfaceHeritage> interfaces;

  for (const auto& definition : definitions.definitions()) {
    if (definition.record.kind() != identity::DefinitionKind::Interface) { continue; }
    if (!tree.contains(definition.node) ||
        tree.node(definition.node).kind != ast::SyntaxKind::InterfaceDecl) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, boundModule.module(),
                                          definition.node.value));
    }
    InterfaceHeritage heritage;
    heritage.interface = definition.definition;
    heritage.declaration = definition.node;
    bool declarationFailed = false;
    const ast::NodeId parentsNode(
        tree.node(definition.node).payload.words[ast::kInterfaceDeclIfacesIdWord]);
    if (tree.contains(parentsNode)) {
      if (tree.node(parentsNode).kind != ast::SyntaxKind::ImplIfaceList) {
        return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, boundModule.module(),
                                            parentsNode.value));
      }
      const ast::NodeList parentList{
          tree.node(parentsNode).payload.words[ast::kImplIfaceListIfacesFirstWord],
          tree.node(parentsNode).payload.words[ast::kImplIfaceListIfacesSizeWord]};
      if (!tree.contains(parentList)) {
        return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, boundModule.module(),
                                            parentsNode.value));
      }
      for (const auto parent : tree.list(parentList)) {
        if (!tree.contains(parent)) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                              boundModule.module(), parent.value));
        }
        heritage.parentNodes.add(parent);
        if (tree.node(parent).kind != ast::SyntaxKind::NamedTypeExpr) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                              boundModule.module(), parent.value));
        }
        if (heritageParentIsGenericParameter(tree, definition.node, parent)) {
          auto failure =
              signatureSourceFailure(SignatureSourceDiagnostic::HeritageParentIsTypeParameter,
                                     boundModule, definition.node, parent);
          if (failure == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                                boundModule.module(), parent.value));
          }
          failures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
          declarationFailed = true;
          continue;
        }
        auto resolved = resolveHeritageParent(tree, metadata, parent);
        if (resolved == zc::none) {
          auto failure = signatureSourceFailure(SignatureSourceDiagnostic::HeritageParentNotFound,
                                                boundModule, definition.node, parent);
          if (failure == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                                boundModule.module(), parent.value));
          }
          failures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
          declarationFailed = true;
          continue;
        }
        auto canonical =
            authorityDefinitionId(definitions, identities, ZC_ASSERT_NONNULL(resolved));
        if (canonical == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                              boundModule.module(), parent.value));
        }
        ZC_IF_SOME(entry, identities.definition(ZC_ASSERT_NONNULL(canonical))) {
          if (entry.record().kind() != identity::DefinitionKind::Interface) {
            auto failure =
                signatureSourceFailure(SignatureSourceDiagnostic::HeritageParentNotInterface,
                                       boundModule, definition.node, parent);
            if (failure == zc::none) {
              return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                                  boundModule.module(), parent.value));
            }
            ZC_IF_SOME(value, failure) {
              value.arguments.add(
                  SignatureSourceArgument(SignatureDefinitionDisplayArg{entry.handle()}));
              failures.add(zc::mv(value));
            }
            declarationFailed = true;
            continue;
          }
        } else {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                              boundModule.module(), parent.value));
        }
        bool duplicate = false;
        for (const auto previous : heritage.parents) {
          if (previous == ZC_ASSERT_NONNULL(canonical)) { duplicate = true; }
        }
        if (duplicate) {
          auto failure = signatureSourceFailure(SignatureSourceDiagnostic::HeritageDuplicateParent,
                                                boundModule, definition.node, parent);
          if (failure == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                                boundModule.module(), parent.value));
          }
          ZC_IF_SOME(value, failure) {
            value.arguments.add(SignatureSourceArgument(
                SignatureDefinitionDisplayArg{ZC_ASSERT_NONNULL(canonical)}));
            failures.add(zc::mv(value));
          }
          declarationFailed = true;
          continue;
        }
        heritage.parents.add(ZC_ASSERT_NONNULL(canonical));
      }
    }
    if (declarationFailed) { failedDeclarations.add(definition.node); }
    interfaces.add(zc::mv(heritage));
  }

  // Cycle detection over the locally resolved parent graph. Heritage
  // resolution is local-only, so every parent is in this same module; a parent
  // absent from the graph was source-rejected above and must not abort the
  // traversal into an invariant.
  const auto parentIndex = [&](identity::DefId parent) -> size_t {
    for (size_t candidate = 0; candidate < interfaces.size(); ++candidate) {
      if (interfaces[candidate].interface == parent) { return candidate; }
    }
    return interfaces.size();
  };
  zc::Vector<bool> reached(interfaces.size());
  zc::Vector<bool> onStack(interfaces.size());
  zc::Vector<bool> cycleReported(interfaces.size());
  for (size_t i = 0; i < interfaces.size(); ++i) {
    reached.add(false);
    onStack.add(false);
    cycleReported.add(false);
  }
  struct CycleFrame final {
    size_t node;
    size_t nextParent;
  };
  for (size_t root = 0; root < interfaces.size(); ++root) {
    if (reached[root]) { continue; }
    zc::Vector<CycleFrame> stack;
    reached[root] = true;
    onStack[root] = true;
    stack.add(CycleFrame{root, 0});
    while (stack.size() > 0) {
      CycleFrame& frame = stack[stack.size() - 1];
      if (frame.nextParent >= interfaces[frame.node].parents.size()) {
        onStack[frame.node] = false;
        stack.resize(stack.size() - 1);
        continue;
      }
      const identity::DefId parent = interfaces[frame.node].parents[frame.nextParent];
      ++frame.nextParent;
      const size_t next = parentIndex(parent);
      if (next == interfaces.size()) {
        // Every parent in this graph was resolved locally during the clause
        // walk above, so an absent graph node is an internal inconsistency,
        // not a source malformation.
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                            boundModule.module(),
                                            interfaces[frame.node].declaration.value));
      }
      if (onStack[next] && !cycleReported[frame.node]) {
        auto failure = signatureSourceFailure(SignatureSourceDiagnostic::HeritageCycle, boundModule,
                                              interfaces[frame.node].declaration,
                                              interfaces[frame.node].declaration);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                              boundModule.module(),
                                              interfaces[frame.node].declaration.value));
        }
        failures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
        failedDeclarations.add(interfaces[frame.node].declaration);
        cycleReported[frame.node] = true;
        // Keep traversing this frame's remaining parents: a second, distinct
        // cycle reachable through a later edge must not be hidden. The
        // per-node guard keeps one report per cycle-participating interface.
        continue;
      }
      if (!reached[next]) {
        reached[next] = true;
        onStack[next] = true;
        stack.add(CycleFrame{next, 0});
      }
    }
  }

  return zc::OneOf<ValidatedInterfaceHeritage, SignatureFactsInvariantRejected>(
      ValidatedInterfaceHeritage{zc::mv(failures), zc::mv(failedDeclarations)});
}

}  // namespace zomlang::compiler::checker::signature
