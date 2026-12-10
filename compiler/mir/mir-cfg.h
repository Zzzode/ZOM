// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/mir/built-mir.h"

namespace zomlang::compiler::mir {

/// \brief Visits CFG edges in MIR order, including unwind edges, until a visitor rejects one.
template <typename Visitor>
bool forEachMirSuccessor(const MirTerminator& terminator, Visitor&& visit) {
  const auto callTargets = [&](const auto& call) {
    if (!visit(call.normalTarget)) return false;
    ZC_IF_SOME(unwind, call.unwindTarget) { return visit(unwind); }
    return true;
  };
  switch (terminator.kind()) {
    case MirTerminatorKind::Return:
    case MirTerminatorKind::Unreachable:
      return true;
    case MirTerminatorKind::Call:
      return callTargets(terminator.callValue());
    case MirTerminatorKind::IndirectCall:
      return callTargets(terminator.indirectCallValue());
    case MirTerminatorKind::CodePointerCall:
      return callTargets(terminator.codePointerCallValue());
    case MirTerminatorKind::TaskSpawn:
      return visit(terminator.taskSpawnValue().normalTarget);
    case MirTerminatorKind::TaskJoin:
      return visit(terminator.taskJoinValue().normalTarget);
    case MirTerminatorKind::Goto:
      return visit(terminator.gotoValue().target);
    case MirTerminatorKind::SwitchInt:
      for (const auto& arm : terminator.switchIntValue().arms) {
        if (!visit(arm.target)) return false;
      }
      return visit(terminator.switchIntValue().defaultTarget);
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::mir
