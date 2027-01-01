// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/facts/module-initialization-analysis.h"

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/ast/tree.h"
#include "compiler/basic/sort.h"
#include "compiler/binder/metadata/binding-metadata.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/binder/metadata/definition-site.h"
#include "compiler/binder/metadata/immutable-definition-inventory.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/identity/key/definition-key.h"
#include "zc/core/debug.h"
#include "zc/core/memory.h"

namespace zomlang::compiler::checker {
namespace {

int compareBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t common = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < common; ++index) {
    if (left[index] < right[index]) return -1;
    if (left[index] > right[index]) return 1;
  }
  if (left.size() < right.size()) return -1;
  if (left.size() > right.size()) return 1;
  return 0;
}

bool isModuleValueKind(identity::DefinitionKind kind) noexcept {
  return kind == identity::DefinitionKind::Constant || kind == identity::DefinitionKind::Static;
}

zc::Maybe<ast::BindingDeclarationKind> declarationKindForDeclarator(const ast::Tree& tree,
                                                                    ast::NodeId declarator) {
  zc::Maybe<ast::BindingDeclarationKind> result;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::LetStmt) return;
    const ast::NodeId declarations(syntax.payload.words[ast::kLetStmtDeclarationsWord]);
    if (!tree.contains(declarations) ||
        tree.node(declarations).kind != ast::SyntaxKind::VariableDeclaratorList) {
      return;
    }
    const auto& list = tree.node(declarations);
    const ast::NodeList values{list.payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
                               list.payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
    if (!tree.contains(values)) return;
    for (const auto value : tree.list(values)) {
      if (value != declarator) continue;
      if (result != zc::none) {
        result = zc::none;
        return;
      }
      result =
          static_cast<ast::BindingDeclarationKind>(syntax.payload.words[ast::kLetStmtKindWord]);
    }
  });
  return result;
}

zc::Maybe<identity::DefId> resolvedDefinition(const CheckerBoundModuleView& boundModule,
                                              ast::NodeId node) {
  const auto& tree = boundModule.tree();
  bool ambiguous = false;
  zc::Maybe<identity::DefId> result;
  for (const auto& resolution : boundModule.bindings().nodeBindings()) {
    if (resolution.node != node || !resolution.value.is<binder::BoundNameResolution>()) continue;
    const auto& target =
        resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
    if (target.is<binder::DefinitionBindingTarget>()) {
      const auto definition = target.get<binder::DefinitionBindingTarget>().definition;
      if (result != zc::none && result != definition) {
        ambiguous = true;
        continue;
      }
      result = definition;
      continue;
    }
    if (!target.is<binder::SemanticImportBindingTarget>()) continue;
    const auto& importBinding = target.get<binder::SemanticImportBindingTarget>().binding;
    for (const auto& fact : boundModule.resolvedImports()) {
      if (!(fact.binding == importBinding)) continue;
      const auto& imported = fact.canonicalTarget.value();
      if (!imported.is<binder::DefinitionBindingTarget>()) continue;
      const auto definition = imported.get<binder::DefinitionBindingTarget>().definition;
      if (result != zc::none && result != definition) {
        ambiguous = true;
        continue;
      }
      result = definition;
    }
  }
  if (ambiguous) return zc::none;
  if (result != zc::none) return result;
  if (!tree.contains(node)) return zc::none;
  const auto& syntax = tree.node(node);
  if (syntax.kind != ast::SyntaxKind::IdentExpr) return zc::none;
  const auto name = tree.ident(ast::IdentId(syntax.payload.words[ast::kIdentExprNameWord]));
  for (const auto& entry : boundModule.definitions().definitions()) {
    if (entry.record.name() != name) continue;
    if (!isModuleValueKind(entry.record.kind())) continue;
    if (result != zc::none) return zc::none;
    result = entry.definition;
  }
  return result;
}

