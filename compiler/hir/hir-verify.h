// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-node-table.h"
#include "zc/core/map.h"

namespace zomlang::compiler::hir::detail {

inline constexpr uint64_t poolBit(HirNodeKind kind) {
  return uint64_t{1} << static_cast<uint8_t>(kind);
}

enum HirPool : uint64_t {
  Value = poolBit(HirNodeKind::ValueDeclaration),
  Function = poolBit(HirNodeKind::Function),
  Block = poolBit(HirNodeKind::Block),
  Return = poolBit(HirNodeKind::Return),
  Pattern = poolBit(HirNodeKind::BindingPattern),
  Literal = poolBit(HirNodeKind::ScalarLiteral),
  Aggregate = poolBit(HirNodeKind::Aggregate),
  Local = poolBit(HirNodeKind::LocalBinding),
  LocalWrite = poolBit(HirNodeKind::LocalWrite),
  LocalReference = poolBit(HirNodeKind::LocalReference),
  LocalField = poolBit(HirNodeKind::LocalFieldProjection),
  ParameterField = poolBit(HirNodeKind::ParameterFieldProjection),
  ParameterWrite = poolBit(HirNodeKind::ParameterFieldWrite),
  RawPointerWrite = poolBit(HirNodeKind::RawPointerWrite),
  ParameterReference = poolBit(HirNodeKind::ParameterReference),
  ParameterReborrow = poolBit(HirNodeKind::ParameterReborrow),
  LocalBorrow = poolBit(HirNodeKind::LocalBorrow),
  Call = poolBit(HirNodeKind::DirectCall),
  ClosureAddress = poolBit(HirNodeKind::ClosureAddress),
  IndirectCall = poolBit(HirNodeKind::IndirectCall),
  ReceiverCall = poolBit(HirNodeKind::ReceiverCall),
  TaskSpawn = poolBit(HirNodeKind::TaskSpawn),
  TaskJoin = poolBit(HirNodeKind::TaskJoin),
  UnsafeBlock = poolBit(HirNodeKind::UnsafeBlock),
  Binary = poolBit(HirNodeKind::PrimitiveBinary),
  Conditional = poolBit(HirNodeKind::Conditional),
  Loop = poolBit(HirNodeKind::Loop),
  ConditionalWrite = poolBit(HirNodeKind::ConditionalLocalWrite),
  ScopeExpression = poolBit(HirNodeKind::ScopeExpression),
  ScopeStatement = poolBit(HirNodeKind::ScopeStatement),
  LocalIndex = poolBit(HirNodeKind::LocalIndexProjection),
  DynUpcast = poolBit(HirNodeKind::DynUpcastExpression),
};

constexpr uint64_t kExpression = Literal | Aggregate | LocalReference | LocalField |
                                 ParameterField | ParameterReference | ParameterReborrow |
                                 LocalBorrow | Call | ClosureAddress | IndirectCall | ReceiverCall |
                                 TaskSpawn | TaskJoin | UnsafeBlock | Binary | Conditional |
                                 ScopeExpression | LocalIndex | DynUpcast;
constexpr uint64_t kStatement = Block | Return | Local | LocalWrite | ParameterWrite |
                                RawPointerWrite | Call | IndirectCall | ReceiverCall | UnsafeBlock |
                                Loop | ConditionalWrite | ScopeStatement;

enum class HirEdgeType : uint8_t { Any, Bool, I64, IntegerIndex, TaskHandle };

struct HirEdge final {
  HirNodeId target;
  uint64_t pools;
  HirEdgeType type;
  identity::SemanticTypeId exactType{};
};

struct HirNodeStructure final {
  uint64_t pool = 0;
  identity::SemanticTypeId type;
  identity::DefId function;
  identity::SemanticTypeId receiverType;
  size_t edgeBegin = 0;
  size_t edgeEnd = 0;
  HirNodeId owner;
  bool active = false;
};

/// A temporary edge table over the indexed HIR. The verifier visits it once
/// from declaration roots, independently of payload positions and node order.
struct HirStructure final {
  HirStructure(const type::SemanticTypeStore& types, const HirNodeTable& table,
               const ir::SourceFileTable& sources,
               const checker::CheckerIdentityAuthority& identities);

