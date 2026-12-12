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

#include "compiler/ownership/facts/flow-subset.h"

#include "compiler/mir/mir-cfg.h"
#include "zc/core/map.h"

namespace zomlang::compiler::ownership::facts {
namespace {

bool isSupportedTerminator(const mir::MirTerminator& terminator) {
  switch (terminator.kind()) {
    case mir::MirTerminatorKind::Return:
    case mir::MirTerminatorKind::Unreachable:
    case mir::MirTerminatorKind::Goto:
    case mir::MirTerminatorKind::SwitchInt:
    case mir::MirTerminatorKind::TaskSpawn:
    case mir::MirTerminatorKind::TaskJoin:
      return true;
    case mir::MirTerminatorKind::Call:
      return terminator.callValue().unwindTarget == zc::none;
    case mir::MirTerminatorKind::IndirectCall:
      return terminator.indirectCallValue().unwindTarget == zc::none;
    case mir::MirTerminatorKind::CodePointerCall:
      return terminator.codePointerCallValue().unwindTarget == zc::none;
  }
  return false;
}

}  // namespace

bool isAdmittedFlowSubset(const mir::MirFunction& function) {
  if (function.blocks.empty()) return false;

  zc::HashMap<uint32_t, size_t> indices;
  for (size_t index = 0; index < function.blocks.size(); ++index) {
    const auto id = function.blocks[index].id;
    if (!id.isValid() || indices.find(id.ordinal()) != zc::none) return false;
    indices.insert(id.ordinal(), index);
  }

  auto reached = zc::heapArray<bool>(function.blocks.size());
  for (auto& seen : reached) { seen = false; }
  zc::Vector<size_t> worklist;
  worklist.add(0);
  reached[0] = true;
  const auto enqueueTarget = [&](mir::MirBlockId target) {
    ZC_IF_SOME(index, indices.find(target.ordinal())) {
      if (!reached[index]) {
        reached[index] = true;
        worklist.add(index);
      }
      return true;
    }
    return false;
  };

  for (size_t position = 0; position < worklist.size(); ++position) {
    const auto& terminator = function.blocks[worklist[position]].terminator;
    if (!isSupportedTerminator(terminator) ||
        !mir::forEachMirSuccessor(terminator, enqueueTarget)) {
      return false;
    }
  }
  return worklist.size() == function.blocks.size();
}

}  // namespace zomlang::compiler::ownership::facts