void collectReferences(const CheckerBoundModuleView& boundModule, ast::NodeId node,
                       zc::Vector<identity::DefId>& references) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(node)) return;
  const auto visit = [&](ast::NodeId current) {
    if (!tree.contains(current)) return;
    if (tree.node(current).kind != ast::SyntaxKind::IdentExpr) return;
    ZC_IF_SOME(definition, resolvedDefinition(boundModule, current)) {
      for (const auto existing : references) {
        if (existing == definition) return;
      }
      references.add(definition);
    }
  };
  visit(node);
  ast::visitChildNodeIds(tree, tree.node(node), [&](ast::NodeId child) {
    collectReferences(boundModule, child, references);
  });
}

struct BindingState final {
  identity::DefId definition;
  identity::DefinitionKey key;
  ast::NodeId declarator;
  ast::NodeId initializer;
  identity::SourceSpan span;
  bool mutableBinding = false;
  bool dynamicInitialization = false;
  zc::Vector<identity::DefId> dependencies;
};

zc::Maybe<size_t> localIndex(const zc::Vector<BindingState>& bindings, identity::DefId definition) {
  for (size_t index = 0; index < bindings.size(); ++index) {
    if (bindings[index].definition == definition) return index;
  }
  return zc::none;
}

}  // namespace

