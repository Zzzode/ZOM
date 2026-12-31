// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/admission/surface-admission.h"
#include "compiler/hir/hir-graph.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-node-table.h"
#include "compiler/type/type-substitution.h"
#include "zc/core/map.h"

namespace zomlang::compiler::hir::detail {

inline uint64_t localKey(HirNodeId owner, HirLocalId local) {
  return (uint64_t{owner.ordinal()} << 32) | local.ordinal();
}

inline bool fieldOf(const checker::CheckerIdentityAuthority& identities,
                    const type::SemanticTypeStore& types, identity::SemanticTypeId receiver,
                    identity::DefId field) {
  auto record = types.get(receiver);
  if (!record.is<type::SemanticTypeLookup>()) return false;
  const auto& data = record.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::NominalTypeData>()) return false;
  auto nominal = identities.definition(data.get<type::semantic::NominalTypeData>().definition);
  auto member = identities.definition(field);
  if (nominal == zc::none || member == zc::none) return false;
  const auto& definition = ZC_ASSERT_NONNULL(member).record();
  const auto owners = definition.owners();
  if (definition.kind() != identity::DefinitionKind::Field || owners.size() == 0) return false;
  ZC_IF_SOME(owner, owners.back().definitionKey()) {
    return owner == ZC_ASSERT_NONNULL(nominal).key();
  }
  return false;
}

inline bool mutableField(const checker::CheckerIdentityAuthority& identities,
                         identity::DefId field) {
  ZC_IF_SOME(declaration, identities.definitionDeclaration(field)) {
    ZC_IF_SOME(module, identities.module(declaration.record.module())) {
      ZC_IF_SOME(bound, identities.boundModule(module.handle())) {
        if (!bound.tree().contains(declaration.node)) return false;
        const auto& syntax = bound.tree().node(declaration.node);
        return syntax.kind == ast::SyntaxKind::FieldDecl &&
               syntax.payload.words[ast::kFieldDeclIsMutWord] != 0;
      }
    }
  }
  return false;
}

/// A temporary edge table over the indexed HIR. The verifier visits it once
/// from declaration roots, independently of payload positions and node order.
struct HirStructure final {
  struct LocalStorage final {
    identity::SemanticTypeId type;
    bool mutableBinding;
    HirNodeId bindingScope;
    HirNodeId initializer{};
  };

  const type::SemanticTypeStore& types;
  const HirNodeTable& table;
  zc::Array<HirNodeStructure> nodes;
  zc::Vector<HirEdge> edges;

  zc::HashMap<identity::DefId, identity::ModuleId> definitions;
  zc::HashSet<identity::ImplId> implementations;
  zc::HashSet<identity::DefId> declarations;
  zc::HashMap<zc::ArrayPtr<const uint8_t>, HirNodeId> parameters;
  zc::HashMap<uint64_t, LocalStorage> locals;

  template <typename Record, typename Verify>
  zc::Maybe<uint32_t> pool(zc::ArrayPtr<const Record> records, HirPool kind, Verify&& verify) {
    for (size_t payloadIndex = 0; payloadIndex < records.size(); ++payloadIndex) {
      const auto& record = records[payloadIndex];
      const auto id = record.node.ordinal();
      const auto slot = table.entry(record.node);
      if (slot == zc::none || poolBit(ZC_ASSERT_NONNULL(slot).kind) != kind ||
          ZC_ASSERT_NONNULL(slot).payloadIndex != payloadIndex || nodes[id].pool != 0) {
        return id;
      }
      auto& node = nodes[id];
      node.pool = kind;
      if constexpr (requires { record.type; }) {
        node.type = record.type;
      } else if constexpr (requires { record.resultType; }) {
        node.type = record.resultType;
      } else if constexpr (requires { record.functionType; }) {
        node.type = record.functionType;
      } else if constexpr (requires { record.inferredType; }) {
        node.type = record.inferredType;
      }
      if constexpr (
          requires { record.type; } || requires { record.resultType; } ||
          requires { record.functionType; } || requires { record.inferredType; }) {
        if (!typeExists(node.type)) return id;
      }
      if constexpr (requires { record.category; }) {
        if (record.category != HirValueCategory::Value &&
            record.category != HirValueCategory::Place) {
          return id;
        }
      }
      node.edgeBegin = edges.size();
      if (!verify(record)) return id;
      node.edgeEnd = edges.size();
    }
    return zc::none;
  }

  bool typeExists(identity::SemanticTypeId type) const { return detail::typeExists(type, types); }

