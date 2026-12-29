// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/ast/tree.h"
#include "compiler/hir/build/hir-pending.h"
#include "compiler/hir/hir-node-table.h"

namespace zomlang::compiler::hir {
namespace detail {

/// \brief Per-function append-only HIR construction context (RFC 0048).
///
/// Each destination-driven lowering arm reserves its node ID, then recursively
/// lowers its operands. Payloads may be filled in any order.
class HirFnCtx final {
public:
  explicit HirFnCtx(HirNodeBuilder& nodes) noexcept : nodes(nodes) {}

  /// \brief Reserves the next ID and a source AST anchor. The default AST
  /// NodeId marks a synthetic HIR node.
  HirNodeId allocNode(ast::NodeId source) { return nodes.allocateNode(source); }

  template <typename Record>
  void add(Record&& record) {
    nodes.table.add(zc::fwd<Record>(record));
  }

  HirNodeId lowerDynExpression(PendingDynExpression& expression);

  HirNodeTable& nodeTable() noexcept { return nodes.table; }

private:
  HirNodeBuilder& nodes;
};

void lowerDynCarrierFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

}  // namespace detail
}  // namespace zomlang::compiler::hir
