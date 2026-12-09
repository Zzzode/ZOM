// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-verify.h"

#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::hir::detail {
namespace {

uint64_t localKey(HirNodeId owner, HirLocalId local) {
  return (uint64_t{owner.ordinal()} << 32) | local.ordinal();
}

}  // namespace

HirStructure::HirStructure(const type::SemanticTypeStore& types, const HirNodeTable& table,
                           const ir::SourceFileTable& sources,
                           const checker::CheckerIdentityAuthority& identities)
    : types(types),
      table(table),
      sources(sources),
      nodes(zc::heapArray<HirNodeStructure>(table.size() + 1)) {
  for (const auto& visible : identities.modules()) {
    const auto& inventory = visible.definitions();
    for (const auto& def : inventory.identities().definitions()) {
      definitions.upsert(def.handle(), visible.module());
    }
    for (const auto& def : inventory.closureDefinitions()) {
      definitions.upsert(def.definition, visible.module());
    }
    for (const auto& impl : inventory.implAuthorities()) {
      implementations.findOrCreate(impl.implementation, [&] { return impl.implementation; });
    }
  }
}

bool HirStructure::definition(identity::DefId def) const {
  return definitions.find(def) != zc::none;
}

bool HirStructure::defines(identity::DefId def, identity::ModuleId module) const {
  ZC_IF_SOME(owner, definitions.find(def)) { return owner == module; }
  return false;
}

bool HirStructure::declaration(identity::DefId def, identity::ModuleId module,
                               const HirVisibility& visibility) {
  if (visibility.kind() == HirVisibilityKind::Module && visibility.visibleModule() != module) {
    return false;
  }
  if (!defines(def, module) || declarations.contains(def)) return false;
  declarations.insert(def);
  return true;
}

bool HirStructure::erasure(const HirErasureRecord& erasure) const {
  return typeExists(erasure.sourceType) && typeExists(erasure.targetType) &&
         implementations.contains(erasure.impl) && definition(erasure.interface) &&
         (!erasure.concreteDefinition.isValid() || definition(erasure.concreteDefinition));
}

bool HirStructure::nativeErasure(const HirErasureRecord& value,
                                 identity::SemanticTypeId destination) const {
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

bool HirStructure::addParameter(HirNodeId owner, const HirParameter& parameter) {
  if (!typeExists(parameter.type) || parameters.find(parameter.key.bytes()) != zc::none) {
    return false;
  }
  parameters.insert(parameter.key.bytes(), owner);
  return true;
}

void HirStructure::optionalEdge(const zc::Maybe<HirNodeId>& target, uint64_t pools) {
  ZC_IF_SOME(id, target) { edge(id, pools); }
}

bool HirStructure::validArgument(const HirDirectCallArgument& argument, bool indirect) const {
  if (!typeExists(argument.type)) return false;
  if (argument.expression != zc::none) {
    return !indirect && argument.field == zc::none && argument.local == zc::none &&
           argument.parameter == zc::none && argument.value == zc::none &&
           argument.comparisonOperation == zc::none && !argument.comparisonOperandType.isValid();
  }
  ZC_IF_SOME(field, argument.field) {
    if (!definition(field)) return false;
  }
  ZC_IF_SOME(operation, argument.comparisonOperation) {
    return argument.local != zc::none && argument.field != zc::none && argument.value != zc::none &&
           argument.parameter == zc::none && isScalarComparisonOperation(operation) &&
           isBoolSemanticType(types, argument.type) && typeExists(argument.comparisonOperandType);
  }
  if (argument.comparisonOperandType.isValid()) return false;
  if (indirect && argument.value != zc::none && argument.parameter != zc::none) {
    return argument.local == zc::none && argument.field == zc::none;
  }
  const unsigned carriers = unsigned(argument.local != zc::none) +
                            unsigned(argument.parameter != zc::none) +
                            unsigned(argument.value != zc::none);
  return carriers == 1 && (argument.field == zc::none || argument.value == zc::none);
}

bool HirStructure::edgeTypeMatches(HirEdgeType expected, identity::SemanticTypeId actual) const {
  switch (expected) {
    case HirEdgeType::Any:
      return true;
    case HirEdgeType::Bool:
      return isBoolSemanticType(types, actual);
    case HirEdgeType::I64:
      return isI64SemanticType(types, actual);
    case HirEdgeType::IntegerIndex: {
      auto lookup = types.get(actual);
      if (!lookup.is<type::SemanticTypeLookup>()) return false;
      const auto& data = lookup.get<type::SemanticTypeLookup>().data();
      if (!data.is<type::semantic::PrimitiveTypeData>()) return false;
      const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
      return kind >= type::semantic::PrimitiveKind::I8 &&
             kind <= type::semantic::PrimitiveKind::Usize;
    }
    case HirEdgeType::TaskHandle: {
      // The core intrinsic also admits a raw ABI handle.
      auto type = types.get(actual);
      return type.is<type::SemanticTypeLookup>() &&
             (type.get<type::SemanticTypeLookup>().data().is<type::semantic::NominalTypeData>() ||
              isI64SemanticType(types, actual));
    }
  }
  ZC_UNREACHABLE
}

uint32_t HirStructure::visit(HirNodeId root, zc::Vector<Visit>& stack) {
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
    const auto& edge = edges[frame.nextEdge++];
    const auto target = edge.target.ordinal();
    if (target == 0 || target >= nodes.size()) return frame.node.ordinal();
    auto& child = nodes[target];
    if ((child.pool & edge.pools) == 0 || child.active ||
        (child.owner.isValid() && child.owner != root) ||
        (edge.exactType.isValid() && edge.exactType != child.type) ||
        !edgeTypeMatches(edge.type, child.type)) {
      return frame.node.ordinal();
    }
    if (child.owner.isValid()) continue;
    child.owner = root;
    child.active = true;
    stack.add(Visit{edge.target, child.edgeBegin});
  }
  return 0;
}