  bool isReference(identity::SemanticTypeId type) const {
    ZC_IF_SOME(indirection, hirIndirection(types, type)) { return !indirection.isRawPointer; }
    return false;
  }

  bool definition(identity::DefId def) const { return definitions.find(def) != zc::none; }

  bool defines(identity::DefId def, identity::ModuleId module) const {
    ZC_IF_SOME(owner, definitions.find(def)) { return owner == module; }
    return false;
  }

  bool declaration(identity::DefId def, identity::ModuleId module,
                   const HirVisibility& visibility) {
    if (visibility.kind() == HirVisibilityKind::Module && visibility.visibleModule() != module) {
      return false;
    }
    if (!defines(def, module) || declarations.contains(def)) return false;
    declarations.insert(def);
    return true;
  }

  bool erasure(const HirErasureRecord& erasure) const {
    return typeExists(erasure.sourceType) && typeExists(erasure.targetType) &&
           implementations.contains(erasure.impl) && definition(erasure.interface) &&
           (!erasure.concreteDefinition.isValid() || definition(erasure.concreteDefinition));
  }

  bool nativeErasure(const HirErasureRecord& value, identity::SemanticTypeId destination) const {
    if (value.targetType != destination || !erasure(value) ||
        type::semantic::containsOpenType(types, value.sourceType) ||
        type::semantic::containsOpenType(types, destination)) {
      return false;
    }
    const auto source = types.get(value.sourceType);
    const auto target = types.get(destination);
    const auto& data = target.get<type::SemanticTypeLookup>().data();
    return source.get<type::SemanticTypeLookup>().data().is<type::semantic::NominalTypeData>() &&
           data.is<type::semantic::ExistentialTypeData>() &&
           data.get<type::semantic::ExistentialTypeData>().additionalInterfaces.empty() &&
           data.get<type::semantic::ExistentialTypeData>().principal.definition == value.interface;
  }

  bool addParameter(HirNodeId owner, const HirParameter& parameter) {
    if (!typeExists(parameter.type) || parameters.find(parameter.key.bytes()) != zc::none) {
      return false;
    }
    parameters.insert(parameter.key.bytes(), owner);
    return true;
  }

  void edge(HirNodeId target, uint64_t pools = kExpression, HirEdgeType type = HirEdgeType::Any,
            identity::SemanticTypeId exactType = {}) {
    edges.add(HirEdge{target, pools, type, exactType});
  }

  void optionalEdge(const zc::Maybe<HirNodeId>& target, uint64_t pools = kExpression) {
    ZC_IF_SOME(id, target) { edge(id, pools); }
  }

  bool argument(const HirDirectCallArgument& argument) const {
    if (!typeExists(argument.type)) return false;
    if (argument.expression != zc::none) {
      return argument.field == zc::none && argument.local == zc::none &&
             argument.parameter == zc::none && argument.value == zc::none &&
             argument.comparisonOperation == zc::none && !argument.comparisonOperandType.isValid();
    }
    ZC_IF_SOME(field, argument.field) {
      if (!definition(field)) return false;
    }
    ZC_IF_SOME(operation, argument.comparisonOperation) {
      return argument.local != zc::none && argument.field != zc::none &&
             argument.value != zc::none && argument.parameter == zc::none &&
             isScalarComparisonOperation(operation) && isBoolSemanticType(types, argument.type) &&
             typeExists(argument.comparisonOperandType);
    }
    if (argument.comparisonOperandType.isValid()) return false;
    const unsigned carriers = unsigned(argument.local != zc::none) +
                              unsigned(argument.parameter != zc::none) +
                              unsigned(argument.value != zc::none);
    return carriers == 1 && (argument.field == zc::none || argument.value == zc::none);
  }

  struct Visit final {
    HirNodeId node;
    size_t nextEdge;
  };

  static void propagateJump(HirPendingJump& parent, const HirPendingJump& child,
                            bool entersTarget) {
    if (!child.node.isValid() || (entersTarget && child.depth == 0)) return;
    const auto depth = child.depth - unsigned(entersTarget);
    if (!parent.node.isValid() || parent.depth < depth) {
      parent = HirPendingJump{child.node, depth};
    }
  }

  static void propagateUnsafe(HirNodeStructure& parent, const HirNodeStructure& child) {
    if ((parent.pool & (UnsafeBlock | UnsafeStatement)) == 0 &&
        !parent.unacknowledgedUnsafe.isValid()) {
      parent.unacknowledgedUnsafe = child.unacknowledgedUnsafe;
    }
  }

