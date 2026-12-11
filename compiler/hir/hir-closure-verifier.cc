// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/basic/sort.h"
#include "compiler/hir/hir-graph.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-node-table.h"
#include "compiler/identity/key/definition-key.h"
#include "zc/core/map.h"

namespace zomlang::compiler::hir::detail {
namespace {

using checker::checked::CaptureMode;
using type::semantic::Mutability;
using type::semantic::ReferenceTypeData;
using type::semantic::TupleTypeData;

zc::Maybe<const identity::SourceSpan&> declarationSource(
    const binder::BindingTarget& target, const binder::ImmutableDefinitionInventory& inventory) {
  const auto& binding = target.value();
  if (binding.is<binder::OwnerLocalBindingTarget>()) {
    const auto id = binding.get<binder::OwnerLocalBindingTarget>().binding;
    for (const auto& local : inventory.ownerLocalBindings()) {
      if (local.binding == id) return local.source;
    }
  } else if (binding.is<binder::CallableParameterBindingTarget>()) {
    const auto id = binding.get<binder::CallableParameterBindingTarget>().parameter;
    for (const auto& parameter : inventory.callableParameters()) {
      if (parameter.parameter == id) return parameter.source;
    }
  }
  return zc::none;
}

bool fieldMatches(const type::SemanticTypeStore& types, identity::SemanticTypeId field,
                  const checker::checked::CheckedCaptureFact& capture) {
  switch (capture.mode) {
    case CaptureMode::Copy:
    case CaptureMode::Move:
      return field == capture.capturedType;
    case CaptureMode::SharedReference:
    case CaptureMode::MutableReference:
      ZC_IF_SOME(reference, hirType<ReferenceTypeData>(types, field)) {
        const auto required =
            capture.mode == CaptureMode::SharedReference ? Mutability::Const : Mutability::Mutable;
        return reference.referent == capture.capturedType && reference.mutability == required;
      }
      break;
  }
  return false;
}

}  // namespace

zc::Maybe<zc::Vector<size_t>> closureCaptureOrder(
    const checker::checked::CaptureFactMap& captures,
    const binder::ImmutableDefinitionInventory& inventory,
    const binder::AnonymousOwnerLocalKey& closure) {
  struct RankedCapture final {
    size_t index;
    uint64_t start;
    uint64_t end;
  };

  // The terminal declarations' source order is their syntax-path preorder.
  // Named parameters and owner-local declarations share this ordering.
  const auto entries = captures.entries();
  zc::Vector<RankedCapture> ranked;
  for (size_t index = 0; index < entries.size(); ++index) {
    const auto& fact = entries[index].value;
    if (fact.closure != closure) continue;
    const auto source = declarationSource(fact.target, inventory);
    if (source == zc::none) return zc::none;
    ranked.add(RankedCapture{index, ZC_ASSERT_NONNULL(source).byteStart(),
                             ZC_ASSERT_NONNULL(source).byteEnd()});
  }
  basic::stableSort(ranked.asPtr(), [](const auto& left, const auto& right) {
    if (left.start != right.start) return left.start < right.start;
    return left.end < right.end;
  });
  zc::Vector<size_t> order(ranked.size());
  for (const auto& position : ranked) order.add(position.index);
  return order;
}

zc::HashSet<uint32_t> moveCaptureBindingSlots(const checker::checked::CaptureFactMap& captures,
                                              identity::ModuleId module) {
  zc::HashSet<uint32_t> slots;
  for (const auto& entry : captures.entries()) {
    const auto& capture = entry.value;
    const auto& target = capture.target.value();
    if (capture.mode != CaptureMode::Move || !target.is<binder::OwnerLocalBindingTarget>())
      continue;
    const auto binding = target.get<binder::OwnerLocalBindingTarget>().binding;
    if (binding.belongsTo(module)) {
      const auto slot = binding.index();
      slots.findOrCreate(slot, [&] { return slot; });
    }
  }
  return slots;
}

zc::Maybe<uint32_t> verifyHirMoveCaptureLocals(
    const HirNodeBuilder& builder, const checker::checked::CaptureFactMap& captures,
    const binder::ImmutableDefinitionInventory& inventory, const ast::Tree& tree) {
  const auto moved = moveCaptureBindingSlots(captures, inventory.module());
  for (const auto& local : builder.table.locals()) {
    bool expected = false;
    if (moved.size() != 0) {
      const auto source = builder.sourceNodes[local.node.ordinal() - 1];
      ZC_IF_SOME(binding, ownerLocalBindingForPattern(inventory, source, tree)) {
        expected = binding.belongsTo(inventory.module()) && moved.contains(binding.index());
      }
    }
    if (local.moveCaptured != expected) return local.node.ordinal();
  }
  return zc::none;
}

zc::Maybe<uint32_t> verifyHirClosureAuthority(
    const HirNodeTable& table, const checker::checked::VerifiedCheckedFacts& checked,
    const binder::ImmutableDefinitionInventory& inventory,
    zc::ArrayPtr<const checker::signature::SemanticSignature> signatures,
    const type::SemanticTypeStore& types) {
  zc::HashMap<identity::DefId, const HirFunctionDeclaration&> functions;
  zc::HashMap<identity::DefId, const checker::signature::CallableSignature&> callables;
  for (const auto& function : table.functions()) {
    if (inventory.closureDefinition(function.definition) != zc::none) {
      functions.insert(function.definition, function);
    } else if (function.ownedClosureEnvironment != zc::none) {
      return function.node.ordinal();
    }
  }
  if (functions.size() == 0 && table.closureEnvironments().size() == 0 &&
      table.closureCalls().size() == 0)
    return zc::none;
  for (const auto& signature : signatures) {
    const auto& payload = signature.payload.variant();
    if (signature.definitionKind == identity::DefinitionKind::Closure &&
        payload.is<checker::signature::CallableSignature>()) {
      callables.insert(signature.definition, payload.get<checker::signature::CallableSignature>());
    }
  }

  for (const auto& address : table.functionAddresses()) {
    ZC_IF_SOME(closure, inventory.closureDefinition(address.function)) {
      const auto function = functions.find(address.function);
      const auto order = closureCaptureOrder(checked.captures(), inventory, closure.closureKey);
      if (function == zc::none || ZC_ASSERT_NONNULL(function).ownedClosureEnvironment != zc::none ||
          order == zc::none || !ZC_ASSERT_NONNULL(order).empty()) {
        return address.node.ordinal();
      }
    }
  }
  for (const auto& environment : table.closureEnvironments()) {
    const auto rejected = environment.node.ordinal();
    const auto closure = inventory.closureDefinition(environment.closure);
    const auto function = functions.find(environment.closure);
    const auto callable = callables.find(environment.closure);
    const auto tuple = hirType<TupleTypeData>(types, environment.type);
    if (closure == zc::none || function == zc::none || callable == zc::none || tuple == zc::none)
      return rejected;
    const auto& body = ZC_ASSERT_NONNULL(function);
    const auto& declared = ZC_ASSERT_NONNULL(callable);
    const auto& elements = ZC_ASSERT_NONNULL(tuple).elements;
    if (body.parameters.size() != declared.parameters.size() + 1 ||
        body.resultType != declared.success || body.receiver != zc::none) {
      return rejected;
    }
    const auto parameterRecord = identity::CallableParameterIdentityRecord::from(
        ZC_ASSERT_NONNULL(closure).key.clone(),
        identity::CallableParameterPosition::ordinary(declared.parameters.size()));
    if (body.parameters[0].key != identity::CallableParameterKey::compute(parameterRecord))
      return rejected;
    const auto pointer = hirType<ReferenceTypeData>(types, body.parameters[0].type);
    if (pointer == zc::none || ZC_ASSERT_NONNULL(pointer).referent != environment.type ||
        ZC_ASSERT_NONNULL(pointer).mutability != Mutability::Mutable) {
      return rejected;
    }
    for (size_t index = 0; index < declared.parameters.size(); ++index) {
      if (body.parameters[index + 1].key != declared.parameters[index].parameter ||
          body.parameters[index + 1].type != declared.parameters[index].type) {
        return rejected;
      }
    }
    const auto order =
        closureCaptureOrder(checked.captures(), inventory, ZC_ASSERT_NONNULL(closure).closureKey);
    if (order == zc::none || environment.captures.empty() ||
        environment.captures.size() != ZC_ASSERT_NONNULL(order).size() ||
        elements.size() != environment.captures.size()) {
      return rejected;
    }
    bool consumes = false;
    for (size_t index = 0; index < environment.captures.size(); ++index) {
      const auto factIndex = ZC_ASSERT_NONNULL(order)[index];
      const auto& fact = checked.captures().entries()[factIndex].value;
      const auto& capture = environment.captures[index];
      if (capture.type != fact.capturedType || capture.mode != fact.mode ||
          capture.fieldType != elements[index] || !fieldMatches(types, capture.fieldType, fact)) {
        return rejected;
      }
      consumes = consumes || capture.mode == CaptureMode::Move;
    }
    if (consumes ? body.ownedClosureEnvironment != environment.type
                 : body.ownedClosureEnvironment != zc::none) {
      return rejected;
    }
  }
  for (const auto& call : table.closureCalls()) {
    const auto rejected = call.node.ordinal();
    const auto function = functions.find(call.closure);
    if (function == zc::none) return rejected;
    const auto& callee = ZC_ASSERT_NONNULL(function);
    if (callee.parameters.size() != call.arguments.size() + 1 ||
        callee.parameters[0].type != call.environmentPointerType ||
        callee.resultType != call.resultType ||
        (call.consumesEnvironment ? callee.ownedClosureEnvironment != call.environmentType
                                  : callee.ownedClosureEnvironment != zc::none)) {
      return rejected;
    }
    for (size_t index = 0; index < call.arguments.size(); ++index) {
      if (callee.parameters[index + 1].type != call.arguments[index].type) return rejected;
    }
  }
  return zc::none;
}

}  // namespace zomlang::compiler::hir::detail
