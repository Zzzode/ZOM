// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>

#include "compiler/checker/facts/constant-evaluation.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-node-table.h"
#include "zc/core/map.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::hir::detail {
namespace {

bool isLocalDependency(identity::DefId definition,
                       const checker::CheckerIdentityAuthority& identities,
                       const zc::Array<uint8_t>& moduleKeyBytes,
                       zc::HashMap<identity::DefId, bool>& cache) {
  ZC_IF_SOME(cached, cache.find(definition)) { return cached; }
  bool local = false;
  auto entry = identities.definition(definition);
  if (entry != zc::none) {
    ZC_IF_SOME(value, entry) {
      auto recordKey = value.record().module().encode();
      local = recordKey.asPtr() == moduleKeyBytes.asPtr();
    }
  }
  cache.insert(definition, local);
  return local;
}

}  // namespace

zc::Maybe<uint32_t> verifyHirConstantDependencyCycles(
    zc::ArrayPtr<const HirValueDeclaration> declarations,
    const checker::CheckerIdentityAuthority& identities, identity::ModuleId module) {
  auto moduleEntry = identities.module(module);
  if (moduleEntry == zc::none) return zc::Maybe<uint32_t>(1);
  const auto moduleKeyBytes = ZC_ASSERT_NONNULL(moduleEntry).key().encode();
  zc::HashMap<identity::DefId, size_t> declarationIndex;
  declarationIndex.reserve(declarations.size());
  for (size_t index = 0; index < declarations.size(); ++index) {
    if (declarationIndex.find(declarations[index].definition) == zc::none) {
      declarationIndex.insert(declarations[index].definition, index);
    }
  }
  zc::HashMap<identity::DefId, bool> localCache;
  localCache.reserve(declarations.size() * 2 + 8);
  zc::Vector<uint8_t> state;
  state.resize(declarations.size());
  for (auto& value : state) { value = 0; }
  bool cycle = false;
  const auto visit = [&](auto&& self, size_t index) -> void {
    if (cycle) return;
    if (state[index] == 1) {
      cycle = true;
      return;
    }
    if (state[index] == 2) return;
    state[index] = 1;
    for (const auto& dependency : declarations[index].dependencies) {
      if (!isLocalDependency(dependency.definition, identities, moduleKeyBytes, localCache)) {
        continue;
      }
      auto target = declarationIndex.find(dependency.definition);
      if (target == zc::none) {
        cycle = true;
        return;
      }
      self(self, ZC_ASSERT_NONNULL(target));
      if (cycle) return;
    }
    state[index] = 2;
  };
  for (size_t index = 0; index < declarations.size(); ++index) {
    if (state[index] != 0) continue;
    visit(visit, index);
    if (cycle) return zc::Maybe<uint32_t>(1);
  }
  return zc::none;
}