  zc::Maybe<uint32_t> registerRoots(identity::ModuleId module);

  template <typename Record, typename Verify>
  zc::Maybe<uint32_t> registerPool(zc::ArrayPtr<const Record> records, HirPool kind,
                                   Verify&& verify) {
    return pool(records, kind, [&](const auto& record) {
      if (!sources.contains(record.sourceSpan)) { return false; }
      if constexpr (requires { record.valueSpan; }) {
        if (!sources.contains(record.valueSpan)) { return false; }
      }
      if constexpr (requires { record.initializerSpan; }) {
        ZC_IF_SOME(span, record.initializerSpan) {
          if (!sources.contains(span)) { return false; }
        }
      }
      if constexpr (requires { record.breakSpan; }) {
        ZC_IF_SOME(span, record.breakSpan) {
          if (!sources.contains(span)) { return false; }
        }
        ZC_IF_SOME(span, record.continueSpan) {
          if (!sources.contains(span)) { return false; }
        }
      }
      return verify(record);
    });
  }

  template <typename Record>
  bool verifyArgs(const Record& record, bool indirect = false) {
    uint32_t previous = record.node.ordinal();
    if constexpr (requires { record.receiver; }) {
      if (record.receiver.isValid()) previous = record.receiver.ordinal();
    }
    for (const auto& argument : record.arguments) {
      if (!sources.contains(argument.sourceSpan) || !validArgument(argument, indirect)) {
        return false;
      }
      ZC_IF_SOME(expression, argument.expression) {
        if (expression.ordinal() <= previous) return false;
        previous = expression.ordinal();
        edge(expression, kExpression, HirEdgeType::Any, argument.type);
      }
    }
    return true;
  }

  void statementEdges(zc::ArrayPtr<const HirNodeId> statements) {
    for (auto statement : statements) edge(statement, kStatement);
  }

  bool expressionEdge(HirNodeId owner, HirNodeId value, identity::SemanticTypeId type);

  bool typeExists(identity::SemanticTypeId type) const { return detail::typeExists(type, types); }

  bool definition(identity::DefId def) const;
  bool defines(identity::DefId def, identity::ModuleId module) const;
  bool erasure(const HirErasureRecord& erasure) const;
  bool nativeErasure(const HirErasureRecord& value, identity::SemanticTypeId destination) const;

  void edge(HirNodeId target, uint64_t pools = kExpression, HirEdgeType type = HirEdgeType::Any,
            identity::SemanticTypeId exactType = {}) {
    edges.add(HirEdge{target, pools, type, exactType});
  }

  zc::Maybe<uint32_t> verifyGraph();

private:
  const type::SemanticTypeStore& types;
  const HirNodeTable& table;
  const ir::SourceFileTable& sources;
  zc::Array<HirNodeStructure> nodes;
  zc::Vector<HirEdge> edges;

  zc::HashMap<identity::DefId, identity::ModuleId> definitions;
  zc::HashSet<identity::ImplId> implementations;
  zc::HashSet<identity::DefId> declarations;
  zc::HashMap<zc::ArrayPtr<const uint8_t>, HirNodeId> parameters;
  zc::HashMap<uint64_t, identity::SemanticTypeId> locals;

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

  bool declaration(identity::DefId def, identity::ModuleId module, const HirVisibility& visibility);
  bool addParameter(HirNodeId owner, const HirParameter& parameter);
  void optionalEdge(const zc::Maybe<HirNodeId>& target, uint64_t pools = kExpression);
  bool validArgument(const HirDirectCallArgument& argument, bool indirect) const;

  struct Visit final {
    HirNodeId node;
    size_t nextEdge;
  };

  bool edgeTypeMatches(HirEdgeType expected, identity::SemanticTypeId actual) const;
  uint32_t visit(HirNodeId root, zc::Vector<Visit>& stack);
  bool localReference(HirNodeId node, HirLocalId local) const;
  bool parameterReference(HirNodeId node, const identity::CallableParameterKey& parameter) const;
};

}  // namespace zomlang::compiler::hir::detail