  uint32_t visit(HirNodeId root, zc::Vector<Visit>& stack) {
    auto& start = nodes[root.ordinal()];
    start.owner = root;
    start.active = true;
    stack.add(Visit{root, start.edgeBegin});
    while (!stack.empty()) {
      auto& frame = stack.back();
      auto& current = nodes[frame.node.ordinal()];
      if (frame.nextEdge == current.edgeEnd) {
        current.active = false;
        stack.removeLast();
        continue;
      }
      const auto& edge = edges[frame.nextEdge];
      const auto target = edge.target.ordinal();
      if (target == 0 || target >= nodes.size()) return frame.node.ordinal();
      auto& child = nodes[target];
      if ((child.pool & edge.pools) == 0 || child.active ||
          (child.owner.isValid() && child.owner != root) ||
          (edge.exactType.isValid() && edge.exactType != child.type) ||
          !edgeTypeMatches(edge.type, child.type, types)) {
        return frame.node.ordinal();
      }
      auto scope = current.bindingScope;
      if (edge.bindingScope.isValid()) {
        if (edge.bindingScope.ordinal() >= nodes.size()) return frame.node.ordinal();
        auto& outer = nodes[edge.bindingScope.ordinal()].outerBindingScope;
        if (outer != zc::none && ZC_ASSERT_NONNULL(outer) != scope) return frame.node.ordinal();
        outer = scope;
        scope = edge.bindingScope;
      }
      if (child.owner.isValid()) {
        if (child.bindingScope != scope) return frame.node.ordinal();
        // The child has already been verified. Its deepest unresolved jump
        // must be valid along this path as well, even if the child is shared.
        propagateJump(current.unboundBreak, child.unboundBreak,
                      edge.entersLoop || edge.entersMatch);
        propagateJump(current.unboundContinue, child.unboundContinue, edge.entersLoop);
        propagateUnsafe(current, child);
        ++frame.nextEdge;
        continue;
      }
      child.owner = root;
      child.bindingScope = scope;
      child.active = true;
      stack.add(Visit{edge.target, child.edgeBegin});
    }
    if (start.unboundBreak.node.isValid()) return start.unboundBreak.node.ordinal();
    if (start.unboundContinue.node.isValid()) return start.unboundContinue.node.ordinal();
    return start.unacknowledgedUnsafe.ordinal();
  }

  bool localReference(HirNodeId node, HirLocalId local) const {
    return findLocal(node, local) != zc::none;
  }

  zc::Maybe<const LocalStorage&> findLocal(HirNodeId use, HirLocalId local) const {
    const auto& node = nodes[use.ordinal()];
    if (nodes[node.owner.ordinal()].pool != Function) return zc::none;
    const auto stored = locals.find(localKey(node.owner, local));
    if (stored == zc::none) return zc::none;
    const auto& storage = ZC_ASSERT_NONNULL(stored);
    if (!storage.bindingScope.isValid()) return storage;
    for (auto scope = node.bindingScope; scope.isValid();) {
      if (scope == storage.bindingScope) return storage;
      scope = nodes[scope.ordinal()].outerBindingScope.orDefault(HirNodeId{});
    }
    return zc::none;
  }

  bool addPatternLocals(const HirMatchPattern& pattern, HirNodeId owner, HirNodeId scope) {
    if (pattern.local.isValid()) {
      const auto key = localKey(owner, pattern.local);
      if (locals.find(key) != zc::none) return false;
      locals.insert(key, LocalStorage{pattern.type, pattern.mutableBinding, scope});
    }
    for (const auto& nested : pattern.children) {
      if (!addPatternLocals(nested, owner, scope)) return false;
    }
    return true;
  }

  bool parameterReference(HirNodeId node, const identity::CallableParameterKey& parameter) const {
    ZC_IF_SOME(owner, parameters.find(parameter.bytes())) {
      return owner == nodes[node.ordinal()].owner;
    }
    return false;
  }

  identity::SemanticTypeId parameterType(HirNodeId node,
                                         const identity::CallableParameterKey& parameter) const {
    if (!parameterReference(node, parameter)) return {};
    const auto& function = ZC_ASSERT_NONNULL(table.functions(nodes[node.ordinal()].owner));
    ZC_IF_SOME(receiver, function.receiver) {
      if (receiver.key == parameter) return receiver.type;
    }
    for (const auto& value : function.parameters) {
      if (value.key == parameter) return value.type;
    }
    return {};
  }