zc::Maybe<uint32_t> verifyHirValueConstants(const HirNodeBuilder& builder,
                                            const checker::checked::VerifiedCheckedFacts& facts,
                                            const checker::CheckerIdentityAuthority& identities,
                                            const type::SemanticTypeStore& semanticTypes,
                                            identity::ModuleId module) {
  const auto& declarations = builder.table.declarations();
  auto moduleEntry = identities.module(module);
  if (moduleEntry == zc::none) return zc::Maybe<uint32_t>(1);
  const auto moduleKeyBytes = ZC_ASSERT_NONNULL(moduleEntry).key().encode();
  zc::HashMap<identity::DefId, bool> localCache;
  localCache.reserve(declarations.size() * 2 + 8);
  const auto isLocalDefinition = [&](identity::DefId definition) -> bool {
    return isLocalDependency(definition, identities, moduleKeyBytes, localCache);
  };
  zc::HashMap<identity::DefId, size_t> declarationIndex;
  declarationIndex.reserve(declarations.size());
  for (size_t index = 0; index < declarations.size(); ++index) {
    if (declarationIndex.find(declarations[index].definition) == zc::none) {
      declarationIndex.insert(declarations[index].definition, index);
    }
  }
  zc::Vector<uint8_t> seenOrdinals;
  seenOrdinals.resize(declarations.size());
  for (auto& value : seenOrdinals) { value = 0; }
  for (const auto& declaration : declarations) {
    if (declaration.sourceOrdinal >= declarations.size()) { return declaration.node.ordinal(); }
    if (seenOrdinals[declaration.sourceOrdinal] != 0) { return declaration.node.ordinal(); }
    seenOrdinals[declaration.sourceOrdinal] = 1;
    const bool immutableConstant =
        declaration.definitionKind == identity::DefinitionKind::Constant ||
        (declaration.definitionKind == identity::DefinitionKind::Static &&
         declaration.mutability == type::semantic::Mutability::Const);
    if (declaration.definitionKind == identity::DefinitionKind::Constant &&
        declaration.mutability != type::semantic::Mutability::Const) {
      return declaration.node.ordinal();
    }
    auto constantEntry = facts.constants().entryFor(declaration.definition);
    if (!immutableConstant) {
      if (declaration.definitionKind != identity::DefinitionKind::Static ||
          declaration.mutability != type::semantic::Mutability::Mutable ||
          constantEntry != zc::none || declaration.dependencies.size() != 0 ||
          declaration.declaredType != declaration.inferredType) {
        return declaration.node.ordinal();
      }
      auto initializer = builder.table.runtimeInitializers(declaration.initializer);
      if (initializer == zc::none || ZC_ASSERT_NONNULL(initializer).operations.size() < 2 ||
          ZC_ASSERT_NONNULL(initializer).type != declaration.inferredType) {
        return declaration.node.ordinal();
      }
      const auto& operations = ZC_ASSERT_NONNULL(initializer).operations;
      const auto& store = operations[operations.size() - 1];
      if (store.kind != checker::constant_evaluation::RuntimeInitializerOpKind::GlobalStore ||
          store.definition != declaration.definition) {
        return declaration.node.ordinal();
      }
      if (declaration.constantValue != zc::none) {
        const auto& root = operations[ZC_ASSERT_NONNULL(initializer).root];
        if (operations.size() != 2 ||
            root.kind != checker::constant_evaluation::RuntimeInitializerOpKind::Literal ||
            root.constant == zc::none ||
            !sameConstant(ZC_ASSERT_NONNULL(declaration.constantValue),
                          ZC_ASSERT_NONNULL(root.constant), module, identities, semanticTypes)) {
          return declaration.node.ordinal();
        }
      }
      continue;
    }
    if (constantEntry == zc::none || declaration.constantValue == zc::none) {
      return declaration.node.ordinal();
    }
    const auto& evaluated = ZC_ASSERT_NONNULL(constantEntry).value;
    if (evaluated.definition != declaration.definition ||
        evaluated.type != declaration.inferredType ||
        declaration.declaredType != declaration.inferredType ||
        evaluated.sourceOrdinal != declaration.sourceOrdinal ||
        !sameConstant(ZC_ASSERT_NONNULL(declaration.constantValue), evaluated.value, module,
                      identities, semanticTypes) ||
        evaluated.dependencies.size() != declaration.dependencies.size()) {
      return declaration.node.ordinal();
    }
    const auto dependencyEntries = evaluated.dependencies.entries();
    for (size_t index = 0; index < declaration.dependencies.size(); ++index) {
      const auto& dependency = declaration.dependencies[index];
      const auto& expected = dependencyEntries[index];
      auto identity = identities.definition(dependency.definition);
      if (identity == zc::none) return declaration.node.ordinal();
      bool moduleValueKind = false;
      ZC_IF_SOME(record, identity) {
        const auto kind = record.record().kind();
        moduleValueKind =
            kind == identity::DefinitionKind::Constant || kind == identity::DefinitionKind::Static;
      }
      if (!moduleValueKind) return declaration.node.ordinal();
      if (dependency.definition != expected.key || dependency.digest != expected.value ||
          dependency.definition == declaration.definition) {
        return declaration.node.ordinal();
      }
      if (isLocalDefinition(dependency.definition)) {
        if (declarationIndex.find(dependency.definition) == zc::none) {
          return declaration.node.ordinal();
        }
        auto dependencyFact = facts.constants().entryFor(dependency.definition);
        if (dependencyFact == zc::none) { return declaration.node.ordinal(); }
        auto digest = checker::constant_evaluation::valueDigest(
            ZC_ASSERT_NONNULL(dependencyFact).value.value, module, identities, semanticTypes);
        if (digest == zc::none || ZC_ASSERT_NONNULL(digest) != dependency.digest) {
          return declaration.node.ordinal();
        }
      }
    }
  }
  return verifyHirConstantDependencyCycles(declarations, identities, module);
}

}  // namespace zomlang::compiler::hir::detail
