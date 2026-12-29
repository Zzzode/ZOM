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
// See the License for the specific language governing permissions and limitations under

#pragma once

#include "compiler/lir/mir-to-lir-internal.h"

namespace zomlang::compiler::lir::detail {

struct Address final {
  uint32_t slot;
  uint32_t offset;
};

/// \brief Result of lowering one MIR place: either a memory address or a
/// computed slice fat-pointer value held in an aggregate local slot.
struct LoweredPlace final {
  bool isValue = false;
  Address address{0, 0};
  uint32_t valueSlot = 0;
  ValueType valueCarrier;
};

struct CodePointerOrigin final {
  DefId definition;
  uint32_t alias = 0;
  bool assigned = false;
  bool ambiguous = false;
};

class FunctionLowerer final {
public:
  FunctionLowerer(ModuleLowerer& module, const mir::MirFunction& source)
      : module(module), source(source) {}

  zc::OneOf<Function, UnsupportedFeature, InvalidMir> lower(
      zc::String&& symbol, bool internal, SemanticTypeId resultType,
      zc::Maybe<ValueType> resultCarrier, SemanticTypeId resultSuccess,
      zc::Maybe<ir::InstanceId> instance = zc::none,
      zc::ArrayPtr<const uint8_t> identityFrame = {});

private:
  struct DropFlag final {
    const mir::MirPlace& place;
    uint32_t slot;
  };

  struct CallOutput final {
    uint32_t slot;
    LirBlockId next;
  };

  struct DropSite final {
    mir::MirBlockId block;
    zc::Maybe<uint32_t> statement;
    bool operator==(const DropSite& other) const {
      return block == other.block && statement == other.statement;
    }
    uint32_t hashCode() const {
      return zc::hashCode(block.ordinal(), statement.orDefault(UINT32_MAX));
    }
  };