  bool crossesRawPointer(HirNodeId place) const {
    while (true) {
      ZC_IF_SOME(deref, table.dereferences(place)) {
        if (deref.isRawPointer) return true;
        place = deref.operand;
        continue;
      }
      ZC_IF_SOME(field, table.fieldProjections(place)) {
        place = field.object;
        continue;
      }
      ZC_IF_SOME(index, table.indexProjections(place)) {
        place = index.object;
        continue;
      }
      ZC_IF_SOME(field, table.tupleProjections(place)) {
        place = field.object;
        continue;
      }
      return false;
    }
  }

  bool borrowablePlace(HirNodeId place, bool writing,
                       const checker::CheckerIdentityAuthority& identities) const {
    const auto hasLocal = [&](HirLocalId id, identity::SemanticTypeId type) {
      ZC_IF_SOME(local, findLocal(place, id)) {
        return local.type == type && (!writing || local.mutableBinding);
      }
      return false;
    };
    while (true) {
      ZC_IF_SOME(local, table.localReferences(place)) {
        return local.category == HirValueCategory::Place && hasLocal(local.local, local.type);
      }
      ZC_IF_SOME(parameter, table.parameterReferences(place)) {
        return !writing && parameter.category == HirValueCategory::Place &&
               parameterType(place, parameter.parameter) == parameter.type;
      }
      ZC_IF_SOME(reference, table.globalReferences(place)) {
        return !writing && reference.category == HirValueCategory::Place &&
               reference.type.isValid();
      }
      ZC_IF_SOME(deref, table.dereferences(place)) {
        return !crossesRawPointer(place) &&
               (!writing || ZC_ASSERT_NONNULL(hirIndirection(types, deref.sourceType)).mutability ==
                                type::semantic::Mutability::Mutable);
      }
      ZC_IF_SOME(field, table.localFieldProjections(place)) {
        return field.category == HirValueCategory::Place &&
               hasLocal(field.local, field.receiverType) &&
               fieldOf(identities, types, field.receiverType, field.field) &&
               (!writing || mutableField(identities, field.field));
      }
      ZC_IF_SOME(field, table.parameterFieldProjections(place)) {
        if (field.category != HirValueCategory::Place || field.fieldIndex != 0 ||
            !fieldOf(identities, types, field.receiverType, field.field))
          return false;
        const auto source = parameterType(place, field.parameter);
        if (source == field.receiverType) return !writing;
        ZC_IF_SOME(reference, hirIndirection(types, source)) {
          return !reference.isRawPointer && reference.pointee == field.receiverType &&
                 (!writing || (reference.mutability == type::semantic::Mutability::Mutable &&
                               mutableField(identities, field.field)));
        }
        return false;
      }
      ZC_IF_SOME(index, table.localIndexProjections(place)) {
        return hasLocal(index.local, index.arrayType);
      }
      ZC_IF_SOME(field, table.fieldProjections(place)) {
        if (writing && !mutableField(identities, field.field)) return false;
        place = field.object;
        continue;
      }
      ZC_IF_SOME(index, table.indexProjections(place)) {
        place = index.object;
        continue;
      }
      ZC_IF_SOME(field, table.tupleProjections(place)) {
        place = field.object;
        continue;
      }
      return false;
    }
  }

  zc::Maybe<uint32_t> verifyClosureEnvironmentUses() const {
    if (table.closureEnvironments().size() == 0) return zc::none;
    zc::HashSet<uint32_t> references;
    for (const auto& reference : table.localReferences()) {
      ZC_IF_SOME(local, findLocal(reference.node, reference.local)) {
        if (table.closureEnvironments(local.initializer) != zc::none)
          references.insert(reference.node.ordinal());
      }
    }
    for (uint32_t ordinal = 1; ordinal < nodes.size(); ++ordinal) {
      const auto& node = nodes[ordinal];
      for (size_t index = node.edgeBegin; index < node.edgeEnd; ++index) {
        const auto target = edges[index].target.ordinal();
        if (target >= nodes.size()) return ordinal;
        const bool useAsEnvironment = node.pool == ClosureCall && index == node.edgeBegin;
        if (references.contains(target) && !useAsEnvironment) return ordinal;
        if (nodes[target].pool == ClosureEnvironment && !useAsEnvironment && node.pool != Local) {
          return ordinal;
        }
      }
    }
    return zc::none;
  }
};

bool verifyRuntimeInitializerRecord(const HirRuntimeInitializerExpression& node,
                                    const HirStructure& structure, const HirNodeTable& table,
                                    const zc::HashMap<identity::DefId, size_t>& declarationIndex,
                                    identity::ModuleId module,
                                    const checker::CheckerIdentityAuthority& identities);

}  // namespace zomlang::compiler::hir::detail
