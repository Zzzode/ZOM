// Copyright (c) 2024-2025 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
// WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
// License for the specific language governing permissions and limitations under
// the License.

#include "compiler/ast/tree.h"

#include "compiler/ast/generated/node-traverse.h"
#include "zc/core/arena.h"
#include "zc/core/debug.h"
#include "zc/core/map.h"

namespace zomlang {
namespace compiler {
namespace ast {

namespace {

size_t indexOf(NodeId id) {
  ZC_IREQUIRE(id.value != 0, "empty AST node id");
  return static_cast<size_t>(id.value - 1);
}

size_t indexOf(StringId id) {
  ZC_IREQUIRE(id.value != 0, "empty AST string id");
  return static_cast<size_t>(id.value - 1);
}

size_t indexOf(IdentId id) {
  ZC_IREQUIRE(id.value != 0, "empty AST identifier id");
  return static_cast<size_t>(id.value - 1);
}

size_t indexOf(BigIntId id) {
  ZC_IREQUIRE(id.value != 0, "empty AST integer literal id");
  return static_cast<size_t>(id.value - 1);
}

size_t indexOf(FloatId id) {
  ZC_IREQUIRE(id.value != 0, "empty AST floating-point literal id");
  return static_cast<size_t>(id.value - 1);
}

}  // namespace

struct Tree::Impl {
  zc::Arena stringArena;
  zc::Vector<Node> nodes;
  zc::Vector<NodeId> parents;
  zc::Vector<NodeId> unsafeBlocks;
  zc::Vector<uint32_t> preorders;
  zc::Vector<NodeId> lastParents;
  zc::Vector<uint32_t> lastPreorders;
  zc::Vector<uint8_t> matchArmPatterns;
  zc::Vector<NodeId> listStorage;
  zc::Vector<IdentId> identListStorage;
  zc::Vector<zc::StringPtr> strings;
  zc::Vector<zc::StringPtr> idents;
  zc::Vector<zc::StringPtr> bigInts;
  zc::Vector<zc::StringPtr> floats;
  zc::HashMap<zc::StringPtr, uint32_t> stringIndex;
  zc::HashMap<zc::StringPtr, uint32_t> identIndex;
  zc::HashMap<zc::StringPtr, uint32_t> bigIntIndex;
  zc::HashMap<zc::StringPtr, uint32_t> floatIndex;
  NodeId root;
};

Tree::Tree() noexcept : impl(zc::heap<Impl>()) {}

Tree::~Tree() noexcept(false) = default;

Tree::Tree(Tree&& other) noexcept = default;

Tree& Tree::operator=(Tree&& other) noexcept = default;

NodeId Tree::root() const { return impl->root; }

size_t Tree::nodeCount() const { return impl->nodes.size(); }

bool Tree::contains(NodeId id) const {
  return id.value != 0 && static_cast<size_t>(id.value) <= impl->nodes.size();
}

bool Tree::contains(NodeList list) const {
  return static_cast<size_t>(list.first) + static_cast<size_t>(list.size) <=
         impl->listStorage.size();
}

bool Tree::contains(IdentList list) const {
  return static_cast<size_t>(list.first) + static_cast<size_t>(list.size) <=
         impl->identListStorage.size();
}

bool Tree::contains(StringId id) const {
  return id.value != 0 && static_cast<size_t>(id.value - 1) < impl->strings.size();
}

bool Tree::contains(IdentId id) const {
  return id.value != 0 && static_cast<size_t>(id.value - 1) < impl->idents.size();
}

bool Tree::contains(BigIntId id) const {
  return id.value != 0 && static_cast<size_t>(id.value - 1) < impl->bigInts.size();
}

bool Tree::contains(FloatId id) const {
  return id.value != 0 && static_cast<size_t>(id.value - 1) < impl->floats.size();
}

const Node& Tree::node(NodeId id) const {
  ZC_IREQUIRE(contains(id), "AST node id is outside this tree");
  return impl->nodes[indexOf(id)];
}

NodeId Tree::parentOf(NodeId id) const {
  return contains(id) ? impl->parents[indexOf(id)] : NodeId();
}

NodeId Tree::lastParentOf(NodeId id) const {
  if (!contains(id)) { return NodeId(); }
  return impl->lastParents.empty() ? parentOf(id) : impl->lastParents[indexOf(id)];
}

NodeId Tree::enclosingUnsafeBlock(NodeId id) const {
  return contains(id) ? impl->unsafeBlocks[indexOf(id)] : NodeId();
}

NodeId Tree::blockTailExpression(NodeId block) const {
  if (!contains(block) || node(block).kind != SyntaxKind::BlockStmt) return {};
  const auto& payload = node(block).payload.words;
  const NodeList statements{payload[kBlockStmtStmtsFirstWord], payload[kBlockStmtStmtsSizeWord]};
  if (!contains(statements) || statements.empty()) return {};
  auto tail = list(statements).back();
  if (contains(tail) && node(tail).kind == SyntaxKind::StatementListItem) {
    tail = NodeId(node(tail).payload.words[kStatementListItemItemWord]);
  }
  if (!contains(tail) || node(tail).kind != SyntaxKind::ExpressionStatement) return {};
  const auto& statement = node(tail);
  const NodeId expression(statement.payload.words[kExpressionStatementExpressionWord]);
  if (!contains(expression) || node(expression).kind == SyntaxKind::AssignmentExpr) return {};
  // The parser's statement range ends at the last token, including a
  // semicolon when the statement discards its value.
  if (statement.range.getLength() != 0 &&
      *(statement.range.getEnd() - 1) == static_cast<zc::byte>(';')) {
    return {};
  }
  return expression;
}

zc::Maybe<uint32_t> Tree::schemaPreorder(NodeId id) const {
  if (!contains(id) || (id != root() && !parentOf(id))) { return zc::none; }
  return impl->preorders[indexOf(id)];
}

zc::Maybe<uint32_t> Tree::lastSchemaPreorder(NodeId id) const {
  if (impl->lastPreorders.empty()) { return schemaPreorder(id); }
  if (!contains(id) || (id != root() && !parentOf(id))) { return zc::none; }
  return impl->lastPreorders[indexOf(id)];
}

bool Tree::isMatchArmPattern(NodeId id) const {
  return contains(id) && impl->matchArmPatterns[indexOf(id)] != 0;
}

zc::ArrayPtr<const Node> Tree::nodes() const { return impl->nodes.asPtr(); }

zc::ArrayPtr<const NodeId> Tree::list(NodeList list) const {
  ZC_IREQUIRE(contains(list), "AST node list is outside this tree");
  return impl->listStorage.slice(list.first, list.first + list.size);
}

zc::ArrayPtr<const IdentId> Tree::identList(IdentList list) const {
  ZC_IREQUIRE(contains(list), "AST identifier list is outside this tree");
  return impl->identListStorage.slice(list.first, list.first + list.size);
}

zc::StringPtr Tree::string(StringId id) const {
  ZC_IREQUIRE(indexOf(id) < impl->strings.size(), "AST string id is outside this tree");
  return impl->strings[indexOf(id)];
}

zc::StringPtr Tree::ident(IdentId id) const {
  ZC_IREQUIRE(indexOf(id) < impl->idents.size(), "AST identifier id is outside this tree");
  return impl->idents[indexOf(id)];
}

zc::StringPtr Tree::bigInt(BigIntId id) const {
  ZC_IREQUIRE(indexOf(id) < impl->bigInts.size(), "AST integer literal id is outside this tree");
  return impl->bigInts[indexOf(id)];
}

zc::StringPtr Tree::floatLiteral(FloatId id) const {
  ZC_IREQUIRE(indexOf(id) < impl->floats.size(),
              "AST floating-point literal id is outside this tree");
  return impl->floats[indexOf(id)];
}

NodeId Tree::appendNode(Node node) {
  impl->nodes.add(zc::mv(node));
  return NodeId(static_cast<uint32_t>(impl->nodes.size()));
}

NodeList Tree::appendList(zc::ArrayPtr<const NodeId> nodes) {
  NodeList result;
  result.first = static_cast<uint32_t>(impl->listStorage.size());
  result.size = static_cast<uint32_t>(nodes.size());
  for (NodeId node : nodes) {
    ZC_IREQUIRE(contains(node), "AST list element is outside this tree");
    impl->listStorage.add(node);
  }
  return result;
}

IdentList Tree::appendIdentList(zc::ArrayPtr<const IdentId> ids) {
  IdentList result;
  result.first = static_cast<uint32_t>(impl->identListStorage.size());
  result.size = static_cast<uint32_t>(ids.size());
  for (IdentId id : ids) {
    ZC_IREQUIRE(id.value != 0 && static_cast<size_t>(id.value) <= impl->idents.size(),
                "AST identifier list element is outside this tree");
    impl->identListStorage.add(id);
  }
  return result;
}

StringId Tree::appendString(zc::StringPtr value) {
  ZC_IF_SOME(found, impl->stringIndex.find(value)) { return StringId(found); }

  zc::StringPtr copy = impl->stringArena.copyString(value);
  impl->strings.add(copy);
  uint32_t id = static_cast<uint32_t>(impl->strings.size());
  impl->stringIndex.insert(copy, id);
  return StringId(id);
}

IdentId Tree::appendIdent(zc::StringPtr value) {
  if (value.size() == 0) { return IdentId(); }
  ZC_IF_SOME(found, impl->identIndex.find(value)) { return IdentId(found); }

  zc::StringPtr copy = impl->stringArena.copyString(value);
  impl->idents.add(copy);
  uint32_t id = static_cast<uint32_t>(impl->idents.size());
  impl->identIndex.insert(copy, id);
  return IdentId(id);
}

BigIntId Tree::appendBigInt(zc::StringPtr value) {
  if (value.size() == 0) { return BigIntId(); }
  ZC_IF_SOME(found, impl->bigIntIndex.find(value)) { return BigIntId(found); }

  zc::StringPtr copy = impl->stringArena.copyString(value);
  impl->bigInts.add(copy);
  uint32_t id = static_cast<uint32_t>(impl->bigInts.size());
  impl->bigIntIndex.insert(copy, id);
  return BigIntId(id);
}

FloatId Tree::appendFloat(zc::StringPtr value) {
  if (value.size() == 0) { return FloatId(); }
  ZC_IF_SOME(found, impl->floatIndex.find(value)) { return FloatId(found); }

  zc::StringPtr copy = impl->stringArena.copyString(value);
  impl->floats.add(copy);
  uint32_t id = static_cast<uint32_t>(impl->floats.size());
  impl->floatIndex.insert(copy, id);
  return FloatId(id);
}

void Tree::setRoot(NodeId id) {
  ZC_IREQUIRE(contains(id), "AST root id is outside this tree");
  impl->root = id;
}

TreeBuilder::TreeBuilder() noexcept = default;

TreeBuilder::~TreeBuilder() noexcept(false) = default;

TreeBuilder::TreeBuilder(TreeBuilder&& other) noexcept = default;

TreeBuilder& TreeBuilder::operator=(TreeBuilder&& other) noexcept = default;

NodeId TreeBuilder::makeNode(SyntaxKind kind, source::SourceRange range, NodePayload payload) {
  Node node;
  node.kind = kind;
  node.range = zc::mv(range);
  node.payload = payload;
  return tree.appendNode(zc::mv(node));
}

NodeList TreeBuilder::makeList(zc::ArrayPtr<const NodeId> nodes) { return tree.appendList(nodes); }

IdentList TreeBuilder::makeIdentList(zc::ArrayPtr<const IdentId> ids) {
  return tree.appendIdentList(ids);
}

StringId TreeBuilder::internString(zc::StringPtr value) { return tree.appendString(value); }

IdentId TreeBuilder::internIdent(zc::StringPtr value) { return tree.appendIdent(value); }

BigIntId TreeBuilder::internBigInt(zc::StringPtr value) { return tree.appendBigInt(value); }

FloatId TreeBuilder::internFloat(zc::StringPtr value) { return tree.appendFloat(value); }

void TreeBuilder::setRoot(NodeId id) { tree.setRoot(id); }

void Tree::indexReachableNodes() {
  impl->parents.resize(nodeCount());
  impl->unsafeBlocks.resize(nodeCount());
  impl->preorders.resize(nodeCount());
  impl->matchArmPatterns.resize(nodeCount());
  for (auto& mark : impl->matchArmPatterns) { mark = 0; }
  const auto rootNode = root();
  if (!contains(rootNode)) { return; }

  struct PendingNode {
    NodeId id;
    NodeId parent;
  };
  zc::Vector<PendingNode> pending;
  zc::Vector<uint32_t> subtreeSizes;
  subtreeSizes.resize(nodeCount());
  for (auto& count : subtreeSizes) { count = 0; }
  zc::Vector<NodeId> postorder;
  bool sharedSubtree = false;
  bool cycle = false;
  uint32_t nextPreorder = 0;
  auto markPattern = [&](NodeId pattern) {
    if (contains(pattern)) { impl->matchArmPatterns[indexOf(pattern)] = 1; }
  };
  const auto indexChildren = [&](NodeId id) {
    impl->preorders[indexOf(id)] = nextPreorder++;
    pending.add(PendingNode{id, {}});
    const auto& syntax = node(id);
    switch (syntax.kind) {
      case SyntaxKind::MatchArmStmt:
        markPattern(NodeId(syntax.payload.words[kMatchArmStmtPatternWord]));
        break;
      case SyntaxKind::MatchArmExpr:
        markPattern(NodeId(syntax.payload.words[kMatchArmExprPatternWord]));
        break;
      case SyntaxKind::EnumPattern: {
        const NodeList args{syntax.payload.words[kEnumPatternArgsFirstWord],
                            syntax.payload.words[kEnumPatternArgsSizeWord]};
        if (contains(args)) {
          for (auto arg : list(args)) { markPattern(arg); }
        }
        break;
      }
      default:
        break;
    }
    const auto firstChild = pending.size();
    visitChildNodeIds(*this, syntax, [&](NodeId child) { pending.add(PendingNode{child, id}); });
    // The stack visits the earliest source child first, including when traversing
    // a syntax graph with more than one edge to a recovered node.
    const auto childCount = pending.size() - firstChild;
    for (size_t offset = 0; offset < childCount / 2; ++offset) {
      auto& left = pending[firstChild + offset];
      auto& right = pending[pending.size() - offset - 1];
      const auto child = left;
      left = right;
      right = child;
    }
  };

  if (node(rootNode).kind == SyntaxKind::UnsafeBlockExpr) {
    impl->unsafeBlocks[indexOf(rootNode)] = rootNode;
  }
  indexChildren(rootNode);
  while (!pending.empty()) {
    const auto child = pending.back();
    pending.removeLast();
    const auto index = indexOf(child.id);
    if (!child.parent) {
      subtreeSizes[index] = nextPreorder - impl->preorders[index];
      postorder.add(child.id);
      continue;
    }
    if (child.id == rootNode || impl->parents[index]) {
      // A shared subtree contributes all its visits to later preorder positions.
      sharedSubtree = true;
      cycle |= subtreeSizes[index] == 0;
      nextPreorder += subtreeSizes[index];
      continue;
    }
    impl->parents[index] = child.parent;
    impl->unsafeBlocks[index] = node(child.id).kind == SyntaxKind::UnsafeBlockExpr
                                    ? child.id
                                    : impl->unsafeBlocks[indexOf(child.parent)];
    indexChildren(child.id);
  }

  if (!sharedSubtree || cycle) { return; }
  // Each parent's last occurrence determines the final candidate for each
  // child edge. Process parents before children in reverse finish order.
  impl->lastParents.resize(nodeCount());
  impl->lastPreorders.resize(nodeCount());
  for (const auto id : postorder) {
    impl->lastParents[indexOf(id)] = impl->parents[indexOf(id)];
    impl->lastPreorders[indexOf(id)] = impl->preorders[indexOf(id)];
  }
  while (!postorder.empty()) {
    const auto parent = postorder.back();
    postorder.removeLast();
    uint32_t nextChild = impl->lastPreorders[indexOf(parent)] + 1;
    visitChildNodeIds(*this, node(parent), [&](NodeId child) {
      const auto index = indexOf(child);
      if (nextChild >= impl->lastPreorders[index]) {
        impl->lastPreorders[index] = nextChild;
        impl->lastParents[index] = parent;
      }
      nextChild += subtreeSizes[index];
    });
  }
}

Tree TreeBuilder::finish() {
  tree.indexReachableNodes();
  return zc::mv(tree);
}

}  // namespace ast
}  // namespace compiler
}  // namespace zomlang
