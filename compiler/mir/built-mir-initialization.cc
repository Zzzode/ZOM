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
// See the License for the specific language governing permissions and limitations
// under the License.

#include "compiler/checker/facts/signature-facts.h"
#include "compiler/mir/built-mir-internal.h"
#include "zc/core/map.h"

namespace zomlang::compiler::mir::detail {

bool sameConstantValue(const checker::checked::CanonicalConstValue& left,
                       const checker::checked::CanonicalConstValue& right,
                       identity::ModuleId module,
                       const checker::CheckerIdentityAuthority& identities,
                       const type::SemanticTypeStore& semanticTypes) {
  auto leftBytes =
      checker::signature::SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
          left, module, identities, semanticTypes);
  auto rightBytes =
      checker::signature::SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
          right, module, identities, semanticTypes);
  if (leftBytes == zc::none || rightBytes == zc::none) return false;
  bool equal = false;
  ZC_IF_SOME(leftValue, leftBytes) {
    ZC_IF_SOME(rightValue, rightBytes) { equal = leftValue.asPtr() == rightValue.asPtr(); }
  }
  return equal;
}

bool populateRuntimeInitializer(const hir::HirRuntimeInitializerExpression& node,
                                identity::SemanticTypeId type, identity::DefId definition,
                                MirGlobalDeclaration& global) {
  if (node.type != type || node.operations.size() < 2 || node.root >= node.operations.size() - 1 ||
      node.operations[node.operations.size() - 1].kind !=
          checker::constant_evaluation::RuntimeInitializerOpKind::GlobalStore ||
      node.operations[node.operations.size() - 1].definition != definition) {
    return false;
  }
  global.runtimeInitialized = true;
  global.runtimeRoot = node.root;
  for (const auto& operation : node.operations) {
    MirRuntimeInitializerNode converted;
    converted.kind = static_cast<MirRuntimeInitializerOpKind>(operation.kind);
    converted.type = operation.type;
    converted.definition = operation.definition;
    converted.operation = operation.operation;
    converted.operandA = operation.operandA;
    converted.operandB = operation.operandB;
    for (const auto operand : operation.operands) converted.operands.add(operand);
    for (const auto field : operation.fields) converted.fields.add(field);
    ZC_IF_SOME(constant, operation.constant) { converted.constant = constant.clone(); }
    global.runtimeOperations.add(zc::mv(converted));
  }
  for (const auto& dependency : node.dependencies) { global.runtimeDependencies.add(dependency); }
  return true;
}

bool runtimeInitializerMatches(const hir::HirRuntimeInitializerExpression& node,
                               const MirGlobalDeclaration& global, identity::ModuleId module,
                               const checker::CheckerIdentityAuthority& identities,
                               const type::SemanticTypeStore& semanticTypes) {
  if (node.type != global.type || node.root != global.runtimeRoot ||
      node.operations.size() != global.runtimeOperations.size() ||
      node.dependencies.size() != global.runtimeDependencies.size()) {
    return false;
  }
  for (size_t dependencyIndex = 0; dependencyIndex < node.dependencies.size(); ++dependencyIndex) {
    if (node.dependencies[dependencyIndex] != global.runtimeDependencies[dependencyIndex]) {
      return false;
    }
  }
  for (size_t opIndex = 0; opIndex < node.operations.size(); ++opIndex) {
    const auto& expected = node.operations[opIndex];
    const auto& actual = global.runtimeOperations[opIndex];
    if (static_cast<uint8_t>(expected.kind) != static_cast<uint8_t>(actual.kind) ||
        expected.type != actual.type || expected.definition != actual.definition ||
        expected.operation != actual.operation || expected.operandA != actual.operandA ||
        expected.operandB != actual.operandB ||
        expected.operands.size() != actual.operands.size() ||
        expected.fields.size() != actual.fields.size() ||
        (expected.constant == zc::none) != (actual.constant == zc::none)) {
      return false;
    }
    for (size_t operandIndex = 0; operandIndex < expected.operands.size(); ++operandIndex) {
      if (expected.operands[operandIndex] != actual.operands[operandIndex]) { return false; }
    }
    for (size_t fieldIndex = 0; fieldIndex < expected.fields.size(); ++fieldIndex) {
      if (expected.fields[fieldIndex] != actual.fields[fieldIndex]) { return false; }
    }
    if (expected.constant != zc::none &&
        !sameConstantValue(ZC_ASSERT_NONNULL(actual.constant), ZC_ASSERT_NONNULL(expected.constant),
                           module, identities, semanticTypes)) {
      return false;
    }
  }
  if (global.runtimeOperations.size() < 2 ||
      global.runtimeOperations[global.runtimeOperations.size() - 1].kind !=
          MirRuntimeInitializerOpKind::GlobalStore ||
      global.runtimeOperations[global.runtimeOperations.size() - 1].definition !=
          global.definition ||
      global.runtimeRoot >= global.runtimeOperations.size() - 1) {
    return false;
  }
  return true;
}

