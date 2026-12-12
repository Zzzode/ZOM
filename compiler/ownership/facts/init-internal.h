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

#pragma once

#include "compiler/ownership/facts/init.h"

namespace zomlang::compiler::ownership::facts::detail {

class RepairConditions;

struct InitializationPathState final {
  RepairConditions& repairs;
  InitializationState state;
  zc::Vector<InitializationLossCause> lossCauses;
  // One function-local condition over outstanding descendant repairs.
  size_t condition = state.mayBeInitialized ? 1 : 0;
};

zc::Maybe<const FunctionEventOverlay&> overlayFor(const VerifiedOwnershipEventOverlay& overlay,
                                                  identity::DefId owner);
bool validSourceSlot(const FunctionEventOverlay& overlay, const MirEventKey& primary,
                     EventRole use);
bool throughDereference(const mir::MirPlace& place);

MovePathKey rootKey(identity::DefId owner, const mir::MirLocalDeclaration& local);

bool canStartStorage(const MovePathFunction& paths, const MovePathKey& root,
                     const zc::Vector<InitializationPathState>& states);
bool canEndStorage(const MovePathFunction& paths, const MovePathKey& root,
                   const zc::Vector<InitializationPathState>& states, bool dropsAtExit);

bool isPathWithin(const mir::MirPlace& root, const mir::MirPlace& candidate);
bool validLocalPlace(const mir::MirFunction& function, const mir::MirPlace& place);
bool samePlace(const mir::MirPlace& left, const mir::MirPlace& right);
MirEventKey eventAt(identity::DefId owner, MirPoint&& point, uint32_t ordinal);
MovePathKey cloneKey(const MovePathKey& key);

MirEventKey cloneEvent(const MirEventKey& event);
bool applyOperand(const mir::MirFunction& function, const MovePathFunction& paths,
                  const mir::MirOperand& operand, MirEventKey&& event,
                  zc::Vector<InitializationPathState>& states);
bool initialize(const mir::MirFunction& function, const MovePathFunction& paths,
                const mir::MirPlace& place, zc::Vector<InitializationPathState>& states,
                bool overwrite);
bool appendFacts(zc::Vector<InitializationFact>& facts, MirPoint point,
                 const mir::MirFunction& function, const MovePathFunction& paths,
                 zc::ArrayPtr<const InitializationPathState> states);
bool applyStatement(const mir::MirFunction& function, const MovePathFunction& paths,
                    const mir::MirStatement& statement, mir::MirBlockId block, uint32_t ordinal,
                    zc::Vector<InitializationPathState>& states);
bool transferBlock(const mir::MirFunction& function, const MovePathFunction& paths,
                   const mir::MirBasicBlock& block, zc::Vector<InitializationPathState>& states,
                   zc::Maybe<zc::Vector<InitializationFact>&> facts);

zc::Maybe<InitializationFunction> deriveFunction(const mir::MirFunction& function,
                                                 const FlowFunction& flow,
                                                 const MovePathFunction& paths);

}  // namespace zomlang::compiler::ownership::facts::detail