zc::Maybe<ModuleInitializationAnalysis> analyzeModuleInitialization(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    bool rootCrate) {
  if (boundModule.semanticContext() != identities.semanticContext()) return zc::none;
  auto module = identities.module(boundModule.module());
  if (module == zc::none) return zc::none;
  const auto moduleKey = ZC_ASSERT_NONNULL(module).key().clone();
  const auto& tree = boundModule.tree();
  const auto definitionInventory = binder::DefinitionInventory::collect(tree);
  zc::Vector<BindingState> candidates;
  for (const auto& entry : boundModule.definitions().definitions()) {
    if (!isModuleValueKind(entry.record.kind())) continue;
    if (entry.record.module().encode().asPtr() != moduleKey.encode().asPtr()) continue;
    const binder::PatternBindingSite* patternSite = nullptr;
    if (entry.site.value().is<binder::PatternBindingSite>()) {
      patternSite = &entry.site.value().get<binder::PatternBindingSite>();
    } else {
      for (const auto& candidate : definitionInventory.definitions()) {
        if (candidate.node != entry.node || candidate.kind != entry.record.kind()) continue;
        if (!candidate.site.value().is<binder::PatternBindingSite>()) continue;
        patternSite = &candidate.site.value().get<binder::PatternBindingSite>();
        break;
      }
    }
    if (patternSite == nullptr || !tree.contains(patternSite->introducer) ||
        tree.node(patternSite->introducer).kind != ast::SyntaxKind::VariableDeclarator) {
      continue;
    }
    if (!tree.contains(entry.node)) return zc::none;
    const auto& declarator = tree.node(patternSite->introducer);
    const ast::NodeId initializer(declarator.payload.words[ast::kVariableDeclaratorInitWord]);
    auto bindingKind = declarationKindForDeclarator(tree, patternSite->introducer);
    if (bindingKind == zc::none) return zc::none;
    const bool mutableBinding = entry.record.kind() == identity::DefinitionKind::Static &&
                                ZC_ASSERT_NONNULL(bindingKind) == ast::BindingDeclarationKind::Mut;
    // Non-root crates keep every mutable binding classified as dynamic so the
    // cross-crate capability gate rejects them fail closed. Root crates only
    // classify a mutable binding as dynamic when its initializer reads a local
    // mutable binding (itself, a forward reference, or an earlier mutable).
    const bool dynamicInitialization = mutableBinding && !rootCrate;
    candidates.add(BindingState{entry.definition,
                                entry.key.clone(),
                                patternSite->introducer,
                                initializer,
                                entry.source.clone(),
                                mutableBinding,
                                dynamicInitialization,
                                {}});
  }
  const auto bytesLess = [](zc::ArrayPtr<const uint8_t> left,
                            zc::ArrayPtr<const uint8_t> right) noexcept {
    return compareBytes(left, right) < 0;
  };
  basic::stableSort(candidates.asPtr(), [&](const auto& left, const auto& right) {
    if (left.span.byteStart() != right.span.byteStart()) {
      return left.span.byteStart() < right.span.byteStart();
    }
    return bytesLess(left.key.encode(), right.key.encode());
  });
  for (auto& binding : candidates) {
    if (!binding.initializer || !tree.contains(binding.initializer)) continue;
    zc::Vector<identity::DefId> references;
    collectReferences(boundModule, binding.initializer, references);
    for (const auto reference : references) {
      bool include = false;
      auto targetIdentity = identities.definition(reference);
      if (targetIdentity != zc::none) {
        include = isModuleValueKind(ZC_ASSERT_NONNULL(targetIdentity).record().kind());
      } else {
        for (const auto& entry : boundModule.definitions().definitions()) {
          if (entry.definition != reference) continue;
          include = isModuleValueKind(entry.record.kind());
          break;
        }
      }
      if (!include) continue;
      binding.dependencies.add(reference);
    }
    basic::stableSort(binding.dependencies.asPtr(),
                      [&](const auto left, const auto right) noexcept {
                        auto leftIdentity = identities.definition(left);
                        auto rightIdentity = identities.definition(right);
                        if (leftIdentity == zc::none || rightIdentity == zc::none)
                          return left < right;
                        return compareBytes(ZC_ASSERT_NONNULL(leftIdentity).key().encode(),
                                            ZC_ASSERT_NONNULL(rightIdentity).key().encode()) < 0;
                      });
  }

  if (rootCrate) {
    for (size_t index = 0; index < candidates.size(); ++index) {
      if (!candidates[index].mutableBinding) continue;
      bool readsMutable = false;
      for (const auto dependency : candidates[index].dependencies) {
        auto targetIndex = localIndex(candidates, dependency);
        if (targetIndex != zc::none && candidates[ZC_ASSERT_NONNULL(targetIndex)].mutableBinding) {
          readsMutable = true;
          break;
        }
      }
      candidates[index].dynamicInitialization = readsMutable;
    }
  }
  ModuleInitializationAnalysis analysis{moduleKey.clone(), {}, {}, false};
  analysis.bindings.reserve(candidates.size());
  for (size_t index = 0; index < candidates.size(); ++index) {
    if (candidates[index].mutableBinding) analysis.hasMutableBindings = true;
    zc::Vector<identity::DefId> dependencies(candidates[index].dependencies.size());
    for (const auto dependency : candidates[index].dependencies) { dependencies.add(dependency); }
    analysis.bindings.add(ModuleInitializationBinding{
        candidates[index].definition, static_cast<uint32_t>(index),
        candidates[index].dynamicInitialization, candidates[index].mutableBinding,
        zc::mv(dependencies), candidates[index].span.clone(), candidates[index].key.encode()});
  }

  // A runtime initializer that reads a later mutable binding or itself is an
  // initialization order violation even before graph DFS closes a cycle.
  for (size_t index = 0; index < candidates.size(); ++index) {
    for (const auto dependency : candidates[index].dependencies) {
      auto targetIndex = localIndex(candidates, dependency);
      if (targetIndex == zc::none) continue;
      const size_t target = ZC_ASSERT_NONNULL(targetIndex);
      if (candidates[target].mutableBinding && target >= index) {
        analysis.cycles.add(ModuleInitializationCycleFailure{
            candidates[index].definition, candidates[target].definition,
            candidates[index].span.clone(), candidates[target].span.clone()});
        return analysis;
      }
    }
  }

  // Deterministic DFS over local bindings in source-ordinal order, with
  // dependencies visited in source-ordinal order.
  zc::Vector<uint8_t> color;
  color.resize(candidates.size());
  for (auto& value : color) value = 0;
  zc::Vector<size_t> stack;
  zc::Vector<size_t> parent;
  parent.resize(candidates.size());
  for (auto& value : parent) value = candidates.size();
  bool found = false;
  const auto visit = [&](auto& self, size_t index) -> void {
    if (found) return;
    color[index] = 1;
    stack.add(index);
    for (const auto dependency : candidates[index].dependencies) {
      auto targetIndex = localIndex(candidates, dependency);
      if (targetIndex == zc::none) continue;
      const size_t target = ZC_ASSERT_NONNULL(targetIndex);
      if (color[target] == 1) {
        analysis.cycles.add(ModuleInitializationCycleFailure{
            candidates[index].definition, candidates[target].definition,
            candidates[index].span.clone(), candidates[target].span.clone()});
        found = true;
        return;
      }
      if (color[target] == 0) {
        parent[target] = index;
        self(self, target);
        if (found) return;
      }
    }
    stack.removeLast();
    color[index] = 2;
  };
  for (size_t index = 0; index < candidates.size() && !found; ++index) {
    if (color[index] == 0) visit(visit, index);
  }
  return analysis;
}