bool globalDependenciesMatch(const hir::HirValueDeclaration& declaration,
                             const MirGlobalDeclaration& global) {
  for (size_t dependencyIndex = 0; dependencyIndex < global.dependencies.size();
       ++dependencyIndex) {
    if (global.dependencies[dependencyIndex].definition !=
            declaration.dependencies[dependencyIndex].definition ||
        global.dependencies[dependencyIndex].digest !=
            declaration.dependencies[dependencyIndex].digest) {
      return false;
    }
  }
  return true;
}

bool verifyGlobalDeclaration(const hir::HirValueDeclaration& declaration,
                             const MirGlobalDeclaration& global,
                             const hir::VerifiedHirModule& hirModule, identity::ModuleId module,
                             const checker::CheckerIdentityAuthority& identities,
                             const type::SemanticTypeStore& semanticTypes) {
  using identity::DefinitionKind;
  const bool immutableConstant = declaration.definitionKind == DefinitionKind::Constant ||
                                 (declaration.definitionKind == DefinitionKind::Static &&
                                  declaration.mutability == type::semantic::Mutability::Const);
  const bool mutableStatic = declaration.definitionKind == DefinitionKind::Static &&
                             declaration.mutability == type::semantic::Mutability::Mutable;
  if (!immutableConstant && !mutableStatic) return false;
  if (immutableConstant && declaration.constantValue == zc::none) return false;
  const bool external = declaration.visibility.kind() == hir::HirVisibilityKind::External;
  if (global.definitionKind != declaration.definitionKind ||
      global.mutability != declaration.mutability || global.type != declaration.inferredType ||
      global.sourceOrdinal != declaration.sourceOrdinal ||
      global.linkage != (external ? MirGlobalLinkage::External : MirGlobalLinkage::Internal) ||
      global.visibility !=
          (external ? MirGlobalVisibility::External : MirGlobalVisibility::Module) ||
      global.dependencies.size() != declaration.dependencies.size()) {
    return false;
  }
  if (immutableConstant) {
    if (global.runtimeInitialized || global.constantValue == zc::none ||
        !sameConstantValue(ZC_ASSERT_NONNULL(global.constantValue),
                           ZC_ASSERT_NONNULL(declaration.constantValue), module, identities,
                           semanticTypes)) {
      return false;
    }
  } else {
    if (external || !global.runtimeInitialized) return false;
    if ((global.constantValue == zc::none) != (declaration.constantValue == zc::none)) {
      return false;
    }
    if (global.constantValue != zc::none &&
        !sameConstantValue(ZC_ASSERT_NONNULL(global.constantValue),
                           ZC_ASSERT_NONNULL(declaration.constantValue), module, identities,
                           semanticTypes)) {
      return false;
    }
    auto runtime = hirModule.runtimeInitializers(declaration.initializer);
    if (runtime == zc::none) return false;
    if (!runtimeInitializerMatches(ZC_ASSERT_NONNULL(runtime), global, module, identities,
                                   semanticTypes)) {
      return false;
    }
  }
  return globalDependenciesMatch(declaration, global);
}

