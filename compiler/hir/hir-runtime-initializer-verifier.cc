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

#include "compiler/hir/hir-structure.h"

namespace zomlang::compiler::hir::detail {

bool verifyRuntimeInitializerRecord(const HirRuntimeInitializerExpression& node,
                                    const HirStructure& structure, const HirNodeTable& table,
                                    const zc::HashMap<identity::DefId, size_t>& declarationIndex,
                                    identity::ModuleId module,
                                    const checker::CheckerIdentityAuthority& identities) {
  if (!structure.typeExists(node.type) || node.operations.size() == 0 ||
      node.root >= node.operations.size()) {
    return false;
  }
  const auto p0 = checker::constant_evaluation::RuntimeInitializerOpKind::Literal;
  const auto p1 = checker::constant_evaluation::RuntimeInitializerOpKind::GlobalLoad;
  const auto p2 = checker::constant_evaluation::RuntimeInitializerOpKind::Unary;
  const auto p3 = checker::constant_evaluation::RuntimeInitializerOpKind::Binary;
  const auto p4 = checker::constant_evaluation::RuntimeInitializerOpKind::ArrayAggregate;
  const auto p5 = checker::constant_evaluation::RuntimeInitializerOpKind::StructAggregate;
  const auto p6 = checker::constant_evaluation::RuntimeInitializerOpKind::EnumVariant;
  const auto p7 = checker::constant_evaluation::RuntimeInitializerOpKind::GlobalStore;
  if (node.operations.size() < 2 || node.root >= node.operations.size() - 1) return false;
  const HirValueDeclaration* owner = nullptr;
  for (const auto& declaration : table.declarations()) {
    if (declaration.initializer != node.node) continue;
    if (owner != nullptr) return false;
    owner = &declaration;
  }
  if (owner == nullptr || owner->definition == identity::DefId{} || !owner->definition.isValid() ||
      owner->definitionKind != identity::DefinitionKind::Static ||
      owner->mutability != type::semantic::Mutability::Mutable ||
      owner->declaredType != node.type || owner->inferredType != node.type) {
    return false;
  }
  const auto binaryAllowed = [](checker::PrimitiveOperation operation) {
    const auto byte = static_cast<uint8_t>(operation);
    const bool arithmetic = byte >= 0x0c && byte <= 0x19 && byte != 0x11;
    const bool comparison = byte >= 0x1a && byte <= 0x21;
    return arithmetic || comparison;
  };
  const auto hasDefinitionKind = [&](identity::DefId definition,
                                     identity::DefinitionKind kind) -> bool {
    if (definition == identity::DefId{} || !definition.isValid() ||
        !structure.definition(definition)) {
      return false;
    }
    auto entry = identities.definition(definition);
    if (entry == zc::none) return false;
    bool matches = false;
    ZC_IF_SOME(value, entry) { matches = value.record().kind() == kind; }
    return matches;
  };
  const auto hasOwner = [&](identity::DefId member, identity::DefId expectedOwner) -> bool {
    auto memberEntry = identities.definition(member);
    auto ownerEntry = identities.definition(expectedOwner);
    if (memberEntry == zc::none || ownerEntry == zc::none) return false;
    bool matches = false;
    ZC_IF_SOME(memberValue, memberEntry) {
      ZC_IF_SOME(ownerValue, ownerEntry) {
        const auto owners = memberValue.record().owners();
        if (owners.size() == 0) return false;
        ZC_IF_SOME(ownerKey, owners.back().definitionKey()) {
          matches = ownerKey == ownerValue.key();
        }
      }
    }
    return matches;
  };
  for (size_t index = 0; index < node.operations.size(); ++index) {
    const auto& operation = node.operations[index];
    if (!structure.typeExists(operation.type)) return false;
    if (operation.kind != p0 && operation.constant != zc::none) return false;
    const bool last = index + 1 == node.operations.size();
    if (operation.kind == p7) {
      if (!last || operation.definition != owner->definition ||
          operation.definition == identity::DefId{} ||
          !structure.definition(operation.definition) || operation.operandA >= index ||
          operation.operandA != node.root || operation.operandB != 0 ||
          operation.operation != checker::PrimitiveOperation::Add ||
          operation.operands.size() != 0 || operation.fields.size() != 0 ||
          operation.constant != zc::none || operation.type != node.type ||
          operation.type != node.operations[operation.operandA].type) {
        return false;
      }
      continue;
    }
    if (operation.kind == p0) {
      if (operation.constant == zc::none || operation.definition != identity::DefId{} ||
          operation.operandA != 0 || operation.operandB != 0 || operation.operands.size() != 0 ||
          operation.fields.size() != 0) {
        return false;
      }
      continue;
    }
    if (operation.kind == p1) {
      if (operation.definition == identity::DefId{} || !operation.definition.isValid() ||
          operation.definition == owner->definition ||
          !structure.definition(operation.definition) || operation.operandA != 0 ||
          operation.operandB != 0 || operation.operands.size() != 0 ||
          operation.fields.size() != 0) {
        return false;
      }
      auto target = declarationIndex.find(operation.definition);
      if (target == zc::none) return false;
      const auto& declaration = table.declarations()[ZC_ASSERT_NONNULL(target)];
      if (declaration.definitionKind != identity::DefinitionKind::Static ||
          declaration.mutability != type::semantic::Mutability::Mutable ||
          declaration.declaredType != operation.type ||
          declaration.inferredType != operation.type ||
          declaration.sourceOrdinal >= owner->sourceOrdinal) {
        return false;
      }
      continue;
    }
    if (operation.kind == p2) {
      const auto operationByte = static_cast<uint8_t>(operation.operation);
      if (operation.definition != identity::DefId{} || operationByte < 0x01 ||
          operationByte > 0x04 || operation.operandA >= index ||
          operation.type != node.operations[operation.operandA].type || operation.operandB != 0 ||
          operation.operands.size() != 0 || operation.fields.size() != 0) {
        return false;
      }
      continue;
    }
    if (operation.kind == p3) {
      if (operation.definition != identity::DefId{} || !binaryAllowed(operation.operation) ||
          operation.operandA >= index || operation.operandB >= index ||
          operation.operands.size() != 0 || operation.fields.size() != 0) {
        return false;
      }
      continue;
    }
    if (operation.kind == p4) {
      if (operation.operandA != 0 || operation.operandB != 0 || operation.fields.size() != 0 ||
          operation.operands.size() == 0 || operation.definition != identity::DefId{}) {
        return false;
      }
      for (const auto operand : operation.operands) {
        if (operand >= index) return false;
      }
      continue;
    }
    if (operation.kind == p6) {
      if (operation.operandA != 0 || operation.operandB != 0 || operation.fields.size() != 0 ||
          operation.operands.size() == 0 ||
          !hasDefinitionKind(operation.definition, identity::DefinitionKind::EnumVariant)) {
        return false;
      }
      auto typeLookup = structure.types.get(operation.type);
      if (!typeLookup.is<type::SemanticTypeLookup>()) return false;
      const auto& typeData = typeLookup.get<type::SemanticTypeLookup>().data();
      if (!typeData.is<type::semantic::NominalTypeData>()) return false;
      const auto enumDefinition = typeData.get<type::semantic::NominalTypeData>().definition;
      if (!hasDefinitionKind(enumDefinition, identity::DefinitionKind::Enum) ||
          !hasOwner(operation.definition, enumDefinition)) {
        return false;
      }
      for (const auto operand : operation.operands) {
        if (operand >= index) return false;
      }
      continue;
    }
    if (operation.kind == p5) {
      if (!hasDefinitionKind(operation.definition, identity::DefinitionKind::Struct) ||
          operation.operandA != 0 || operation.operandB != 0 || operation.operands.size() == 0 ||
          operation.fields.size() != operation.operands.size()) {
        return false;
      }
      for (const auto field : operation.fields) {
        if (!hasDefinitionKind(field, identity::DefinitionKind::Field) ||
            !hasOwner(field, operation.definition)) {
          return false;
        }
      }
      for (const auto operand : operation.operands) {
        if (operand >= index) return false;
      }
      continue;
    }
    return false;
  }
  if (node.operations[node.operations.size() - 1].kind != p7) return false;
  zc::HashSet<identity::DefId> seenDependencies;
  for (const auto& dependency : node.dependencies) {
    if (dependency == identity::DefId{} || !dependency.isValid() ||
        dependency == owner->definition || seenDependencies.contains(dependency)) {
      return false;
    }
    seenDependencies.insert(dependency);
    auto found = declarationIndex.find(dependency);
    if (found == zc::none) {
      if (!structure.definition(dependency) || structure.defines(dependency, module)) return false;
      auto identity = identities.definition(dependency);
      if (identity == zc::none) return false;
      bool moduleValueKind = false;
      ZC_IF_SOME(record, identity) {
        const auto kind = record.record().kind();
        moduleValueKind =
            kind == identity::DefinitionKind::Constant || kind == identity::DefinitionKind::Static;
      }
      if (!moduleValueKind) return false;
      continue;
    }
    const auto& target = table.declarations()[ZC_ASSERT_NONNULL(found)];
    if ((target.definitionKind != identity::DefinitionKind::Constant &&
         target.definitionKind != identity::DefinitionKind::Static) ||
        (target.mutability != type::semantic::Mutability::Const &&
         target.mutability != type::semantic::Mutability::Mutable)) {
      return false;
    }
    if (target.mutability == type::semantic::Mutability::Mutable &&
        target.sourceOrdinal >= owner->sourceOrdinal) {
      return false;
    }
  }
  return node.operations[node.root].type == node.type;
}

}  // namespace zomlang::compiler::hir::detail