ModuleInitializationTaskConstruct::ModuleInitializationTaskConstruct(
    identity::SourceSpan&& sourceSpan, ModuleTaskConstructKind kind, uint32_t preorder) noexcept
    : sourceSpan(zc::mv(sourceSpan)), kind(kind), preorder(preorder) {}

ModuleInitializationTaskConstruct ModuleInitializationTaskConstruct::clone() const {
  return ModuleInitializationTaskConstruct{sourceSpan.clone(), kind, preorder};
}

zc::Maybe<zc::Vector<ModuleInitializationTaskConstruct>> collectModuleTaskConstructs(
    const CheckerBoundModuleView& boundModule, const checked::VerifiedCheckedFacts& facts) {
  const auto& tree = boundModule.tree();
  const auto& parsedModule = boundModule.parsedModule();
  zc::Vector<uint32_t> preorders;
  preorders.resize(tree.nodeCount() + 1);
  for (auto& ordinal : preorders) { ordinal = UINT32_MAX; }
  uint32_t nextPreorder = 0;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node&) {
    if (node.value < preorders.size()) { preorders[node.value] = nextPreorder; }
    ++nextPreorder;
  });
  struct Entry final {
    ast::NodeId node;
    ModuleTaskConstructKind kind;
    identity::SourceSpan span;
    uint32_t preorder;
  };
  zc::Vector<Entry> entries;
  const auto addNode = [&](ast::NodeId node, ModuleTaskConstructKind kind,
                           const identity::SourceSpan* knownSpan) -> bool {
    if (!tree.contains(node) || node.value >= preorders.size() ||
        preorders[node.value] == UINT32_MAX) {
      return false;
    }
    for (const auto& existing : entries) {
      if (existing.node == node) return true;
    }
    zc::Maybe<identity::SourceSpan> span;
    if (knownSpan != nullptr) {
      span = knownSpan->clone();
    } else {
      span = parsedModule.spanFor(tree.node(node).range);
    }
    if (span == zc::none) return false;
    entries.add(Entry{node, kind, zc::mv(ZC_ASSERT_NONNULL(span)), preorders[node.value]});
    return true;
  };
  for (const auto& entry : facts.taskSpawns().entries()) {
    if (!addNode(entry.key, ModuleTaskConstructKind::Spawn, &entry.value.sourceSpan)) {
      return zc::none;
    }
  }
  for (const auto& entry : facts.taskJoins().entries()) {
    if (!addNode(entry.key, ModuleTaskConstructKind::Join, &entry.value.sourceSpan)) {
      return zc::none;
    }
  }
  bool scopesOk = true;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (!scopesOk) return;
    if (syntax.kind != ast::SyntaxKind::ScopeExpression) return;
    if (!addNode(node, ModuleTaskConstructKind::Scope, nullptr)) scopesOk = false;
  });
  if (!scopesOk) return zc::none;
  basic::stableSort(entries.asPtr(), [](const Entry& left, const Entry& right) {
    if (left.span.byteStart() != right.span.byteStart()) {
      return left.span.byteStart() < right.span.byteStart();
    }
    if (left.span.byteEnd() != right.span.byteEnd()) {
      return left.span.byteEnd() < right.span.byteEnd();
    }
    return left.preorder < right.preorder;
  });
  zc::Vector<ModuleInitializationTaskConstruct> result(entries.size());
  for (auto& entry : entries) {
    result.add(ModuleInitializationTaskConstruct{zc::mv(entry.span), entry.kind, entry.preorder});
  }
  return zc::mv(result);
}

}  // namespace zomlang::compiler::checker
