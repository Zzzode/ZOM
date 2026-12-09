// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/ast/node-id.h"
#include "compiler/hir/hir-module.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::hir::detail {

struct HirNodeIndex final {
  uint32_t payloadIndex = 0;
  HirNodeKind kind = HirNodeKind::Invalid;
};
static_assert(sizeof(HirNodeIndex) == 8);

/// The dense index is keyed by the one-based HirNodeId ordinal. Payload slices
/// retain their insertion order for traversal and dumps. The kind identifies
/// the slice, so a compact entry can address any payload without pointers.
class HirNodeTable final {
public:
  HirNodeId allocateNode() {
    ZC_IREQUIRE(index.size() < UINT32_MAX, "HIR node ordinals exhausted");
    index.add(HirNodeIndex{});
    return ZC_ASSERT_NONNULL(HirNodeId::fromOrdinal(static_cast<uint32_t>(index.size())));
  }

  size_t size() const noexcept { return index.size(); }

  /// Drops the nodes allocated after a construction checkpoint.
  void truncate(size_t size) {
#define ZOM_HIR_NODE(kind, record, accessor)                                             \
  while (!accessor##Records.empty() && accessor##Records.back().node.ordinal() > size) { \
    accessor##Records.removeLast();                                                      \
  }
#include "compiler/hir/hir-node-records.def"
#undef ZOM_HIR_NODE
    index.truncate(size);
  }

  zc::Maybe<const HirNodeIndex&> entry(HirNodeId node) const noexcept {
    if (!node.isValid() || node.ordinal() > index.size()) return zc::none;
    const auto& slot = index[node.ordinal() - 1];
    if (slot.kind == HirNodeKind::Invalid) return zc::none;
    return slot;
  }

#define ZOM_HIR_NODE(kind, record, accessor)                                                 \
  void add(record value) { append(accessor##Records, HirNodeKind::kind, zc::mv(value)); }    \
  zc::ArrayPtr<const record> accessor() const noexcept { return accessor##Records.asPtr(); } \
  zc::Maybe<const record&> accessor(HirNodeId node) const noexcept {                         \
    return lookup(accessor##Records, HirNodeKind::kind, node);                               \
  }
#include "compiler/hir/hir-node-records.def"
#undef ZOM_HIR_NODE

private:
  template <typename Record>
  void append(zc::Vector<Record>& records, HirNodeKind kind, Record&& value) {
    const uint32_t ordinal = value.node.ordinal();
    ZC_IREQUIRE(ordinal != 0 && ordinal <= index.size(), "unallocated HIR node");
    auto& slot = index[ordinal - 1];
    ZC_IREQUIRE(slot.kind == HirNodeKind::Invalid, "HIR node already populated");
    const auto payloadIndex = static_cast<uint32_t>(records.size());
    records.add(zc::mv(value));
    slot = HirNodeIndex{payloadIndex, kind};
  }

  template <typename Record>
  zc::Maybe<const Record&> lookup(const zc::Vector<Record>& records, HirNodeKind kind,
                                  HirNodeId node) const noexcept {
    ZC_IF_SOME(slot, entry(node)) {
      if (slot.kind == kind) return records[slot.payloadIndex];
    }
    return zc::none;
  }

  zc::Vector<HirNodeIndex> index;
#define ZOM_HIR_NODE(kind, record, accessor) zc::Vector<record> accessor##Records;
#include "compiler/hir/hir-node-records.def"
#undef ZOM_HIR_NODE

  friend struct test::HirCandidateTestAccess;
};

/// Construction-only AST anchors share the same node ordinals as the table.
struct HirNodeBuilder final {
  HirNodeId allocateNode(ast::NodeId source) {
    sourceNodes.add(source);
    return table.allocateNode();
  }

  void truncate(size_t size) {
    table.truncate(size);
    sourceNodes.truncate(size);
  }

  HirNodeTable table;
  zc::Vector<ast::NodeId> sourceNodes;
};

}  // namespace zomlang::compiler::hir::detail