bool HirStructure::localReference(HirNodeId node, HirLocalId local) const {
  const auto owner = nodes[node.ordinal()].owner;
  return nodes[owner.ordinal()].pool == Function && locals.find(localKey(owner, local)) != zc::none;
}

bool HirStructure::parameterReference(HirNodeId node,
                                      const identity::CallableParameterKey& parameter) const {
  ZC_IF_SOME(owner, parameters.find(parameter.bytes())) {
    return owner == nodes[node.ordinal()].owner;
  }
  return false;
}

bool HirStructure::expressionEdge(HirNodeId owner, HirNodeId value, identity::SemanticTypeId type) {
  if (table.dynUpcasts(value) != zc::none) {
    edge(value, DynUpcast, HirEdgeType::Any, type);
    return value.ordinal() > owner.ordinal();
  }
  edge(value);
  return true;
}

zc::Maybe<uint32_t> HirStructure::registerRoots(identity::ModuleId module) {
  ZC_IF_SOME(invalid, registerPool(table.declarations(), Value, [&](const auto& node) {
               edge(node.pattern, Pattern);
               edge(node.initializer);
               return typeExists(node.declaredType) &&
                      declaration(node.definition, module, node.visibility);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.functions(), Function, [&](const auto& node) {
               auto& entry = nodes[node.node.ordinal()];
               entry.function = node.definition;
               edge(node.body, Block);
               optionalEdge(node.unsafeBlock, UnsafeBlock);
               optionalEdge(node.writeUnsafeBlock, UnsafeBlock);
               for (const auto& parameter : node.parameters) {
                 if (!sources.contains(parameter.sourceSpan) || !addParameter(node.node, parameter))
                   return false;
               }
               ZC_IF_SOME(receiver, node.receiver) {
                 if (!sources.contains(receiver.sourceSpan) || !addParameter(node.node, receiver))
                   return false;
                 entry.receiverType = receiver.type;
               }
               ZC_IF_SOME(erasure, node.returnErasure) {
                 if (!nativeErasure(erasure, node.resultType)) return false;
               }
               ZC_IF_SOME(tag, node.errorUnwrapTagType) {
                 if (!isI32SemanticType(types, tag)) return false;
               }
               ZC_IF_SOME(boolean, node.errorUnwrapBoolType) {
                 if (!isBoolSemanticType(types, boolean)) return false;
               }
               return node.returnsErrorUnwrapCall == (node.errorUnwrapTagType != zc::none) &&
                      node.returnsErrorUnwrapCall == (node.errorUnwrapBoolType != zc::none) &&
                      declaration(node.definition, module, node.visibility);
             })) {
    return invalid;
  }
  return zc::none;
}

zc::Maybe<uint32_t> HirStructure::verifyGraph() {
  zc::Vector<Visit> stack;
  for (const auto& declaration : table.declarations()) {
    const auto invalid = visit(declaration.node, stack);
    if (invalid != 0) return invalid;
  }
  for (const auto& function : table.functions()) {
    const auto invalid = visit(function.node, stack);
    if (invalid != 0) return invalid;
  }
  for (size_t id = 1; id < nodes.size(); ++id) {
    const auto& node = nodes[id];
    const auto ordinal = static_cast<uint32_t>(id);
    if (node.pool != 0 && !node.owner.isValid()) return ordinal;
    if (node.pool == 0 && table.entry(hirId(ordinal)) != zc::none) return ordinal;
  }
  for (const auto& scope : table.scopeExpressions()) {
    if (nodes[scope.value.ordinal()].type != scope.type) return scope.node.ordinal();
  }
  for (const auto& returned : table.returns()) {
    const auto owner = table.functions(nodes[returned.node.ordinal()].owner);
    if (owner == zc::none) return returned.node.ordinal();
    ZC_IF_SOME(erasure, ZC_ASSERT_NONNULL(owner).returnErasure) {
      const auto& operand = nodes[returned.value.ordinal()];
      if (returned.resultType != erasure.targetType || operand.type != erasure.sourceType ||
          returned.value.ordinal() <= returned.node.ordinal() ||
          (operand.pool & (LocalReference | ParameterReference | Aggregate)) == 0) {
        return returned.node.ordinal();
      }
    }
  }

  // A local ordinal and a parameter key identify storage within the enclosing
  // function. Check them after the graph walk establishes each node's owner.
  for (const auto& local : table.locals()) {
    const auto owner = nodes[local.node.ordinal()].owner;
    const auto key = localKey(owner, local.local);
    if (nodes[owner.ordinal()].pool != Function || locals.find(key) != zc::none) {
      return local.node.ordinal();
    }
    locals.insert(key, local.type);
  }
  const auto verifyIndex = [&](HirNodeId node, HirLocalId local, identity::SemanticTypeId element,
                               zc::Maybe<identity::SemanticTypeId> expectedArrayType) {
    const auto owner = nodes[node.ordinal()].owner;
    auto actual = locals.find(localKey(owner, local));
    if (actual == zc::none || (expectedArrayType != zc::none &&
                               ZC_ASSERT_NONNULL(actual) != ZC_ASSERT_NONNULL(expectedArrayType))) {
      return false;
    }
    auto lookup = types.get(ZC_ASSERT_NONNULL(actual));
    if (!lookup.is<type::SemanticTypeLookup>()) return false;
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    return data.is<type::semantic::FixedArrayTypeData>() &&
           data.get<type::semantic::FixedArrayTypeData>().element == element;
  };
  for (const auto& projection : table.localIndexProjections()) {
    if (!verifyIndex(projection.node, projection.local, projection.type, projection.arrayType)) {
      return projection.node.ordinal();
    }
  }
  for (const auto& write : table.localWrites()) {
    if (write.index.isValid() && (!verifyIndex(write.node, write.local, write.type, zc::none) ||
                                  nodes[write.value.ordinal()].type != write.type)) {
      return write.node.ordinal();
    }
    if (write.erasure != zc::none) {
      const auto owner = nodes[write.node.ordinal()].owner;
      const auto local = locals.find(localKey(owner, write.local));
      if (local == zc::none || ZC_ASSERT_NONNULL(local) != write.type) {
        return write.node.ordinal();
      }
    }
  }
  auto localUse = [&](const auto& records) -> zc::Maybe<uint32_t> {
    for (const auto& record : records) {
      if (!localReference(record.node, record.local)) return record.node.ordinal();
    }
    return zc::none;
  };
  auto parameterUse = [&](const auto& records) -> zc::Maybe<uint32_t> {
    for (const auto& record : records) {
      if (!parameterReference(record.node, record.parameter)) return record.node.ordinal();
    }
    return zc::none;
  };
  ZC_IF_SOME(invalid, localUse(table.localWrites())) { return invalid; }
  ZC_IF_SOME(invalid, localUse(table.localReferences())) { return invalid; }
  ZC_IF_SOME(invalid, localUse(table.localFieldProjections())) { return invalid; }
  ZC_IF_SOME(invalid, localUse(table.localBorrows())) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(table.parameterReferences())) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(table.parameterFieldProjections())) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(table.parameterFieldWrites())) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(table.rawPointerWrites())) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(table.parameterReborrows())) { return invalid; }
  for (const auto& record : table.parameterReborrows()) {
    ZC_IF_SOME(alias, record.sourceAlias) {
      if (!localReference(record.node, alias)) return record.node.ordinal();
    }
  }
  for (const auto& call : table.receiverCalls()) {
    if (call.receiver.isValid()) continue;
    // A shared self-call forwards the enclosing function's receiver parameter.
    const auto owner = nodes[call.node.ordinal()].owner;
    const auto receiverType = nodes[owner.ordinal()].receiverType;
    if (receiverType != call.receiverSourceType || receiverType != call.receiverType ||
        call.receiverMode != checker::checked::ReceiverMode::Shared ||
        call.receiverAdjustments.size() != 1 ||
        call.receiverAdjustments[0] != checker::checked::ReceiverAdjustmentStep::ReborrowShared ||
        !call.arguments.empty() || call.interface != zc::none) {
      return call.node.ordinal();
    }
  }
  auto callUses = [&](const auto& records) -> zc::Maybe<uint32_t> {
    for (const auto& record : records) {
      for (const auto& argument : record.arguments) {
        ZC_IF_SOME(local, argument.local) {
          if (!localReference(record.node, local)) return record.node.ordinal();
        }
        ZC_IF_SOME(parameter, argument.parameter) {
          if (argument.value == zc::none) {
            if (!parameterReference(record.node, parameter)) return record.node.ordinal();
            continue;
          }
          // An indirect-call literal can name its callee's declared parameter.
          const auto owner = parameters.find(parameter.bytes());
          if (owner == zc::none ||
              nodes[ZC_ASSERT_NONNULL(owner).ordinal()].function != record.callee) {
            return record.node.ordinal();
          }
        }
      }
    }
    return zc::none;
  };
  ZC_IF_SOME(invalid, callUses(table.calls())) { return invalid; }
  ZC_IF_SOME(invalid, callUses(table.indirectCalls())) { return invalid; }
  return callUses(table.receiverCalls());
}

}  // namespace zomlang::compiler::hir::detail