  void indexDrops();
  void declareDropFlag(const mir::MirPlace& place);
  void moveOut(const mir::MirPlace& place);
  zc::Maybe<uint32_t> dropCondition(const mir::MirPlace& place);
  bool hasDropFlags(const mir::MirPlace& place) const;
  bool hasDrops(mir::MirBlockId block, zc::Maybe<uint32_t> statement) const;
  bool lowerStatement(const mir::MirStatement& item, mir::MirBlockId block, uint32_t index,
                      LirBlockId& current);
  bool lowerTerminator(const mir::MirBasicBlock& block, LirBlockId current);
  /// \brief Resolves each union-typed local's native role carrier.
  ///
  /// A local's role is fixed by its producer: an error-union construction, a
  /// call's verified result role, or a same-role use. A local that would need
  /// two different carriers fails closed instead of aliasing alternatives.
  bool resolveLocalCarriers(SemanticTypeId resultSuccess);
  /// \brief Lowers the RFC 0006 forced-unwrap panic boundary at `current`.
  ///
  /// Builds the `ZomPanicInfo` aggregate, calls the noreturn `__zom_panic`
  /// runtime symbol, and terminates the continuation block in `unreachable`.
  bool lowerForcedUnwrapPanic(ir::CompactSpan span, LirBlockId current);
  zc::Maybe<LirBlockId> cleanupTarget(LirBlockId current, size_t distance = 1) const;
  bool guardVariants(const mir::MirPlace& place, LirBlockId skip, LirBlockId& current);
  void updateDropFlags(const mir::MirPlace& place, bool initialized);
  void finishBlock(LirBlockId block, Terminator ending);
  bool lowerDrops(mir::MirBlockId origin, zc::Maybe<uint32_t> beforeStatement, NativeDropKind kind,
                  LirBlockId& current);
  bool lowerDrop(const ResolvedDrop& drop, LirBlockId& current);
  zc::Maybe<ValueType> local(uint32_t ordinal) const;
  uint32_t temporary(ValueType carrier);
  zc::Maybe<Address> address(const mir::MirPlace& place);
  zc::Maybe<LoweredPlace> lowerPlace(const mir::MirPlace& place);
  zc::Maybe<uint32_t> sliceFromAddress(const mir::MirSubsliceProjection& projection,
                                       Address source);
  zc::Maybe<uint32_t> sliceFromValue(const mir::MirSubsliceProjection& projection,
                                     uint32_t valueSlot, ValueType valueCarrier);
  zc::Maybe<uint32_t> sliceElementAddress(SemanticTypeId resultType, uint32_t dataSlot,
                                          uint32_t lengthSlot, uint32_t indexOrdinal);
  zc::Maybe<uint32_t> buildSliceValue(SemanticTypeId resultType, uint32_t dataSlot, Operand length);
  zc::Maybe<uint32_t> addressSlot(const mir::MirPlace& place);
  zc::Maybe<Operand> read(const mir::MirPlace& place);
  /// \brief Returns the native carrier of one lowered operand.
  zc::Maybe<ValueType> operandCarrier(const Operand& value) const;
  zc::Maybe<Operand> operand(const mir::MirOperand& value);
  zc::Maybe<Operand> tagOperand(const mir::MirOperand& value);
  zc::Maybe<Operand> readTag(Operand&& lowered);
  uint32_t materialize(Operand&& value);
  zc::Maybe<zc::Vector<Operand>> arguments(zc::ArrayPtr<const mir::MirOperand> values);
  bool write(const mir::MirPlace& destination, Operand&& value);
  bool statement(const mir::MirStatement& statement);
  bool assignment(const mir::MirAssignmentStatement& assignment);
  bool rvalue(uint32_t destination, const mir::MirRvalue& value);
  bool lowerGlobalLoad(uint32_t destination, const mir::MirGlobalLoadRvalue& load);
  bool lowerGlobalAddress(uint32_t destination, const mir::MirGlobalAddrRvalue& address);
  /// \brief Legalizes integer exponentiation into repeated-squaring products.
  bool lowerPower(uint32_t destination, const mir::MirArithmeticRvalue& arithmetic);
  bool construct(uint32_t destination, const mir::MirNominalAggregateRvalue& value);
  bool constructDirect(uint32_t destination, const mir::MirNominalAggregateRvalue& value);
  bool rvalueStaged(uint32_t destination, const mir::MirRvalue& value);
  bool constructOrderedAggregate(uint32_t destination, SemanticTypeId type,
                                 zc::ArrayPtr<const mir::MirOperand> elements);
  bool erase(uint32_t destination, const mir::MirOperand& value, SemanticTypeId sourceType,
             SemanticTypeId targetType, zc::Maybe<checker::checked::CoercionSite> site);
  bool eraseConcrete(uint32_t destination, const mir::MirOperand& value, SemanticTypeId sourceType,
                     uint32_t vtable, zc::Maybe<checker::checked::CoercionSite> site);
  uint32_t temporaryTyped(ValueType carrier, SemanticTypeId storageType,
                          AbiSlotProvenance&& provenance);
  uint32_t temporaryForSemantic(SemanticTypeId type);
  zc::Maybe<uint32_t> ensureFrameSentinel(uint32_t alignment, bool writable,
                                          identity::SemanticTypeId sourceType = {});
  zc::Maybe<AggregateConstant> constantConstruction(const mir::MirNominalAggregateRvalue& value,
                                                    zc::HashSet<uint32_t>& visiting);
  zc::Maybe<Operand> constantOperand(const mir::MirOperand& operand, SemanticTypeId type,
                                     zc::HashSet<uint32_t>& visiting);
  zc::Maybe<Operand> dynamicArgument(const mir::MirOperand& argument, SemanticTypeId parameterType);
  bool upcastExistential(uint32_t destination, const mir::MirOperand& value,
                         const type::semantic::ExistentialTypeData& from,
                         const type::semantic::ExistentialTypeData& to);
  void buildExistential(uint32_t destination, uint32_t data, uint32_t table);
  zc::Maybe<Terminator> returnValue(const mir::MirReturnTerminator& value);
  zc::Maybe<Terminator> switchInt(const mir::MirSwitchIntTerminator& value);
  zc::Maybe<Terminator> directCall(const mir::MirCallTerminator& value, CallOutput output);
  zc::Maybe<Terminator> indirectCall(const mir::MirIndirectCallTerminator& value,
                                     CallOutput output);
  zc::Maybe<Terminator> codePointerCall(const mir::MirCodePointerCallTerminator& value,
                                        CallOutput output);
  zc::Maybe<Terminator> taskSpawn(const mir::MirTaskSpawnTerminator& value, CallOutput output);
  zc::Maybe<Terminator> taskJoin(const mir::MirTaskJoinTerminator& value, CallOutput output);
  zc::Maybe<ValueType> callResultCarrier(const mir::MirPlace& destination);
  zc::Maybe<Terminator> callPointer(uint32_t pointer, const mir::MirPlace& destination,
                                    CallOutput output, zc::Vector<Operand>&& arguments);
  zc::Maybe<LirBlockId> target(mir::MirBlockId id) const;
  void note(const char* reason) { failure = reason; }
  zc::Maybe<const mir::MirNominalAggregateRvalue&> soleConstantConstruction(
      const mir::MirPlace& source) const;
  void discoverCodePointers();
  zc::Maybe<uint32_t> pointerTarget(const mir::MirOperand& pointer) const;

  ModuleLowerer& module;
  const mir::MirFunction& source;
  ValueType returnCarrier;
  zc::Vector<Local> parameters;
  zc::Vector<Local> locals;
  zc::HashMap<uint32_t, SemanticTypeId> localSuccesses;
  zc::Vector<Statement> statements;
  zc::Vector<BasicBlock> blocks;
  zc::Vector<BasicBlock> cleanupBlocks;
  zc::HashMap<DropSite, zc::Vector<size_t>> dropSites;
  zc::Vector<DropFlag> dropFlags;
  zc::Vector<FrameSentinelStorage> frameSentinels;
  zc::HashMap<uint64_t, uint32_t> frameSentinelPointers;
  zc::HashMap<uint32_t, CodePointerOrigin> codeOrigins;
  bool codeOriginsReady = false;
  zc::Maybe<mir::MirLocalId> freshMutableBorrow;
  zc::StringPtr failure;
};

}  // namespace zomlang::compiler::lir::detail