bool validateModuleGlobalReferences(zc::ArrayPtr<const MirGlobalDeclaration> globals,
                                    const checker::CheckerIdentityAuthority& identities,
                                    identity::ModuleId module,
                                    const MirGlobalDeclaration* replacement) {
  using identity::DefinitionKind;
  using type::semantic::Mutability;
  auto moduleEntry = identities.module(module);
  if (moduleEntry == zc::none) return false;
  const auto moduleKeyBytes = ZC_ASSERT_NONNULL(moduleEntry).key().encode();
  if (replacement != nullptr) {
    bool declared = false;
    for (const auto& global : globals) {
      if (global.definition == replacement->definition) {
        declared = true;
        break;
      }
    }
    if (!declared) return false;
  }
  const auto effective = [&](size_t position) -> const MirGlobalDeclaration& {
    if (replacement != nullptr && globals[position].definition == replacement->definition) {
      return *replacement;
    }
    return globals[position];
  };
  const auto hasDefinitionKind = [&](identity::DefId definition, DefinitionKind kind) -> bool {
    if (definition == identity::DefId{} || !definition.isValid()) return false;
    auto entry = identities.definition(definition);
    if (entry == zc::none) return false;
    bool matches = false;
    ZC_IF_SOME(value, entry) { matches = value.record().kind() == kind; }
    return matches;
  };
  const auto hasFieldOwner = [&](identity::DefId field, identity::DefId owner) -> bool {
    auto fieldEntry = identities.definition(field);
    auto ownerEntry = identities.definition(owner);
    if (fieldEntry == zc::none || ownerEntry == zc::none) return false;
    bool matches = false;
    ZC_IF_SOME(fieldValue, fieldEntry) {
      ZC_IF_SOME(ownerValue, ownerEntry) {
        if (fieldValue.record().kind() != DefinitionKind::Field) return false;
        const auto owners = fieldValue.record().owners();
        if (owners.size() == 0) return false;
        ZC_IF_SOME(ownerKey, owners.back().definitionKey()) {
          matches = ownerKey == ownerValue.key();
        }
      }
    }
    return matches;
  };
  zc::HashMap<identity::DefId, size_t> index;
  index.reserve(globals.size());
  for (size_t position = 0; position < globals.size(); ++position) {
    const auto& global = effective(position);
    if (global.definition == identity::DefId{} || !global.definition.isValid() ||
        global.sourceOrdinal != position || index.find(global.definition) != zc::none) {
      return false;
    }
    if ((global.definitionKind != DefinitionKind::Constant &&
         global.definitionKind != DefinitionKind::Static) ||
        (global.mutability != Mutability::Const && global.mutability != Mutability::Mutable)) {
      return false;
    }
    auto definitionEntry = identities.definition(global.definition);
    if (definitionEntry == zc::none) return false;
    bool definitionMatches = false;
    ZC_IF_SOME(record, definitionEntry) {
      const auto ownerKey = record.record().module().encode();
      definitionMatches = record.record().kind() == global.definitionKind &&
                          ownerKey.asPtr() == moduleKeyBytes.asPtr();
    }
    if (!definitionMatches) return false;
    if (global.mutability == Mutability::Mutable &&
        (global.definitionKind != DefinitionKind::Static || !global.runtimeInitialized)) {
      return false;
    }
    if (global.mutability == Mutability::Const && global.constantValue == zc::none) return false;
    if (global.runtimeInitialized && (global.mutability != Mutability::Mutable ||
                                      global.definitionKind != DefinitionKind::Static ||
                                      global.linkage != MirGlobalLinkage::Internal ||
                                      global.visibility != MirGlobalVisibility::Module)) {
      return false;
    }
    index.insert(global.definition, position);
  }
  for (size_t position = 0; position < globals.size(); ++position) {
    const auto& global = effective(position);
    zc::HashSet<identity::DefId> seenGlobalDependencies;
    for (const auto& dependency : global.dependencies) {
      if (dependency.definition == identity::DefId{} || !dependency.definition.isValid() ||
          dependency.definition == global.definition ||
          seenGlobalDependencies.contains(dependency.definition)) {
        return false;
      }
      seenGlobalDependencies.insert(dependency.definition);
      auto dependencyEntry = identities.definition(dependency.definition);
      if (dependencyEntry == zc::none) return false;
      bool moduleValueKind = false;
      bool localDependency = false;
      ZC_IF_SOME(record, dependencyEntry) {
        const auto kind = record.record().kind();
        moduleValueKind = kind == DefinitionKind::Constant || kind == DefinitionKind::Static;
        auto recordKey = record.record().module().encode();
        localDependency = recordKey.asPtr() == moduleKeyBytes.asPtr();
      }
      if (!moduleValueKind) return false;
      auto found = index.find(dependency.definition);
      if (localDependency && found == zc::none) return false;
      if (found != zc::none) {
        const auto& target = effective(ZC_ASSERT_NONNULL(found));
        if (target.definitionKind != DefinitionKind::Constant &&
            target.definitionKind != DefinitionKind::Static) {
          return false;
        }
      }
    }
    if (!global.runtimeInitialized) {
      if (!global.runtimeOperations.empty() || !global.runtimeDependencies.empty() ||
          global.runtimeRoot != 0) {
        return false;
      }
      continue;
    }
    for (const auto& operation : global.runtimeOperations) {
      if (operation.kind == MirRuntimeInitializerOpKind::GlobalLoad) {
        if (operation.definition == identity::DefId{} || !operation.definition.isValid() ||
            operation.definition == global.definition ||
            !hasDefinitionKind(operation.definition, DefinitionKind::Static)) {
          return false;
        }
        auto found = index.find(operation.definition);
        if (found == zc::none) return false;
        const auto& target = effective(ZC_ASSERT_NONNULL(found));
        if (target.definitionKind != DefinitionKind::Static ||
            target.mutability != Mutability::Mutable || !target.runtimeInitialized ||
            operation.type != target.type || target.sourceOrdinal >= global.sourceOrdinal) {
          return false;
        }
        continue;
      }
      if (operation.kind == MirRuntimeInitializerOpKind::StructAggregate) {
        if (!hasDefinitionKind(operation.definition, DefinitionKind::Struct)) return false;
        for (const auto field : operation.fields) {
          if (!hasDefinitionKind(field, DefinitionKind::Field) ||
              !hasFieldOwner(field, operation.definition)) {
            return false;
          }
        }
        continue;
      }
      if (operation.kind == MirRuntimeInitializerOpKind::EnumVariant) {
        if (!hasDefinitionKind(operation.definition, DefinitionKind::EnumVariant)) return false;
      }
    }
    zc::HashSet<identity::DefId> seenDependencies;
    for (const auto& dependency : global.runtimeDependencies) {
      if (dependency == identity::DefId{} || !dependency.isValid() ||
          dependency == global.definition || seenDependencies.contains(dependency)) {
        return false;
      }
      seenDependencies.insert(dependency);
      auto found = index.find(dependency);
      if (found == zc::none) {
        auto dependencyEntry = identities.definition(dependency);
        if (dependencyEntry == zc::none) return false;
        bool external = false;
        bool moduleValueKind = false;
        ZC_IF_SOME(record, dependencyEntry) {
          auto recordKey = record.record().module().encode();
          external = recordKey.asPtr() != moduleKeyBytes.asPtr();
          const auto kind = record.record().kind();
          moduleValueKind = kind == DefinitionKind::Constant || kind == DefinitionKind::Static;
        }
        if (!external || !moduleValueKind) return false;
        continue;
      }
      const auto& target = effective(ZC_ASSERT_NONNULL(found));
      if (target.mutability == Mutability::Mutable &&
          target.sourceOrdinal >= global.sourceOrdinal) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace zomlang::compiler::mir::detail
